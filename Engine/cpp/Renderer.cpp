// ============================================================
// ファイル: Renderer.cpp
// 1フレームの流れを決める場所。影・反射・本編・水・空/雲・ポストの順序と、
// その前段のシーン確定・カメラ確定・定数詰めを受け持つ。
// 個別のパスの記録やデバイス生成はRendererPasses / RendererDevice側にある。
// ============================================================
#include "../h/PlaybackShader.h"
#include "Renderer.h"
#include "RiverFlowData.h"
#include "PostProcess.h"
#include "GpuParticles.h"
#include "Atmosphere.h"
#include "VolumetricCloud.h"
#include "GpuCapture.h"
#include "WaterRenderer.h"
#include "TreeVertexPacking.h"
#include "SceneVisibility.h"
#include "WaterMaterialData.h"
#include "AtmosphericWeather.h"
#include "CinematicMenu.h"
#include "LightningEvents.h"

#include <DirectXMath.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <d3d12sdklayers.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>
#include <chrono>
#include <sstream>
#include <utility>

using Microsoft::WRL::ComPtr;
using namespace DirectX;

#include "RendererResources.h"
using namespace RendererDetail;

namespace
{
	XMVECTOR NormalizeDirection(FXMVECTOR direction)
	{

		return XMVectorGetX(XMVector3LengthSq(direction)) > 0.000001f
			? XMVector3Normalize(direction) : XMVectorSet(0, -1, 0, 0);
	}

	XMVECTOR SafeUp(FXMVECTOR direction)
	{

		return std::abs(XMVectorGetY(direction)) > 0.95f
			? XMVectorSet(0, 0, 1, 0) : XMVectorSet(0, 1, 0, 0);
	}

// 影の範囲はカメラの見える範囲から作る。シーン全体を覆うと解像度が薄まって影がぼやける。
	XMMATRIX CascadeProjection(FXMMATRIX view, float fovRadians, float aspect,
		float nearDistance, float farDistance, FXMVECTOR lightDirection, UINT resolution, const SceneBounds& bounds)
	{

		const auto cascadeProjection = XMMatrixPerspectiveFovLH(fovRadians, aspect, nearDistance, farDistance);
		const XMMATRIX inverse = XMMatrixInverse(nullptr, view * cascadeProjection);
		std::array<XMVECTOR, 8> corners{};
		XMVECTOR center = XMVectorZero();
		UINT index = 0;
		for (float z : {0.0f, 1.0f}) for (float y : {-1.0f, 1.0f}) for (float x : {-1.0f, 1.0f})
		{
			corners[index] = XMVector3TransformCoord(XMVectorSet(x, y, z, 1), inverse);
			center += corners[index++];
		}
		center /= 8.0f;
		float radius = 0;
		for (auto corner : corners) radius = std::max(radius, XMVectorGetX(XMVector3Length(corner - center)));

// 半径が毎フレーム微妙に変わると影の密度が揺れる。少し粗い刻みに丸めて安定させる。
		radius = std::ceil(radius * 16.0f) / 16.0f;
		const XMVECTOR boundsMin = XMLoadFloat3(&bounds.minimum);
		const XMVECTOR boundsMax = XMLoadFloat3(&bounds.maximum);
		const XMVECTOR sceneCenter = (boundsMin + boundsMax) * 0.5f;
		const float casterRadius = XMVectorGetX(XMVector3Length(boundsMax - boundsMin)) * 0.5f;

		const float distanceFromSceneCentre = XMVectorGetX(XMVector3Length(sceneCenter - center));
		const float lightDistance = radius + casterRadius + distanceFromSceneCentre + 20.0f;
		const XMMATRIX lightView = XMMatrixLookAtLH(center - lightDirection * lightDistance,
			center, SafeUp(lightDirection));
		float minZ = FLT_MAX;
		float maxZ = -FLT_MAX;
		auto includeDepth = [&](FXMVECTOR position)
		{
			const float depth = XMVectorGetZ(XMVector3TransformCoord(position, lightView));
			minZ = std::min(minZ, depth);
			maxZ = std::max(maxZ, depth);
		};
		for (auto corner : corners) includeDepth(corner);

		for (float y : {bounds.minimum.y, bounds.maximum.y})
			for (float x : {bounds.minimum.x, bounds.maximum.x}) for (float z : {bounds.minimum.z, bounds.maximum.z})
			includeDepth(XMVectorSet(x, y, z, 1));
		XMMATRIX projection = XMMatrixOrthographicOffCenterLH(-radius, radius, -radius, radius,
			std::max(0.1f, minZ - 10.0f), maxZ + 10.0f);

// カメラが少し動くたび影が泳ぐのが問題だった。原点をシャドウマップのテクセルに吸着させる。
		const XMVECTOR origin = XMVector3TransformCoord(XMVectorZero(), lightView * projection);
		XMFLOAT4X4 snapped{};
		XMStoreFloat4x4(&snapped, projection);
		const float texelScale = static_cast<float>(resolution) * 0.5f;
		const float originX = XMVectorGetX(origin);
		const float originY = XMVectorGetY(origin);
		const float snappedX = std::round(originX * texelScale) / texelScale;
		const float snappedY = std::round(originY * texelScale) / texelScale;
		snapped._41 += snappedX - originX;
		snapped._42 += snappedY - originY;
		return lightView * XMLoadFloat4x4(&snapped);
	}

}

// 生成順は依存順。後段のパスが前段の資源を掴むので、ここを入れ替えない。
// 所有権: 資源はRendererのComPtr、各パスはunique_ptrで持つ。windowは借り物で、
// スワップチェーンが生きている間ウィンドウも生きている前提。生成順は依存順で変えない。
Renderer::Renderer(HWND window, UINT width, UINT height, bool showCinematicMenu,
	bool titlePresentation, bool displayPacing, QualityPreset quality)
	: m_width(width), m_height(height)
{
	// 最初から選んだ解像度で影を作る。起動中にGPUを待って作り直す必要がなくなる。
	m_quality = quality;
	m_titlePresentation = titlePresentation;
	CreateDeviceAndSwapChain(window, width, height, displayPacing);
	CreateRenderTargets();
	CreatePipeline();
	CreateDepthBuffer();
	CreateGBuffer();
	CreateShadowMaps();
	CreateReflectionTargets();
	CreateMeshBuffers();
	CreateCheckerTexture();
	CreateProductionAssets();
	CreateSceneDescriptorTables();
	CreateFrameConstants();

// メニュー画像が無くても映像自体は出したい。読めなければメニュー無しで続行する。
	ComPtr<ID3D12Resource> overlayAtlas;
	if (titlePresentation || showCinematicMenu)
	{
		const wchar_t* overlayFile = titlePresentation ? L"cinematic-title.png" : L"cinematic-menus.png";
		AssetTexture overlay;
		try
		{
			overlay = LoadAssetTexture(ProductionAssetFolder().parent_path() / L"UI" / overlayFile, TextureRole::Ui);
		}
		catch (const std::runtime_error&)
		{

		}
		if (!overlay.mips.empty() && overlay.mips.front().width * 9 == overlay.mips.front().height * 16)
			overlayAtlas = UploadAssetTexture(overlay);
	}
	m_cinematicMenuAvailable = !titlePresentation && overlayAtlas.Get() != nullptr;
	m_postProcess = std::make_unique<PostProcess>(m_device.Get(), width, height, m_depthBuffer.Get(),
		m_gBuffer[3].Get(), overlayAtlas.Get());
	m_gpuParticles = std::make_unique<GpuParticles>(m_device.Get(), m_depthBuffer.Get());
	m_atmosphere = std::make_unique<Atmosphere>(m_device.Get(), m_depthBuffer.Get(), m_directionalShadow.Get(),m_reflectionDepth.Get());
	m_cloud=std::make_unique<VolumetricCloud>(m_device.Get(),width,height,m_depthBuffer.Get());
	m_water=std::make_unique<WaterRenderer>(m_device.Get(),width,height,m_reflectionColor.Get(),m_environment.Get(),m_directionalShadow.Get(),m_waterNormal.Get());
	m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
}

// 破棄前にGPUの完了を待つ。まだ読んでいる資源を先に消すのが一番危ない。
Renderer::~Renderer()
{
	try
	{

		WaitForGpu();
	}
	catch (...)
	{

	}
	for (UINT index = 0; index < FrameCount; ++index)
	{
		if (m_frameConstants[index] && m_mappedFrameConstants[index])
		{
			m_frameConstants[index]->Unmap(0, nullptr);
		}
		if (m_trailBuffers[index] && m_mappedTrailBuffers[index]) m_trailBuffers[index]->Unmap(0, nullptr);
	}
}


std::vector<SceneLayoutObject> Renderer::MapObjects(const SequenceFrame& frame) const
{
	if (!m_sceneLayout || m_postDemo || m_shadowDemo || m_assetDemo) return {};
	const auto meshName = [this](std::uint32_t index) -> std::string_view
	{
		if (index >= m_productionModels.size()) return {};
		return m_productionModels[index].mesh.name;
	};
	if (frame.stage == CinematicStage::Forest && !m_productionForest.objects.empty())
		return m_sceneLayout->Objects(frame.stage, m_productionForest, meshName);
	return m_sceneLayout->Objects(frame.stage, EvaluateScene(frame.stage, frame.stageTime), meshName);
}

#include "RendererFrameContext.h"

GpuProfiler::Scope Renderer::MeasureGpuPass(std::string_view name)
{

	return m_profilerEnabled ? m_profiler->GetScope(m_commandList.Get(), name) : GpuProfiler::Scope{};
}

namespace
{

}

// 記録の開始手続きはここに集める。アロケータの再利用はフェンス待ち済みが前提。
D3D12_RESOURCE_BARRIER Renderer::BeginFrameRecording(ID3D12PipelineState* initialPipeline)
{

	Check(m_commandAllocators[m_frameIndex]->Reset(), "Reset command allocator");
	Check(m_commandList->Reset(m_commandAllocators[m_frameIndex].Get(), initialPipeline), "Reset command list");
	if (m_profilerEnabled) m_profiler->BeginFrame(m_commandList.Get(), m_frameIndex);
	const auto toRenderTarget = TransitionBarrier(m_renderTargets[m_frameIndex].Get(), D3D12_RESOURCE_STATE_PRESENT,
		D3D12_RESOURCE_STATE_RENDER_TARGET);
	m_commandList->ResourceBarrier(1, &toRenderTarget);
	return toRenderTarget;
}

D3D12_CPU_DESCRIPTOR_HANDLE Renderer::BackBufferRtv() const
{

	auto handle = m_rtvStart;
	handle.ptr += static_cast<SIZE_T>(m_frameIndex) * m_rtvDescriptorSize;
	return handle;
}


// 本編の入口。まず前回このスロットを使ったGPU処理の完了を待ち、待ち時間も計測に残す。
// 待ちが長いのか記録が長いのか分からないと、直す場所を間違える。
// 前提: freeCameraは記録が終わるまで生きている借り物（null可）。
// フレーム枠のアロケータと定数は、GPUがその枠を読み終わってから再利用する。
void Renderer::Render(const SequenceFrame& frame, const CameraState* freeCamera)
{
	using Clock = std::chrono::steady_clock;
	m_sceneStats = {};

	// CPUが次の絵を準備している間も、GPUは前の絵を描いていることがある。
	// 今回使う枠を上書きしてよいか確認し、待った時間は描画命令を作る時間と分ける。
	const auto waitBegin = Clock::now();
	WaitForFrame(m_frameIndex);
	const auto recordBegin = Clock::now();
	m_profiler->Consume(m_frameIndex, m_fence->GetCompletedValue());
	const double fenceWaitMs = std::chrono::duration<double, std::milli>(recordBegin - waitBegin).count();

	RenderContext context{};
	context.freeCamera = freeCamera;
	context.aspectRatio = static_cast<float>(m_width) / static_cast<float>(m_height);
	const bool technicalDemo = m_shadowDemo || m_postDemo;
	context.forestScene = frame.stage == CinematicStage::Forest && !technicalDemo;
	context.useProductionForest = context.forestScene && !m_assetDemo && !m_productionForest.objects.empty();
	const bool usingFreeCamera = freeCamera != nullptr;
	const bool cameraModeChanged = usingFreeCamera != m_previousFreeCamera;
	m_previousFreeCamera = usingFreeCamera;


// 白で画面が完全に覆われている間は、本編を描いても見えない。
// その時間を森林カットの事前描画に回し、見えるのは白だけを出す。
	const bool opaqueWhiteTransition = frame.postProcess.whiteBlend >= 1.0f && frame.postProcess.blackBlend == 0.0f;
	const bool canPresentWhite = !usingFreeCamera && m_transitionEnabled &&
		!m_debugView && m_waterDebugView == 0;
	const bool iceToForestCut = !frame.forestOnly && !m_titlePresentation &&
		(frame.stage == CinematicStage::Ice || frame.stage == CinematicStage::Forest);
	const bool warmForest = frame.playing && iceToForestCut && !technicalDemo && !m_assetDemo &&
		!m_productionForest.objects.empty();
	if (canPresentWhite && opaqueWhiteTransition && (warmForest || context.useProductionForest))
	{
		const auto backBuffer = BeginFrameRecording(nullptr);
		if (warmForest) RecordForestCutWarmup(frame, context.aspectRatio);
		constexpr float white[]{1, 1, 1, 1};
		m_commandList->ClearRenderTargetView(BackBufferRtv(), white, 0, nullptr);
		SubmitFrame(frame, backBuffer, recordBegin, fenceWaitMs);
		m_camera.SetState(frame.camera);
		const auto projection = XMMatrixPerspectiveFovLH(XMConvertToRadians(frame.camera.fovDegrees),
			context.aspectRatio, NearClip, FarClip);
		UpdateFrameHistory(frame, m_camera.ViewMatrix() * projection, nullptr);
		return;
	}

	// まず何を置くか、次にどこから見るかを決める。最後にその結果をGPUが読める形にまとめる。
	PreparedScene prepared;
	PrepareScene(frame, technicalDemo, context, prepared);
	PrepareView(frame, prepared, technicalDemo, cameraModeChanged, context);
	FillFrameConstants(frame, *prepared.activeScene, context);

	const auto backBuffer = BeginFrameRecording(m_pipelineState.Get());
	context.hdrRtv = m_postProcess->SceneColorRtv();
	auto bindings = BindScenePipelineState();
	m_visibleDraws.reserve(prepared.activeScene->objects.size());

	// 光源から見た奥行きを先に作る。後で地面を塗る時に、木が光を遮っているか調べられる。
	if (m_shadowsEnabled) RecordShadowPass(context, prepared, bindings);

	// 水面には二つの景色が必要。反射用の視点で木を描き、通常の視点で川底を描いてから水を重ねる。
	if (context.renderReflection) RecordDeferredView(frame, context, prepared, bindings, true);
	RecordDeferredView(frame, context, prepared, bindings, false);
	if (context.drawWater) RecordWaterPass(frame, context, *prepared.waterObject);
	if ((context.forestScene || context.cloudScene) && !m_debugView)
	{
		GpuEventScope atmosphereEvent(m_commandList.Get(), "Sky and volumetric fog");
		auto atmosphereTiming = MeasureGpuPass("Atmosphere");
		RecordAtmospherePass(frame, context, false, context.hdrRtv);
	}
// 雲はレイマーチングで重くなりやすい。Preview 1080pで3.39ms（RTX 3050 Laptop）まで
// 落とした上で、雲のある場面でだけ呼ぶ。デバッグ表示中は邪魔なので止める。
	if (context.cloudScene && !m_debugView) RecordCloudPass(frame, context);
	const bool rainParticles = context.cloudScene && context.weather.rain > 0.0f;
	if ((prepared.activeScene->iceScene || context.forestScene || rainParticles) && m_particlesEnabled && !m_debugView)
		RecordParticlePass(frame, context, rainParticles);
	RecordPostProcessPass(frame, context, BackBufferRtv());

	SubmitFrame(frame, backBuffer, recordBegin, fenceWaitMs);

	m_visibleDraws.clear();
	UpdateFrameHistory(frame, context.viewProjection, context.useProductionForest ? nullptr : prepared.activeScene);
}


// 白遷移の裏で森林を先に描く。色は要らないのでジオメトリだけ流して初回の重さを前倒しする。
void Renderer::RecordForestCutWarmup(const SequenceFrame& frame, float aspectRatio)
{
	SequenceFrame forest = frame;
	if (frame.stage == CinematicStage::Ice)
	{
		forest.stage = CinematicStage::Forest;
		forest.stageTime = 0.0f;
		forest.elapsed = CinematicSequence::SceneDuration;
		forest.camera = EvaluateForestCamera(forest.stageTime);
	}
	RenderContext context{};
	context.aspectRatio = aspectRatio;
	context.forestScene = true;
	context.useProductionForest = true;
	PreparedScene prepared;
	PrepareScene(forest, false, context, prepared);
	PrepareView(forest, prepared, false, false, context);
	FillFrameConstants(forest, *prepared.activeScene, context);
	auto bindings = BindScenePipelineState();
	if (context.renderReflection) RecordDeferredView(forest, context, prepared, bindings, true, true);
	RecordDeferredView(forest, context, prepared, bindings, false, true);
	m_visibleDraws.clear();
}


// 描く対象を1つに決める場所。本番森林・通常評価・アセット確認で出所が違うため、
// ここで吸収して後段はactiveSceneだけ見ればよい形にする。
void Renderer::PrepareScene(const SequenceFrame& frame, bool technicalDemo, RenderContext& context, PreparedScene& prepared)
{
	auto& localScene = prepared.localScene;

	if (!context.useProductionForest)
		localScene = EvaluateScene(frame.stage, frame.stageTime, technicalDemo);

	auto& iceModelIndex = prepared.iceModelIndex;
	iceModelIndex = static_cast<UINT>(m_productionModels.size());
// ICEの床だけ実素材に差し替える。シーン側の配置は変えず、モデル参照だけ付け替える。
	if(localScene.iceScene&&!technicalDemo&&!m_assetDemo)
	{
		for(UINT index=0;index<m_productionModels.size();++index)
			if(m_productionModels[index].mesh.name=="ice_rink_surface"&&m_productionModels[index].mesh.ranges.size()==1)
			{iceModelIndex=index;break;}
		if(iceModelIndex<m_productionModels.size())
			for(auto& object:localScene.objects)
				if(object.stableId==100)
				{
					object.mesh=PrimitiveMesh::Imported;object.assetMesh=iceModelIndex;object.assetRange=0;
					object.material.surface=SurfaceKind::ScannedIce;
					XMStoreFloat4x4(&object.world,XMMatrixIdentity());
				}
	}

// 素材確認用に全部並べる。LOD用の派生モデルまで並べると確認にならないので除外する。
	if (m_assetDemo && !m_productionModels.empty())
	{
		localScene.objects.clear(); localScene.iceScene=false;
		SceneObject ground; ground.stableId=9000; ground.mesh=PrimitiveMesh::Plane;
		XMStoreFloat4x4(&ground.world,XMMatrixScaling(12,1,12)); ground.material.baseColor={.15f,.18f,.11f,1};
		localScene.objects.push_back(ground);
		for(UINT model=0;model<static_cast<UINT>(m_productionModels.size());++model)
			for(UINT range=0;range<m_productionModels[model].mesh.ranges.size();++range)
			{
				if(m_productionModels[model].mesh.name.starts_with("forest_")||
					m_productionModels[model].mesh.name.starts_with("fir_tree_coarse_")||
					m_productionModels[model].mesh.name.starts_with("fir_tree_far_")||
					m_productionModels[model].mesh.name.starts_with("fir_tree_impostor_")||
					m_productionModels[model].mesh.name.starts_with("perf_")||
					m_productionModels[model].mesh.name.starts_with("fir_tree_cached_"))continue;
				SceneObject object; object.stableId=9100+model*64+range; object.mesh=PrimitiveMesh::Imported;
				object.assetMesh=model; object.assetRange=range;
				float x=static_cast<float>(model%3)*2.4f-2.4f,z=static_cast<float>(model/3)*3.f;
				float scale=1;
				if(model>=6&&model<10) {x=static_cast<float>(model-6)*1.6f-2.4f;z=-2.5f;}
				if(model>=10&&model<26) {x=static_cast<float>((model-10)%8)*.65f-2.4f;z=-4.f+static_cast<float>((model-10)/8)*.65f;}
				if(model>=26) {x=static_cast<float>(model-26)*5.f-5.f;z=8;scale=.5f;}
				XMStoreFloat4x4(&object.world,XMMatrixScaling(scale,scale,scale)*XMMatrixTranslation(x,0,z));
				localScene.objects.push_back(object);
			}
		localScene.casterBounds={{-15,-2,-10},{15,20,20}};
	}

// 配置が編集されたら前フレームの履歴は捨てる。動いた物の残像を残さないため。
	if (m_sceneLayout && m_layoutRevision != m_sceneLayout->Revision())
	{
		m_layoutRevision = m_sceneLayout->Revision();
		m_historyValid = false;
		m_movedForestRanges.clear();
		m_editedForest = {};
		if (m_sceneLayout->HasOverrides(CinematicStage::Forest))
		{
			m_editedForest = m_productionForest;
			m_sceneLayout->Apply(CinematicStage::Forest, m_editedForest);

			for (const auto& object : m_editedForest.objects)
			{

				const auto placementId = SceneLayout::ModelId(CinematicStage::Forest, object);
				if (!placementId) continue;
				const auto offset = m_sceneLayout->Offset(CinematicStage::Forest, *placementId);
				if (offset.x != 0.0f || offset.y != 0.0f || offset.z != 0.0f)
					m_movedForestRanges.insert(object.stableId);
			}
		}
	}
	if (m_sceneLayout && !context.useProductionForest && !technicalDemo && !m_assetDemo &&
		m_sceneLayout->HasOverrides(frame.stage))
		m_sceneLayout->Apply(frame.stage, localScene);
	prepared.activeScene = context.useProductionForest
		? (m_editedForest.objects.empty() ? &m_productionForest : &m_editedForest) : &localScene;
	const auto& scene = *prepared.activeScene;
	if (scene.objects.size() > MaxSceneObjects) throw std::runtime_error("Scene exceeds the 2048-object draw arena.");
	const bool atmosphericStage = frame.stage == CinematicStage::Cloud || frame.stage == CinematicStage::Storm ||
		frame.stage == CinematicStage::AfterStorm || frame.stage == CinematicStage::End;
	context.cloudScene = atmosphericStage && !technicalDemo && !m_assetDemo;
	context.weather = AtmosphericWeather::Evaluate(frame.elapsed);
	context.lightning = context.cloudScene ? LightningEvents::Evaluate(frame.elapsed) : LightningEvents::State{};

// 水面オブジェクトは名前で1つだけ拾う。見つからなければ水パス自体を描かない。
	if (context.forestScene && !m_assetDemo)
	{
		for (const auto& object : scene.objects)
		{
			const bool isWater = object.mesh == PrimitiveMesh::Imported &&
				m_productionModels[object.assetMesh].mesh.name == "forest_water";
			if (!isWater) continue;
			prepared.waterObject = &object;
			break;
		}
	}
	context.drawWater = prepared.waterObject && m_waterEnabled && !m_debugView;


// 氷の軌跡は毎フレーム形が変わる。専用アリーナに直接書き、容量超過は黙って切らずに落とす。
	auto& trail = prepared.trail;
	if (scene.iceScene && m_iceTrailEnabled) trail = BuildIceTrail(frame.stageTime);
	if (trail.vertices.size() > MaxIceTrailVertices || trail.indices.size() > MaxIceTrailIndices)
		throw std::runtime_error("ICE trail exceeds the per-frame upload arena.");
	if (!trail.vertices.empty())
	{
		std::memcpy(m_mappedTrailBuffers[m_frameIndex],trail.vertices.data(),trail.vertices.size()*sizeof(SceneVertex));
		std::memcpy(static_cast<std::byte*>(m_mappedTrailBuffers[m_frameIndex])+TrailVertexBytes,
			trail.indices.data(),trail.indices.size()*sizeof(std::uint32_t));
	}
}


// カメラと反射の条件を確定させる。反射は水か氷が見える時だけ描く。常時描くと倍払いになる。
void Renderer::PrepareView(const SequenceFrame& frame, const PreparedScene& prepared, bool technicalDemo,
	bool cameraModeChanged, RenderContext& context)
{
	context.cameraState = context.freeCamera ? *context.freeCamera : frame.camera;
	if (technicalDemo || m_assetDemo)
	{
		const XMMATRIX demoView = XMMatrixLookAtLH(XMVectorSet(5, 4, -8, 1),
			XMVectorSet(0, -0.3f, 0, 1), XMVectorSet(0, 1, 0, 0));
		XMFLOAT4 rotation{};
		XMStoreFloat4(&rotation, XMQuaternionRotationMatrix(XMMatrixInverse(nullptr, demoView)));
		context.cameraState = {{5, 4, -8}, {rotation.x, rotation.y, rotation.z, rotation.w}, 50.0f, 10.4f, 4.0f};
	}
	m_camera.SetState(context.cameraState);
	context.view = m_camera.ViewMatrix();
	context.fovRadians = XMConvertToRadians(context.cameraState.fovDegrees);
	context.projection = XMMatrixPerspectiveFovLH(context.fovRadians, context.aspectRatio, NearClip, FarClip);
	context.viewProjection = context.view * context.projection;
	context.cameraWorld = XMMatrixInverse(nullptr, context.view);


// 反射は歪んで見える分、解像度を落としても気付きにくい。Previewでは半分にして稼ぐ。
	const bool halfResolutionReflection = context.useProductionForest && m_quality == QualityPreset::Preview;
	context.reflectionWidth = halfResolutionReflection ? std::max(1u, (m_width + 1) / 2) : m_width;
	context.reflectionHeightPixels = halfResolutionReflection ? std::max(1u, (m_height + 1) / 2) : m_height;
// 川が画面外なら反射も水も要らない。描く前に矩形で判定して丸ごと省く。
	if (context.drawWater && m_sceneCullingEnabled)
	{

		const auto& riverModel = m_productionModels[prepared.waterObject->assetMesh];
		auto river = riverModel.mesh.ranges.at(prepared.waterObject->assetRange).bounds;
		river.minimum.y = river.maximum.y = WaterMaterial::SurfaceHeight;
		context.drawWater = SceneVisibility::IntersectsClipVolume(river.minimum, river.maximum, context.viewProjection);
	}
	context.renderReflection = m_reflectionEnabled && (prepared.activeScene->iceScene || context.drawWater);

	context.reflectionHeight = context.drawWater ? WaterMaterial::SurfaceHeight : 0.0f;
	context.mirror = XMMatrixReflect(XMVectorSet(0, 1, 0, -context.reflectionHeight));
	context.reflectionViewProjection = context.mirror * context.view * context.projection;
	PrepareReflectionAperture(context);
// 前フレーム参照は同じカットで時間も連続している時だけ。条件が1つでも外れたら捨てる。
	const float historyDelta = frame.elapsed - m_previousElapsed;
	const bool sameShot = frame.stage == m_previousStage && frame.historyRevision == m_previousHistoryRevision;
	const bool validHistoryInterval = historyDelta >= 0.0f && historyDelta <= 0.25f;

	context.useHistory = m_historyValid && !cameraModeChanged && sameShot && validHistoryInterval;
	context.previousViewProjection = context.useHistory ? XMLoadFloat4x4(&m_previousViewProjection) : context.viewProjection;
}


// 川に映る範囲だけ反射を描きたい。ただし水面の歪みと接触AOで端が欠ける問題がある。
// だから輪郭を少し広げた平面と矩形の両方を作り、欠けずに範囲を絞る。
void Renderer::PrepareReflectionAperture(RenderContext& context)
{
	const D3D12_RECT fullView{0, 0, static_cast<LONG>(context.reflectionWidth),
		static_cast<LONG>(context.reflectionHeightPixels)};
	context.reflectionColorRect = context.reflectionGeometryRect = fullView;
	m_reflectionAperture.clear();
	if (!context.drawWater || !context.renderReflection || !m_sceneCullingEnabled || m_waterOutline.size() < 3) return;
	const XMVECTOR eye = XMVector3TransformCoord(context.cameraWorld.r[3], context.mirror);
	const float surfaceHeight = context.reflectionHeight;
	if (XMVectorGetY(eye) >= surfaceHeight - .05f) return;


// 余白はフィルタ分とAOの半径分。ここを削ると反射の縁に継ぎ目が出る。
	constexpr float filterPaddingPixels = 3.0f;
	constexpr float contactAoRadiusPixels = 48.0f;
	const float paddingPixels = filterPaddingPixels + (m_contactAoEnabled ? contactAoRadiusPixels : 0.0f);
	const float clipPaddingX = 2.0f * paddingPixels / static_cast<float>(context.reflectionWidth);
	const float clipPaddingY = 2.0f * paddingPixels / static_cast<float>(context.reflectionHeightPixels);
	const XMVECTOR clipRight = XMVector3TransformNormal(context.cameraWorld.r[0], context.mirror) /
		XMVectorGetX(context.projection.r[0]);
	const XMVECTOR clipUp = XMVector3TransformNormal(context.cameraWorld.r[1], context.mirror) /
		XMVectorGetY(context.projection.r[1]);
	const XMVECTOR clipForward = XMVector3TransformNormal(context.cameraWorld.r[2], context.mirror);
	const XMVECTOR clipW = XMMatrixTranspose(context.reflectionViewProjection).r[3];

	std::vector<XMFLOAT2> screenOutline, clippedOutline;
	screenOutline.reserve(4 + m_waterOutline.size());
	clippedOutline.reserve(4 + m_waterOutline.size());
	screenOutline.assign({{-1, -1}, {1, -1}, {1, 1}, {-1, 1}});
	m_reflectionAperture.emplace_back(0.0f, 1.0f, 0.0f, -surfaceHeight);
	for (std::size_t index = 0; index < m_waterOutline.size(); ++index)
	{
		const auto& first = m_waterOutline[index];
		const auto& second = m_waterOutline[(index + 1) % m_waterOutline.size()];
		const float deltaX = second.x - first.x;
		const float deltaZ = second.y - first.y;
		const XMVECTOR edge = XMVectorSet(deltaX, 0, deltaZ, 0);
		const XMVECTOR inward = XMVector3Normalize(XMVectorSet(-deltaZ, 0, deltaX, 0));

		const float worldPadding = WaterMaterial::ReflectionDistortionMetres + .01f;
		const XMVECTOR expandedBank = XMVectorSet(first.x, surfaceHeight, first.y, 1) - inward * worldPadding;
		const XMVECTOR normal = XMVector3Cross(edge, expandedBank - eye);
		const float toEye = -XMVectorGetX(XMVector3Dot(normal, eye));
		const float screenNormalX = XMVectorGetX(XMVector3Dot(normal, clipRight));
		const float screenNormalY = XMVectorGetX(XMVector3Dot(normal, clipUp));
		const float xSupport = std::abs(screenNormalX) * clipPaddingX;
		const float ySupport = std::abs(screenNormalY) * clipPaddingY;
		const XMVECTOR paddedPlane = XMVectorSetW(normal, toEye) + clipW * (xSupport + ySupport);
		const float length = XMVectorGetX(XMVector3Length(paddedPlane));
		if (length <= 1.e-6f || !std::isfinite(length)) continue;
		XMFLOAT4 plane;
		XMStoreFloat4(&plane, paddedPlane / length);
		m_reflectionAperture.push_back(plane);

		if (screenOutline.empty()) continue;
		const float screenDistance = XMVectorGetX(XMVector3Dot(normal, clipForward)) + length * 1.e-5f;
		const auto distanceToEdge = [&](const XMFLOAT2& point)
		{
			return screenNormalX * point.x + screenNormalY * point.y + screenDistance;
		};

		clippedOutline.clear();
		auto previous = screenOutline.back();
		float previousDistance = distanceToEdge(previous);
		for (const auto& current : screenOutline)
		{
			const float currentDistance = distanceToEdge(current);
			if ((previousDistance < 0.0f && currentDistance > 0.0f) ||
				(previousDistance > 0.0f && currentDistance < 0.0f))
			{
				const float fraction = previousDistance / (previousDistance - currentDistance);
				clippedOutline.emplace_back(std::lerp(previous.x, current.x, fraction),
					std::lerp(previous.y, current.y, fraction));
			}
			if (currentDistance >= 0.0f) clippedOutline.push_back(current);
			previous = current;
			previousDistance = currentDistance;
		}
		screenOutline.swap(clippedOutline);
	}

	if (screenOutline.empty()) return;
	float minX = 1.0f, minY = 1.0f, maxX = -1.0f, maxY = -1.0f;
	for (const auto& point : screenOutline)
	{
		minX = std::min(minX, point.x);
		minY = std::min(minY, point.y);
		maxX = std::max(maxX, point.x);
		maxY = std::max(maxY, point.y);
	}
	const float halfWidth = 0.5f * context.reflectionWidth;
	const float halfHeight = 0.5f * context.reflectionHeightPixels;
	const float left = (1.0f + minX) * halfWidth;
	const float top = (1.0f - maxY) * halfHeight;
	const float right = (1.0f + maxX) * halfWidth;
	const float bottom = (1.0f - minY) * halfHeight;
	const auto makeRect = [&](float padding)
	{
		return D3D12_RECT{
			std::max(0L, static_cast<LONG>(std::floor(left - padding))),
			std::max(0L, static_cast<LONG>(std::floor(top - padding))),
			std::min(fullView.right, static_cast<LONG>(std::ceil(right + padding))),
			std::min(fullView.bottom, static_cast<LONG>(std::ceil(bottom + padding))),
		};
	};


	constexpr float rasterGuardPixels = 2.0f;
	context.reflectionColorRect = makeRect(filterPaddingPixels + rasterGuardPixels);
	context.reflectionGeometryRect = makeRect(paddingPixels + rasterGuardPixels);
}


// シェーダへ渡す値はここで全部詰める。パス側で定数を触らせると食い違いの元になる。
void Renderer::FillFrameConstants(const SequenceFrame& frame, const SceneSnapshot& scene, RenderContext& context)
{

	auto* constants = static_cast<FrameConstants*>(m_mappedFrameConstants[m_frameIndex]);
	context.constants = constants;
	constants->environmentSh=m_environmentSh;
	constants->reflectionPlane={0,1,0,-context.reflectionHeight};
	constants->riverTerrain={WaterMaterial::SurfaceHeight,-.065f,.105f,.25f};
	const bool isForestStage = frame.stage == CinematicStage::Forest;
// IBLと接触AOは森林で効かせる前提の調整。他の場面に混ぜると意図しない明るさになる。
	const bool useImageBasedLighting = m_iblEnabled && m_environment && (m_assetDemo || isForestStage);
	const bool useContactOcclusion = m_contactAoEnabled && isForestStage && !m_assetDemo &&
		!m_productionForest.objects.empty();
	constexpr float environmentMaxMip = 9.0f;
	const float environmentStrength = m_assetDemo ? 1.0f : .55f;
	constants->environmentSettings = {useImageBasedLighting ? 1.0f : 0.0f, environmentMaxMip,
		environmentStrength, useContactOcclusion ? 1.0f : 0.0f};
	constants->textureTint = XMFLOAT4(frame.style.textureTint[0], frame.style.textureTint[1],
		frame.style.textureTint[2], frame.style.textureTint[3]);
	const auto& lightDirection = frame.style.lightDirection;
	context.directional = NormalizeDirection(XMVectorSet(lightDirection[0], lightDirection[1], lightDirection[2], 0));
	XMStoreFloat4(&constants->lightDirection, context.directional);
	constants->lightColorIntensity = XMFLOAT4(frame.style.lightColor[0], frame.style.lightColor[1],
		frame.style.lightColor[2], (m_lightMask & 1) ? frame.style.lightIntensity : 0.0f);
	XMStoreFloat4(&constants->cameraPosition, context.cameraWorld.r[3]);
	XMStoreFloat4(&constants->cameraForward, context.cameraWorld.r[2]);
	XMStoreFloat4x4(&constants->inverseViewProjection, XMMatrixTranspose(XMMatrixInverse(nullptr, context.viewProjection)));
	constants->backgroundDebug = XMFLOAT4(frame.style.clearColor[0], frame.style.clearColor[1],
		frame.style.clearColor[2], m_debugView ? 1.0f : 0.0f);

	PointLight point = scene.overrideLocalLights ? scene.pointLight : frame.style.pointLight;
	SpotLight spot = scene.overrideLocalLights ? scene.spotLight : frame.style.spotLight;
	if (!scene.overrideLocalLights)
	{
		point.position[0] += 0.3f * std::sin(frame.elapsed * 0.5f);
		point.intensity *= 0.85f + 0.15f * std::sin(frame.elapsed * 0.6f);
		spot.intensity *= 0.9f + 0.1f * std::cos(frame.elapsed * 0.4f);
	}
	for (std::size_t channel = 0; channel < 3; ++channel)
	{
		point.color[channel] *= frame.style.textureTint[channel];
		spot.color[channel] *= frame.style.lightColor[channel];
	}
	const float outerAngle = std::clamp(spot.outerConeDegrees, 0.1f, 89.0f);
	const float innerAngle = std::clamp(spot.innerConeDegrees, 0.0f, outerAngle - 0.01f);
	constants->pointPositionRange = XMFLOAT4(point.position[0], point.position[1], point.position[2], std::max(point.range, 0.001f));
	constants->pointColorIntensity = XMFLOAT4(point.color[0], point.color[1], point.color[2],
		(m_lightMask & 2) ? std::max(point.intensity, 0.0f) : 0.0f);
	constants->spotPositionRange = XMFLOAT4(spot.position[0], spot.position[1], spot.position[2], std::max(spot.range, 0.001f));
	const XMVECTOR rawDirection = XMVectorSet(spot.direction[0], spot.direction[1], spot.direction[2], 0.0f);
	const XMVECTOR direction = XMVectorGetX(XMVector3LengthSq(rawDirection)) > 0.000001f
		? XMVector3Normalize(rawDirection) : XMVectorSet(0, -1, 0, 0);
	XMFLOAT3 normalizedDirection{};
	XMStoreFloat3(&normalizedDirection, direction);
	constants->spotDirectionOuterCone = XMFLOAT4(normalizedDirection.x, normalizedDirection.y, normalizedDirection.z,
		std::cos(XMConvertToRadians(outerAngle)));
	constants->spotColorIntensity = XMFLOAT4(spot.color[0], spot.color[1], spot.color[2],
		(m_lightMask & 4) ? std::max(spot.intensity, 0.0f) : 0.0f);
	constants->spotInnerCone = XMFLOAT4(std::cos(XMConvertToRadians(innerAngle)), 0, 0, 0);
	context.shadowQuality = GetShadowQuality(m_quality);
	const auto& quality = context.shadowQuality;
	constants->cascadeFar = XMFLOAT4(CascadeFar[0], CascadeFar[1], CascadeFar[2], 0);
	constants->shadowSettings = XMFLOAT4(1.0f / quality.mapResolution, 1.0f / quality.pointResolution,
		m_shadowsEnabled ? 1.0f : 0.0f, 0.0004f);
	constexpr float shadowNear = 0.1f;
	const float pointFar = std::max(point.range, shadowNear + 0.01f);
	constants->pointNearFar = XMFLOAT4(shadowNear, pointFar, 0, 0);
	XMStoreFloat4x4(&constants->reflectionViewProjection,XMMatrixTranspose(context.reflectionViewProjection));
	constants->reflectionSettings = XMFLOAT4(context.renderReflection ? 1.0f : 0.0f,0,1.0f/m_width,1.0f/m_height);
	constants->sceneTimeWind = XMFLOAT4(frame.elapsed, context.useHistory ? m_previousElapsed : frame.elapsed, 0.35f, 0.18f);
	auto& shadowViewProjection = context.shadowViewProjection;
	context.cullShadowReceivers = context.forestScene && !m_assetDemo && m_sceneCullingEnabled && m_shadowReceiverCullingEnabled;
	XMMATRIX reflectedShadowReceivers = context.reflectionViewProjection;
	if (context.cullShadowReceivers && context.renderReflection)
	{

		const auto& rect = context.reflectionGeometryRect;
		const float reflectionWidth = static_cast<float>(context.reflectionWidth);
		const float reflectionHeight = static_cast<float>(context.reflectionHeightPixels);
		const float centerX = static_cast<float>(rect.left + rect.right) / reflectionWidth - 1.0f;
		const float centerY = 1.0f - static_cast<float>(rect.top + rect.bottom) / reflectionHeight;
		const float scaleX = reflectionWidth / static_cast<float>(rect.right - rect.left);
		const float scaleY = reflectionHeight / static_cast<float>(rect.bottom - rect.top);
		const auto crop = XMMatrixTranslation(-centerX, -centerY, 0.0f) * XMMatrixScaling(scaleX, scaleY, 1.0f);
		reflectedShadowReceivers = context.reflectionViewProjection * crop;
	}

// カスケードごとに影の行列と、影を受ける範囲を作る。受ける物が無い範囲の影は描かない。
	for (UINT cascade = 0; cascade < CascadeCount; ++cascade)
	{
		const float nearDistance = cascade == 0 ? 0.1f : CascadeFar[cascade - 1] * 0.9f;
		shadowViewProjection[cascade] = CascadeProjection(context.view, context.fovRadians, context.aspectRatio,
			nearDistance, CascadeFar[cascade], context.directional, quality.mapResolution, scene.casterBounds);
		XMStoreFloat4x4(&constants->directionalViewProjection[cascade], XMMatrixTranspose(shadowViewProjection[cascade]));
		if (context.cullShadowReceivers)
		{

			const XMVECTOR mainDepth = XMMatrixTranspose(context.view).r[2];
			const float firstReceiverDepth = cascade == 0 ? 0.0f : nearDistance;
			XMFLOAT4 mainNearDepthPlane, mainFarDepthPlane;
			XMStoreFloat4(&mainNearDepthPlane, mainDepth - XMVectorSet(0, 0, 0, firstReceiverDepth));
			XMStoreFloat4(&mainFarDepthPlane, XMVectorSet(0, 0, 0, CascadeFar[cascade]) - mainDepth);
			context.mainReceiverVolumes[cascade] = SceneVisibility::BuildDirectionalReceiverVolume(
				context.viewProjection, mainNearDepthPlane, mainFarDepthPlane, context.directional);
			if (context.renderReflection)
				context.reflectedReceiverVolumes[cascade] = SceneVisibility::BuildDirectionalReceiverVolume(
					reflectedShadowReceivers, mainNearDepthPlane, mainFarDepthPlane, context.directional);
			context.receiverMargins[cascade] = SceneVisibility::DirectionalReceiverMargin(shadowViewProjection[cascade], quality.mapResolution);
		}
	}
	const XMVECTOR spotPosition = XMVectorSet(spot.position[0], spot.position[1], spot.position[2], 1);

	const XMMATRIX spotView = XMMatrixLookAtLH(spotPosition, spotPosition + direction, SafeUp(direction));
	const float spotFov = XMConvertToRadians(outerAngle * 2.0f);
	const float spotFar = std::max(spot.range, shadowNear + 0.01f);
	const XMMATRIX spotProjection = XMMatrixPerspectiveFovLH(spotFov, 1.0f, shadowNear, spotFar);
	shadowViewProjection[CascadeCount] = spotView * spotProjection;
	XMStoreFloat4x4(&constants->spotViewProjection, XMMatrixTranspose(shadowViewProjection[CascadeCount]));
	const XMVECTOR pointPosition = XMVectorSet(point.position[0], point.position[1], point.position[2], 1);
	const XMMATRIX pointProjection = XMMatrixPerspectiveFovLH(XM_PIDIV2, 1.0f, shadowNear, pointFar);
	const std::array<XMFLOAT3, 6> faceDirections{{{1,0,0}, {-1,0,0}, {0,1,0}, {0,-1,0}, {0,0,1}, {0,0,-1}}};
	const std::array<XMFLOAT3, 6> faceUps{{{0,1,0}, {0,1,0}, {0,0,-1}, {0,0,1}, {0,1,0}, {0,1,0}}};
	for (UINT face = 0; face < 6; ++face)
		shadowViewProjection[CascadeCount + 1 + face] = XMMatrixLookAtLH(pointPosition,
			pointPosition + XMLoadFloat3(&faceDirections[face]), XMLoadFloat3(&faceUps[face])) * pointProjection;
// 反射用定数は本編のコピーからカメラだけ鏡像に差し替える。全部詰め直すと差分がずれる。
	auto* reflectionConstants = reinterpret_cast<FrameConstants*>(
		static_cast<std::byte*>(m_mappedFrameConstants[m_frameIndex])+ReflectionFrameSlot*FrameConstantStride);
	context.reflectionConstants = reflectionConstants;
	*reflectionConstants = *constants;
	XMStoreFloat4(&reflectionConstants->cameraPosition,XMVector3TransformCoord(context.cameraWorld.r[3],context.mirror));
	XMStoreFloat4(&reflectionConstants->cameraForward,XMVector3TransformNormal(context.cameraWorld.r[2],context.mirror));
	XMStoreFloat4x4(&reflectionConstants->inverseViewProjection,
		XMMatrixTranspose(XMMatrixInverse(nullptr,context.reflectionViewProjection)));
	reflectionConstants->reflectionSettings = XMFLOAT4(0,1,1.0f/context.reflectionWidth,1.0f/context.reflectionHeightPixels);
	reflectionConstants->backgroundDebug.w = 0;
}


// 次フレームが参照する履歴をここで確定する。動くシーンだけ物体位置も残す。
void Renderer::UpdateFrameHistory(const SequenceFrame& frame, FXMMATRIX viewProjection,
	const SceneSnapshot* movingScene)
{
	XMStoreFloat4x4(&m_previousViewProjection, viewProjection);
	m_previousObjectWorlds.clear();
	if (movingScene)
		for (const auto& object : movingScene->objects)
			m_previousObjectWorlds.emplace(object.stableId, object.world);
	m_previousStage = frame.stage;
	m_previousHistoryRevision = frame.historyRevision;
	m_previousElapsed = frame.elapsed;
	m_historyValid = true;
}


// 提出・Present・フェンス信号までを1か所で。計測値もここで束ねて次に渡す。
void Renderer::SubmitFrame(const SequenceFrame& frame, const D3D12_RESOURCE_BARRIER& toRenderTarget,
	std::chrono::steady_clock::time_point recordBegin, double fenceWaitMs)
{
	using Clock = std::chrono::steady_clock;
	using Milliseconds = std::chrono::duration<double, std::milli>;
	// 描き込みが終わった画像を表示側へ渡す。切り替えるのは使い方で、画像のコピーはしない。
	D3D12_RESOURCE_BARRIER toPresent = toRenderTarget;
	toPresent.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
	toPresent.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;

	m_commandList->ResourceBarrier(1, &toPresent);
	if (m_profilerEnabled) m_profiler->EndFrame(m_commandList.Get());
	Check(m_commandList->Close(), "Close command list");
	const auto recordEnd = Clock::now();
	ID3D12CommandList* commandLists[]{m_commandList.Get()};
	// GPUに命令を渡す。ここから先はCPUとGPUが別々に進む。
	m_commandQueue->ExecuteCommandLists(1, commandLists);
	const UINT syncInterval = m_presentationSync ? m_presentInterval : 0;

	LARGE_INTEGER presentQpc{};
	if (m_profilerEnabled) QueryPerformanceCounter(&presentQpc);
	const auto presentBegin = Clock::now();
	// 画面の更新を待つ場合があるため、この呼び出しの前後でCPU側の時間を測る。
	Check(m_swapChain->Present(syncInterval, 0), "Present");
	const auto presentEnd = Clock::now();
	const UINT64 fenceValue = m_nextFenceValue++;

	// 命令の末尾に通し番号を付ける。次に同じ枠を使う時、GPUがこの番号まで終えたか調べる。
	m_frameFenceValues[m_frameIndex] = fenceValue;
	Check(m_commandQueue->Signal(m_fence.Get(), fenceValue), "Signal frame fence");
	if (m_profilerEnabled)
	{
		GpuProfiler::Metadata metadata;
		metadata.frameNumber = ++m_profileFrameNumber;
		metadata.sequenceTime = frame.elapsed;
		metadata.titleTime = m_profileTitleTime;
		const auto stage = CinematicSequence::StageName(frame.stage);

		for (const wchar_t character : stage) metadata.stage.push_back(static_cast<char>(character));
		metadata.width = m_width;
		metadata.height = m_height;
		metadata.cpuRecordMs = Milliseconds(recordEnd - recordBegin).count();
		metadata.fenceWaitMs = fenceWaitMs;
		metadata.presentMs = Milliseconds(presentEnd - presentBegin).count();
		metadata.cpuSubmitMs = Milliseconds(presentBegin - recordEnd).count();
		metadata.presentQpc = presentQpc.QuadPart;
		metadata.cpuUpdateMs = m_cpuUpdateMs;
		metadata.loopIntervalMs = m_loopIntervalMs;
		metadata.loopWork = m_profileLoopWork;

		metadata.mainDraw = m_sceneStats.main;
		metadata.reflectionDraw = m_sceneStats.reflection;
		metadata.shadowDraw = m_sceneStats.shadow;
		m_profiler->MarkSubmitted(m_frameIndex, fenceValue, std::move(metadata));
	}


	m_lastRenderedIndex=m_frameIndex;
	m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
}


std::vector<GpuProfiler::Result> Renderer::CollectProfileResults(bool drain)
{

	if (drain)
	{
		WaitForGpu();
		const UINT64 completedFence = m_fence->GetCompletedValue();
		for (UINT slot = 0; slot < FrameCount; ++slot)
			m_profiler->Consume(slot, completedFence);
	}
	return m_profiler->TakeResults();
}

const GpuProfiler::Result* Renderer::LatestProfile() const { return m_profiler->Latest(); }


RenderProfileDevice Renderer::ProfileDeviceInfo() const
{

	RenderProfileDevice result;
	result.adapterName=m_adapterName;result.adapterLuid=m_adapterLuid;
	result.vendorId=m_adapterVendorId;result.deviceId=m_adapterDeviceId;result.software=m_adapterSoftware;
	result.width=m_width;result.height=m_height;
	result.gpuTimestampAvailable=m_profiler->Available();result.timestampFrequency=m_profiler->TimestampFrequency();
	DXGI_QUERY_VIDEO_MEMORY_INFO memory{};
	if(m_profileAdapter&&SUCCEEDED(m_profileAdapter->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&memory)))
	{
		result.localMemoryBudget=memory.Budget;result.localMemoryUsage=memory.CurrentUsage;
	}
	return result;
}
std::array<std::uint64_t,2> Renderer::CloudHistoryCounts() const { return m_cloud->HistoryCounts(); }


// サイズ依存の資源は全部作り直す。1つでも古い寸法が残ると描画が崩れる。
// 履歴も捨てる。解像度が変わった前フレームは参照できない。
// 前提: 先にGPUの完了を待ってから旧資源を手放す。各パスへは新しい借り物を張り直す。
// スワップチェーンのバッファ保持を手放してから作り直す順を崩さない。
void Renderer::Resize(UINT width, UINT height)
{
	if (width == 0 || height == 0 || (width == m_width && height == m_height))
	{
		return;
	}

	WaitForGpu();
	for (auto& renderTarget : m_renderTargets)
	{
		renderTarget.Reset();
	}
	m_depthBuffer.Reset();
	m_reflectionColor.Reset();
	m_reflectionDepth.Reset();
	for (auto& resource : m_gBuffer) resource.Reset();
	Check(m_swapChain->ResizeBuffers(FrameCount, width, height, BackBufferFormat, m_swapChainFlags), "ResizeBuffers");
	m_width = width;
	m_height = height;
	CreateRenderTargets();
	CreateDepthBuffer();
	CreateGBuffer();
	CreateReflectionTargets();
	CreateSceneDescriptorTables();
	m_postProcess->Resize(width, height, m_depthBuffer.Get(), m_gBuffer[3].Get());
	m_gpuParticles->RebindSceneDepth(m_depthBuffer.Get());
	m_atmosphere->Resize(width,height,m_depthBuffer.Get(),m_directionalShadow.Get(),m_reflectionDepth.Get());
	m_cloud->Resize(width,height,m_depthBuffer.Get());
	m_water->Resize(width,height,m_reflectionColor.Get(),m_environment.Get(),m_directionalShadow.Get(),m_waterNormal.Get());
	m_lastRenderedIndex=FrameCount;
	m_historyValid = false;
	m_frameIndex = m_swapChain->GetCurrentBackBufferIndex();
}


// フェンスをSignalして完了まで待つ。資源の作り直しと破棄の前だけに使う。
// 毎フレーム使うとCPUとGPUが直列になる。
void Renderer::WaitForGpu()
{
	if (!m_commandQueue || !m_fence)
	{
		return;
	}
	const UINT64 fenceValue = m_nextFenceValue++;

	Check(m_commandQueue->Signal(m_fence.Get(), fenceValue), "Signal GPU fence");
	if (m_fence->GetCompletedValue() < fenceValue)
	{
		Check(m_fence->SetEventOnCompletion(fenceValue, m_fenceEvent.get()), "SetEventOnCompletion");
		WaitForSingleObject(m_fenceEvent.get(), INFINITE);
	}
}


// 同じ枠の前回分が終わっていれば、別の枠をGPUが描いていても待たずに進める。
void Renderer::WaitForFrame(UINT frameIndex)
{
	// 番号が0なら初回。まだGPUに渡していないので、待つ相手がいない。
	const UINT64 fenceValue = m_frameFenceValues[frameIndex];
	if (fenceValue != 0 && m_fence->GetCompletedValue() < fenceValue)
	{
		// 完了の通知を予約してから眠る。CPUで何度も番号を確認し続ける必要がなくなる。
		Check(m_fence->SetEventOnCompletion(fenceValue, m_fenceEvent.get()), "SetEventOnCompletion");
		WaitForSingleObject(m_fenceEvent.get(), INFINITE);
	}
}


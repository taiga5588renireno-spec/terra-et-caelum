// ============================================================
// ファイル: RendererPasses.cpp
// RendererPasses.cpp：毎フレームのコマンド記録担当。影・反射・メイン・空・水・雲などを順に積む。
// 資源を作るのは RendererDevice.cpp 側。ここでは作り直さず、状態遷移と描画の絞り込みに集中する。
// 重い所は、描く前に落とす／状態変更を減らす／計測できるようにする、の3つで対処している。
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

#include "RendererFrameContext.h"


namespace
{
// 影を受ける領域をライトから見た矩形に絞る。深度は全範囲を残すため、
// カメラ外から影を落とす木も、影が画面に届く限り残る。
D3D12_RECT ReceiverScissor(const SceneVisibility::DirectionalReceiverVolume& volume,
    FXMMATRIX shadowToWorldTranspose, float margin, LONG size)
{
    const D3D12_RECT full{0, 0, size, size};
    float left = -1, right = 1, bottom = -1, top = 1;
    for (unsigned i = 0; i < volume.count; ++i)
    {
        XMFLOAT4 p;
        XMStoreFloat4(&p, XMVector4Transform(XMLoadFloat4(&volume.planes[i]), shadowToWorldTranspose));
        // 平面の内側に最も近い端でも届かなければ、その列または行は不要。
        const float depthSupport = std::max(0.f, p.z) + p.w + margin;
        const float rowSupport = std::max(p.y * bottom, p.y * top) + depthSupport;
        if (p.x > 1.e-5f) left = std::max(left, -rowSupport / p.x);
        if (p.x < -1.e-5f) right = std::min(right, -rowSupport / p.x);
        const float columnSupport = std::max(p.x * left, p.x * right) + depthSupport;
        if (p.y > 1.e-5f) bottom = std::max(bottom, -columnSupport / p.y);
        if (p.y < -1.e-5f) top = std::min(top, -columnSupport / p.y);
        if (!(left < right && bottom < top)) return full;
    }
    // NDCから画素へ変換し、丸め誤差に備えてさらに1画素広げる。
    const float half = .5f * size;
    return {std::max(0L, static_cast<LONG>((1 + left) * half) - 1),
            std::max(0L, static_cast<LONG>((1 - top) * half) - 1),
            std::min(size, static_cast<LONG>(std::ceil((1 + right) * half)) + 1),
            std::min(size, static_cast<LONG>(std::ceil((1 - bottom) * half)) + 1)};
}
}

// ---- 描画の結び付けと絞り込み ----
// シーン描画の共通設定をコマンドリストへ積み、後段が使うアドレス類を返す。
// 戻り値は値の写しだけで資源は所有しない。コマンドリストが記録中の前提で呼ぶ。
Renderer::DrawBindings Renderer::BindScenePipelineState()
{

	DrawBindings bindings{};
	m_commandList->SetGraphicsRootSignature(m_rootSignature.Get());
	bindings.frameAddress = m_frameConstants[m_frameIndex]->GetGPUVirtualAddress();
	bindings.firstTable = m_srvHeap->GetGPUDescriptorHandleForHeapStart();
	bindings.srvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	m_commandList->SetGraphicsRootConstantBufferView(0, bindings.frameAddress);
	ID3D12DescriptorHeap* heaps[]{m_srvHeap.Get()};
	m_commandList->SetDescriptorHeaps(1, heaps);
	m_commandList->SetGraphicsRootDescriptorTable(1, bindings.firstTable);
	m_commandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	auto& vertexView = bindings.vertexView;
	vertexView.BufferLocation = m_vertexBuffer->GetGPUVirtualAddress();
	vertexView.SizeInBytes = m_vertexCount * sizeof(SceneVertex);
	vertexView.StrideInBytes = sizeof(SceneVertex);
	m_commandList->IASetVertexBuffers(0, 1, &vertexView);
	auto& indexView = bindings.indexView;
	indexView.BufferLocation = m_indexBuffer->GetGPUVirtualAddress();
	indexView.SizeInBytes = m_indexCount * sizeof(std::uint32_t);
	indexView.Format = DXGI_FORMAT_R32_UINT;
	m_commandList->IASetIndexBuffer(&indexView);
	return bindings;
}


// 影を描いても受け手に届かない物は、影マップに入れる意味がない。反射は開口部、影は受け手の範囲で切る。
bool Renderer::DrawBoundsReachReceiver(const SceneBounds& bounds, FXMMATRIX world,
	const RenderContext& context, ScenePass pass, UINT shadowPass) const
{
	if (pass == ScenePass::Reflection && !m_reflectionAperture.empty())
		return SceneVisibility::IntersectsWorldPlanes(bounds.minimum, bounds.maximum, world, m_reflectionAperture, 0.0f);
	if (pass != ScenePass::Shadow || shadowPass >= CascadeCount || !context.cullShadowReceivers) return true;
	const float margin = context.receiverMargins[shadowPass];
	return SceneVisibility::IntersectsDirectionalReceiverVolume(
		bounds.minimum, bounds.maximum, world, context.mainReceiverVolumes[shadowPass], margin) ||
		(context.renderReflection && SceneVisibility::IntersectsDirectionalReceiverVolume(
			bounds.minimum, bounds.maximum, world, context.reflectedReceiverVolumes[shadowPass], margin));
}


// 描く前に見える物だけへ絞る。記録側を単純にして、落とした数も数えられるようにするため。
void Renderer::PrepareVisibleDraws(FXMMATRIX passViewProjection, const RenderContext& context,
	const PreparedScene& prepared, ScenePass pass, UINT shadowPass, RenderDrawStats& statistics)
{
	const bool geometryPass = pass != ScenePass::Shadow;
	const bool reflectionPass = pass == ScenePass::Reflection;
	auto& visibleDraws = m_visibleDraws;

	visibleDraws.clear();
	for (const auto& object : prepared.activeScene->objects)
	{

// 川の水面は通常ジオメトリでは描かない。水専用パスで屈折と反射を付けて描くため。
		if(object.mesh==PrimitiveMesh::Imported&&m_productionModels[object.assetMesh].mesh.name=="forest_water")continue;
		if (!geometryPass && !object.castsShadow) continue;

// Previewでは遠いカスケードの葉の影を省く。近景の影は残して、遠景の細かい影から先に削る判断。
		if(!geometryPass&&shadowPass>0&&shadowPass<3&&m_quality==QualityPreset::Preview&&
			object.mesh==PrimitiveMesh::Imported&&m_treeLodEnabled&&m_treeShadowLodEnabled&&
			m_productionModels[object.assetMesh].mesh.name.starts_with("forest_foliage_"))continue;
		if (reflectionPass && !object.appearsInReflection) continue;
		const bool trailObject = object.mesh == PrimitiveMesh::IceTrail;
		const bool importedObject = object.mesh == PrimitiveMesh::Imported;

// 木は距離とパスでモデルを選ぶ。木LOD全体の実測は20.17msから16.66msで、ここが切り替えの入口。
		UINT modelIndex = importedObject && context.forestScene && !m_movedForestRanges.contains(object.stableId)
			? SelectTreeModel(object, geometryPass, shadowPass, reflectionPass, context.freeCamera) : object.assetMesh;
		bool impostor=importedObject&&m_productionModels.at(modelIndex).mesh.name.starts_with("fir_tree_impostor_");
		// 上流を近くから見ると、遠景用の板では根元が斜面から離れて見える。
		// 近づいた木だけ立体モデルに戻す。本画面・水面反射・手前の影で同じカメラを基準にする。
		if (impostor && (geometryPass || shadowPass == 0) && object.world._43 >= 55.f)
		{
			const auto& eye = context.cameraState.position;
			const float dx = eye[0] - object.world._41;
			const float dz = eye[2] - object.world._43;
			constexpr float rootDetailDistance = 34.f;
			const float distanceSquared = dx * dx + dz * dz;
			constexpr float barkDetailDistance = 16.f;
			const float detailDistance = geometryPass ? rootDetailDistance : barkDetailDistance;
			if (distanceSquared < detailDistance * detailDistance)
			{
				const auto farTree = m_treeFarModels.find(object.assetMesh);
				const auto detailedTree = m_treeCachedModels.find(object.assetMesh);
				if (distanceSquared < barkDetailDistance * barkDetailDistance)
					modelIndex = detailedTree == m_treeCachedModels.end() ? object.assetMesh : detailedTree->second;
				else
					modelIndex = farTree == m_treeFarModels.end() ? object.assetMesh : farTree->second;
				impostor = false;
			}
		}
		if(impostor&&geometryPass) {
			const auto& bounds=m_productionModels[modelIndex].mesh.bounds;
			const auto center=XMVectorSet((bounds.minimum.x+bounds.maximum.x)*.5f,
				(bounds.minimum.y+bounds.maximum.y)*.5f,(bounds.minimum.z+bounds.maximum.z)*.5f,0);
			const auto camera=XMLoadFloat4(reflectionPass?&context.reflectionConstants->cameraPosition:&context.constants->cameraPosition);
			const auto local=XMVector3TransformCoord(camera,XMMatrixInverse(nullptr,XMLoadFloat4x4(&object.world)));

			if(XMVectorGetX(XMVector3Length(local-center))<(bounds.maximum.x-bounds.minimum.x)*.625f) {
				const auto reduced=m_forestReducedModels.find(object.assetMesh);
				modelIndex=m_quality==QualityPreset::Preview&&reduced!=m_forestReducedModels.end()?reduced->second:object.assetMesh;
				impostor=false;
			}
		}

		if(impostor&&object.assetRange!=0)continue;
		const UINT rangeIndex=impostor?0:object.assetRange;
		float nearestDepth = 0.f;
		bool cutout = false;
		if(importedObject)
		{
			++statistics.tested;
			const auto& model = m_productionModels.at(modelIndex);
			const auto& range = model.mesh.ranges.at(rangeIndex);
			const auto& bounds = range.bounds;
			const XMMATRIX world = XMLoadFloat4x4(&object.world);
			const XMMATRIX clip = world * passViewProjection;

// 視錐台の外と、影の受け手に届かない物を落とす。tested／culledを数えて、絞り込みが効いているか見る。
			if(m_sceneCullingEnabled && !SceneVisibility::IntersectsClipVolume(bounds.minimum, bounds.maximum, clip))
			{
				++statistics.culled;
				continue;
			}
			if (!DrawBoundsReachReceiver(bounds, world, context, pass, shadowPass))
			{
				++statistics.culled;
				continue;
			}
			if (context.forestScene && m_frontToBackEnabled)
			{
				nearestDepth = SceneVisibility::NearestDepth(bounds.minimum, bounds.maximum, clip);
				cutout = m_productionMaterials.at(model.materials.at(range.material)).material.cutout;
			}
		}
		if (trailObject && prepared.trail.indices.empty()) continue;
		visibleDraws.push_back({&object, modelIndex, rangeIndex, nearestDepth, cutout,impostor});
	}
// 不透明を手前から描いて早期深度を効かせ、切り抜きは後ろへ回す。同深度はID順にして毎回同じ並びにする。
	if (context.forestScene && m_frontToBackEnabled)
		std::stable_sort(visibleDraws.begin(), visibleDraws.end(), [](const VisibleDraw& a, const VisibleDraw& b)
		{

			if (a.cutout != b.cutout) return !a.cutout;
			if(a.impostor!=b.impostor)return !a.impostor;
			if (a.nearestDepth != b.nearestDepth) return a.nearestDepth < b.nearestDepth;
			return a.object->stableId < b.object->stableId;
		});
}


// 絞り込み済みの描画を実際に積む所。CPU時間は可視判定と記録で分けて測る。
// 絞り込み済みの描画を積む。contextとpreparedは借り物で、記録が終わるまで生きている前提。
// bindingsのnextDrawSlotを進めながらドロー定数を書くので、同じbindingsを使い回さない。
void Renderer::DrawVisibleScenePass(FXMMATRIX passViewProjection, const RenderContext& context,
	const PreparedScene& prepared, DrawBindings& bindings, ScenePass pass, UINT shadowPass)
{
	using Clock = std::chrono::steady_clock;
	using Milliseconds = std::chrono::duration<double, std::milli>;
	const bool geometryPass = pass != ScenePass::Shadow;
	const bool reflectionPass = pass == ScenePass::Reflection;
	auto& statistics = !geometryPass ? m_sceneStats.shadow :
		(reflectionPass ? m_sceneStats.reflection : m_sceneStats.main);
	const auto visibilityBegin = m_profilerEnabled ? Clock::now() : Clock::time_point{};
	PrepareVisibleDraws(passViewProjection, context, prepared, pass, shadowPass, statistics);
	const auto recordingBegin = m_profilerEnabled ? Clock::now() : Clock::time_point{};
	const auto& visibleDraws = m_visibleDraws;

	ID3D12PipelineState* activePipeline = nullptr;
	UINT activeTable = UINT_MAX;
	PrimitiveMesh activeMesh = PrimitiveMesh::Count;
	UINT activeModel = UINT_MAX;
	for (const auto& visible : visibleDraws)
	{
		const auto& object = *visible.object;
		const UINT modelIndex = visible.modelIndex;
		const UINT rangeIndex = visible.rangeIndex;
		const bool impostor = visible.impostor;
		const bool trailObject = object.mesh == PrimitiveMesh::IceTrail;
		const bool forestObject = object.mesh == PrimitiveMesh::ForestBatch;
		const bool importedObject = object.mesh == PrimitiveMesh::Imported;
// ドロー定数の置き場が尽きたら止める。上書きして静かに絵を壊すより、原因が分かる方がいい。
		if (bindings.nextDrawSlot >= DrawSlotCount) throw std::runtime_error("Per-frame draw constant arena is full.");
		const UINT offset = DrawArenaOffset + bindings.nextDrawSlot++ * DrawConstantStride;
		// GPUへの転送用メモリを途中で読み返さず、角度や切り抜き範囲はCPU側で計算する。
		DrawConstants draw{};
		const XMMATRIX world = XMLoadFloat4x4(&object.world);
		const XMMATRIX currentTransform = world * passViewProjection;
		XMStoreFloat4x4(&draw.world, XMMatrixTranspose(world));
		XMStoreFloat4x4(&draw.worldViewProjection, XMMatrixTranspose(currentTransform));
// 前フレームの変換も渡すのはモーション系のため。履歴が使えない場面では今の変換で代用する。
		if (geometryPass && !reflectionPass)
		{

			XMMATRIX previousWorld = world;
			if (context.useHistory && !context.useProductionForest)
			{
				const auto previous = m_previousObjectWorlds.find(object.stableId);
				if (previous != m_previousObjectWorlds.end())
					previousWorld = XMLoadFloat4x4(&previous->second);
			}
			const XMMATRIX previousTransform = previousWorld * context.previousViewProjection;
			XMStoreFloat4x4(&draw.previousWorldViewProjection, XMMatrixTranspose(previousTransform));
		}

		XMMATRIX inverseWorld = XMMatrixIdentity();
		if (geometryPass || impostor)
		{
			inverseWorld = XMMatrixInverse(nullptr, world);
			XMStoreFloat4x4(&draw.worldNormal, inverseWorld);
		}
		draw.baseColor = object.material.baseColor;
		draw.material = object.material.pbr;
		if (m_postDemo && object.stableId == 1) draw.material.w += 6.0f;
		draw.surface = XMFLOAT4(static_cast<float>(object.material.surface), object.material.uvScale.x,
			object.material.uvScale.y, object.material.useVertexMaterial ? 1.0f : 0.0f);
		UINT tableIndex=reflectionPass?1:0;
		bool staticOpaqueMesh = false;
		const auto layout = importedObject ? m_productionModels.at(modelIndex).layout : VertexLayout::Scene;
        const bool packedTree = layout != VertexLayout::Scene;
		if(importedObject)
		{
			const auto& model=m_productionModels.at(modelIndex);
			const auto& range=model.mesh.ranges.at(rangeIndex);
			const bool riverTerrain=model.mesh.name=="forest_terrain"&&model.materials.size()>=3;
			const UINT materialId=model.materials.at(riverTerrain?0:range.material);
			const auto& material=m_productionMaterials[materialId].material;

			staticOpaqueMesh = context.forestScene && m_treeLodEnabled && !material.cutout;
			draw.baseColor = material.baseColor;
			draw.baseColor.w = material.alphaCutoff;
			draw.material=material.pbr;
			const bool scannedIce = object.material.surface == SurfaceKind::ScannedIce;

			const float importedSurface = material.cutout ? 8.0f : 7.0f;
			const float surfaceCode = riverTerrain ? 10.0f : (scannedIce ? 9.0f : importedSurface);
			draw.surface = {surfaceCode, 1, 1, 0};
// インポスターは見る方向からアトラスのタイルと端数を作る。端数があると、角度の切り替わりが急にならない。
			if(impostor) {
				const auto& lo=model.mesh.bounds.minimum; const auto& hi=model.mesh.bounds.maximum;
				draw.impostorCenterRadius={(lo.x+hi.x)*.5f,(lo.y+hi.y)*.5f,(lo.z+hi.z)*.5f,(hi.x-lo.x)*.5f};
				const auto localCenter=XMLoadFloat4(&draw.impostorCenterRadius);
				const auto camera=XMLoadFloat4(reflectionPass?&context.reflectionConstants->cameraPosition:&context.constants->cameraPosition);
				const auto toward=geometryPass?XMVector3TransformCoord(camera,inverseWorld)-localCenter:
					XMVector3TransformNormal(-context.directional,inverseWorld);
				XMStoreFloat4(&draw.impostorView,XMVector3Normalize(toward));
				draw.impostorView.w=geometryPass?XMVectorGetX(XMVector3Length(toward)):0.f;
				const auto n=XMLoadFloat4(&draw.impostorView);
				auto right=XMVector3Cross(XMVectorSet(0,1,0,0),n);
				if(XMVectorGetX(XMVector3LengthSq(right))<1e-10f)right=XMVectorSet(1,0,0,0);
				right=XMVector3Normalize(right); const auto up=XMVector3Cross(n,right);
				XMStoreFloat4(&draw.impostorRight,right);XMStoreFloat4(&draw.impostorUp,up);
				const float pi=3.14159265359f;

				const float azimuthTurns = std::atan2(draw.impostorView.x, draw.impostorView.z) / (2 * pi);
				const float azimuthView = (azimuthTurns - std::floor(azimuthTurns)) * 8;
				const float elevationRadians = std::asin(std::clamp(draw.impostorView.y, -1.0f, 1.0f));
				// 川を見通す低い視点では斜め上から撮った木の根が幹の途中に重なる。
				// 水平の絵を優先し、上空へ抜けるにつれて通常の角度補間に戻す。
				const float elevationSteps = elevationRadians / (pi * .25f);
				const float blend = std::clamp((std::abs(elevationSteps) - .5f) * 2.f, 0.f, 1.f);
				const bool upstreamTree = geometryPass && object.world._43 >= 55.f;
				const float viewWeight = upstreamTree ? blend * blend * (3.f - 2.f * blend) : 1.f;
				const float elevationView = std::clamp(elevationSteps * viewWeight + 2.f, 0.f, 4.f);
				const float azimuthTile = std::floor(azimuthView);
				const float elevationTile = std::min(std::floor(elevationView), 3.0f);
				draw.impostorAtlas = {azimuthTile, elevationTile, azimuthView - azimuthTile, elevationView - elevationTile};
// 元の木の外接範囲からUVを切り取る。板いっぱいに伸ばすと、木の太さと影の形が合わなくなる。
				XMFLOAT4 crop{FLT_MAX,FLT_MAX,-FLT_MAX,-FLT_MAX};
				const auto& source=m_productionModels.at(object.assetMesh).mesh.bounds;
				for(UINT corner=0;corner<8;++corner) {
					const auto p=XMVectorSet(corner&1?source.maximum.x:source.minimum.x,
						corner&2?source.maximum.y:source.minimum.y,corner&4?source.maximum.z:source.minimum.z,0)-localCenter;
					const float z=XMVectorGetX(XMVector3Dot(p,n));
					const float scale=geometryPass?draw.impostorView.w/std::max(.1f,draw.impostorView.w-z):1.f;
					const float x=XMVectorGetX(XMVector3Dot(p,right))*scale/draw.impostorCenterRadius.w;
					const float y=XMVectorGetX(XMVector3Dot(p,up))*scale/draw.impostorCenterRadius.w;
					crop={std::min(crop.x,x),std::min(crop.y,y),std::max(crop.z,x),std::max(crop.w,y)};
				}

				draw.impostorUvBounds={.5f+crop.x*.55f,.5f-crop.w*.55f,.5f+crop.z*.55f,.5f-crop.y*.55f};
				draw.surface.x=11.f;
			}
			tableIndex=2+materialId*2+(reflectionPass?1:0);
		}
		else if(trailObject)
		{
			const bool scannedIce=prepared.iceModelIndex<m_productionModels.size();
			draw.surface.y = scannedIce ? 1.f : 0.f;
			if(scannedIce)
			{
				const auto& floor=m_productionModels[prepared.iceModelIndex];
				const UINT materialId=floor.materials.at(floor.mesh.ranges[0].material);
				tableIndex=2+materialId*2+(reflectionPass?1:0);
			}
		}
// テーブル・パイプライン・バッファは変わった時だけ差し替える。同じ状態の再設定は記録の無駄になる。
		if (tableIndex != activeTable)
		{
			auto table = bindings.firstTable;
			table.ptr += static_cast<UINT64>(tableIndex) * SceneSrvCount * bindings.srvStride;
			m_commandList->SetGraphicsRootDescriptorTable(1, table);
			activeTable = tableIndex;
		}
// パイプラインは頂点形式とパスで選ぶ。静的な不透明木は影でも軽い方へ寄せる。
		ID3D12PipelineState* pipeline = nullptr;
		if (impostor && geometryPass && draw.impostorAtlas.w == 0.f)
			pipeline = m_levelImpostorPipeline.Get();
		else if (impostor)
			pipeline = geometryPass ? m_treeImpostorPipeline.Get() : m_treeImpostorShadowPipeline.Get();
		else if (pass == ScenePass::Main && packedTree && staticOpaqueMesh)
			pipeline = m_opaqueForestPipeline.Get();
		else if (geometryPass && packedTree && draw.surface.x == 8.f)
			pipeline = m_foliagePipeline.Get();
		else if (geometryPass && packedTree)
			pipeline = staticOpaqueMesh ? m_treePackedStaticPipeline.Get() : m_treePackedPipeline.Get();
		else if (geometryPass)
			pipeline = staticOpaqueMesh ? m_treeStaticPipeline.Get() : m_pipelineState.Get();
		else if (staticOpaqueMesh && m_treeShadowLodEnabled)
			pipeline = m_treeOpaqueShadowPipeline.Get();
		else
			pipeline = packedTree ? m_treePackedShadowPipeline.Get() : m_shadowPipeline.Get();
		if (pipeline != activePipeline)
		{
			m_commandList->SetPipelineState(pipeline);
			activePipeline = pipeline;
		}
		const auto meshIndex = static_cast<std::size_t>(object.mesh);
		if (meshIndex >= m_meshes.size()) throw std::runtime_error("Scene has an invalid primitive mesh.");
		const auto& primitiveMesh = forestObject ? m_forestMeshes[meshIndex] : m_meshes[meshIndex];
		const auto& mesh = importedObject
			? m_productionModels.at(modelIndex).mesh.ranges.at(rangeIndex).geometry
			: primitiveMesh;
		const auto bufferMesh = importedObject || trailObject || forestObject ? object.mesh : PrimitiveMesh::Box;
		if (bufferMesh != activeMesh || (importedObject && modelIndex != activeModel))
		{
			auto geometryVertices = bindings.vertexView;
			auto geometryIndices = bindings.indexView;
			if (importedObject)
			{
				const auto& model = m_productionModels.at(modelIndex);
				const auto address = model.vertices->GetGPUVirtualAddress();
                const auto size = static_cast<UINT>(model.vertices->GetDesc().Width);
                geometryVertices = {address, size, sizeof(SceneVertex)};
                if (layout == VertexLayout::SharedColor)
                {
                    geometryVertices.StrideInBytes = sizeof(CompactTreeVertex);
                    geometryVertices.SizeInBytes -= sizeof(SharedTreeColors);
                }
                else if (layout == VertexLayout::Colored)
                {
                    geometryVertices.StrideInBytes = sizeof(PackedTreeVertex);
                    constexpr UINT colorOffset = offsetof(PackedTreeVertex, baseColor);
                    const D3D12_VERTEX_BUFFER_VIEW colors{address + colorOffset, size - colorOffset, sizeof(PackedTreeVertex)};
                    m_commandList->IASetVertexBuffers(1, 1, &colors);
                }
				geometryIndices.BufferLocation = model.indices->GetGPUVirtualAddress();
				geometryIndices.SizeInBytes = static_cast<UINT>(model.indices->GetDesc().Width);
				geometryIndices.Format = model.indexFormat;
			}
			else if (trailObject)
			{
				geometryVertices.BufferLocation = m_trailBuffers[m_frameIndex]->GetGPUVirtualAddress();
				geometryVertices.SizeInBytes = static_cast<UINT>(prepared.trail.vertices.size() * sizeof(SceneVertex));
				geometryIndices.BufferLocation = geometryVertices.BufferLocation + TrailVertexBytes;
				geometryIndices.SizeInBytes = static_cast<UINT>(prepared.trail.indices.size() * sizeof(std::uint32_t));
			}
			else if (forestObject)
			{
				geometryVertices.BufferLocation = m_forestVertexBuffer->GetGPUVirtualAddress();
				geometryVertices.SizeInBytes = m_forestVertexCount * sizeof(SceneVertex);
				geometryIndices.BufferLocation = m_forestIndexBuffer->GetGPUVirtualAddress();
				geometryIndices.SizeInBytes = m_forestIndexCount * sizeof(std::uint32_t);
			}
			m_commandList->IASetVertexBuffers(0, 1, &geometryVertices);
			m_commandList->IASetIndexBuffer(&geometryIndices);
			activeMesh = bufferMesh;
			activeModel = modelIndex;
		}
		// 同じ木でも幹と葉で揺れ方が違うので、材質ごとに色を選び直す。
        // ストライド0なら、すべての頂点が同じ16バイトを参照する。
        if (layout == VertexLayout::SharedColor)
        {
            const auto& asset = m_productionModels[modelIndex];
            const auto material = asset.mesh.ranges[rangeIndex].material;
            const auto colorIndex = asset.mesh.materials[material].cutout ? 1u : 0u;
            const auto tail = asset.vertices->GetGPUVirtualAddress() + asset.vertices->GetDesc().Width;
            const auto address = tail - sizeof(SharedTreeColors) + colorIndex * sizeof(XMFLOAT4);
            const D3D12_VERTEX_BUFFER_VIEW color{address, sizeof(XMFLOAT4), 0};
            m_commandList->IASetVertexBuffers(1, 1, &color);
        }
		auto* destination = static_cast<std::byte*>(m_mappedFrameConstants[m_frameIndex]) + offset;
		std::memcpy(destination, &draw, sizeof(draw));
		m_commandList->SetGraphicsRootConstantBufferView(2, bindings.frameAddress + offset);
		const auto* model = importedObject ? &m_productionModels.at(modelIndex) : nullptr;
		const auto submit = [&](MeshRange range)
		{
			++statistics.drawCalls;
			statistics.triangles += range.indexCount / 3;
			if (impostor) ++statistics.impostorDrawCalls;
			if (model)
			{
				if (model->mesh.name.starts_with("perf_")) ++statistics.reducedDrawCalls;
				if (model->mesh.name.starts_with("fir_tree_far_")) ++statistics.farLodDrawCalls;
				if (m_profilerEnabled) statistics.trianglesByModel[model->mesh.name] += range.indexCount / 3;
			}
			m_commandList->DrawIndexedInstanced(range.indexCount, 1, range.firstIndex, 0, 0);
		};
// 大きなメッシュはチャンク単位でも切る。見えるチャンクが続く間は1ドローにまとめて、細切れにしない。
		if ((geometryPass || shadowPass < CascadeCount) && context.forestScene && m_sceneCullingEnabled && model &&
			!model->mesh.ranges[rangeIndex].chunks.empty())
		{
			const auto planes = SceneVisibility::BuildClipPlanes(currentTransform);
			MeshRange visibleRun{};
			for (const auto& chunk : model->mesh.ranges[rangeIndex].chunks)
			{
				if (!SceneVisibility::IntersectsClipVolume(chunk.bounds.minimum, chunk.bounds.maximum, planes) ||
					!DrawBoundsReachReceiver(chunk.bounds, world, context, pass, shadowPass))
				{
					if (visibleRun.indexCount) submit(visibleRun);
					visibleRun = {};
					continue;
				}

				if (!visibleRun.indexCount) visibleRun.firstIndex = chunk.geometry.firstIndex;
				visibleRun.indexCount += chunk.geometry.indexCount;
			}
			if (visibleRun.indexCount) submit(visibleRun);
		}
		else submit(trailObject ? MeshRange{0, static_cast<UINT>(prepared.trail.indices.size())} : mesh);
	}
	if (m_profilerEnabled)
	{

		statistics.visibilityCpuMs += Milliseconds(recordingBegin - visibilityBegin).count();
		statistics.recordingCpuMs += Milliseconds(Clock::now() - recordingBegin).count();
	}
}


// 影マップは描く前に深度書き込みへ、終わったら読み取りへ戻す。状態の戻し忘れが一番分かりにくい壊れ方をする。
// ---- 各パスの記録 ----
// 影マップへ描いて、終わったら読み取り状態へ戻す。戻し忘れると後段のライティングで読めない。
// 資源の所有はRenderer側で、ここでは状態遷移と記録だけを行う。
void Renderer::RecordShadowPass(const RenderContext& context, const PreparedScene& prepared, DrawBindings& bindings)
{
	GpuEventScope shadowEvent(m_commandList.Get(),"Shadow maps");
	auto shadowTiming=MeasureGpuPass("Shadow");
	std::array<D3D12_RESOURCE_BARRIER, 3> shadowBarriers{};
	ID3D12Resource* shadowResources[]{m_directionalShadow.Get(), m_spotShadow.Get(), m_pointShadow.Get()};
	// 消灯した直後だけ古い影を消す。以降は空のマップを読み取り状態のまま使う。
	const std::array<bool, 3> lit{
		context.constants->lightColorIntensity.w > 0.f,
		context.constants->spotColorIntensity.w > 0.f,
		context.constants->pointColorIntensity.w > 0.f
	};
	UINT barrierCount = 0;
	for (UINT index = 0; index < lit.size(); ++index)
	{
		if (!lit[index] && m_emptyShadowMaps[index]) continue;
		shadowBarriers[barrierCount++] = TransitionBarrier(shadowResources[index],
			D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
	}
	if (!barrierCount) return;
	m_commandList->ResourceBarrier(barrierCount, shadowBarriers.data());
	m_commandList->SetPipelineState(m_shadowPipeline.Get());
	const UINT dsvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
	for (UINT pass = 0; pass < ShadowPassCount; ++pass)
	{
		const bool isDirectionalCascade = pass < CascadeCount;
		const bool isSpotShadow = pass == CascadeCount;
		const UINT lightIndex = isDirectionalCascade ? 0 : (isSpotShadow ? 1 : 2);
		const bool activeLight = lit[lightIndex];
		if (!activeLight && m_emptyShadowMaps[lightIndex]) continue;
		std::string passName;
		if (m_profilerEnabled)
		{
			if (isDirectionalCascade) passName = "Shadow cascade " + std::to_string(pass);
			else if (isSpotShadow) passName = "Shadow spot";
			else passName = "Shadow point " + std::to_string(pass - CascadeCount - 1);
			if (!activeLight) passName += " clear only";
		}
		auto shadowPassTiming = MeasureGpuPass(passName);
		const UINT resolution = isDirectionalCascade || isSpotShadow ? context.shadowQuality.mapResolution : context.shadowQuality.pointResolution;
		const D3D12_VIEWPORT shadowViewport{0, 0, static_cast<float>(resolution), static_cast<float>(resolution), 0, 1};
		D3D12_RECT shadowScissor{0, 0, static_cast<LONG>(resolution), static_cast<LONG>(resolution)};
		if (isDirectionalCascade && context.cullShadowReceivers)
		{
			const auto toWorld = XMMatrixTranspose(XMMatrixInverse(nullptr, context.shadowViewProjection[pass]));
			const float margin = context.receiverMargins[pass];
			shadowScissor = ReceiverScissor(context.mainReceiverVolumes[pass], toWorld, margin, resolution);
			if (context.renderReflection)
			{
				// 水面からだけ見える木の影も同じマップを参照する。
				const auto reflected = ReceiverScissor(context.reflectedReceiverVolumes[pass], toWorld, margin, resolution);
				UnionRect(&shadowScissor, &shadowScissor, &reflected);
			}
		}
		m_commandList->RSSetViewports(1, &shadowViewport);
		m_commandList->RSSetScissorRects(1, &shadowScissor);
		auto dsv = m_dsvHandle;
		dsv.ptr += (1 + pass) * dsvStride;
		m_commandList->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
		m_commandList->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 1, 0, 0, nullptr);

		if (activeLight)
			DrawVisibleScenePass(context.shadowViewProjection[pass], context, prepared, bindings, ScenePass::Shadow, pass);
	}

	// 点光源の6面をすべて処理してから、次のフレーム用の状態を更新する。
	for (UINT i = 0; i < lit.size(); ++i) m_emptyShadowMaps[i] = !lit[i];
	for (UINT i = 0; i < barrierCount; ++i)
		std::swap(shadowBarriers[i].Transition.StateBefore, shadowBarriers[i].Transition.StateAfter);
	m_commandList->ResourceBarrier(barrierCount, shadowBarriers.data());
}


// 空と霧はメインと反射で共通化する。反射側は鏡像カメラから見た空になるよう、行列を差し替える。
void Renderer::RecordAtmospherePass(const SequenceFrame& frame, const RenderContext& context, bool reflected,
	D3D12_CPU_DESCRIPTOR_HANDLE output)
{
	if((!context.forestScene&&!context.cloudScene)||m_debugView||(reflected&&!context.forestScene))return;
	AtmosphereFrame atmosphere;

	const XMMATRIX passWorld = reflected ? XMMatrixInverse(nullptr, context.mirror * context.view) : context.cameraWorld;
	const XMMATRIX passViewProjection = reflected ? context.reflectionViewProjection : context.viewProjection;
	XMStoreFloat4x4(&atmosphere.inverseViewProjection, XMMatrixInverse(nullptr, passViewProjection));
	for(UINT cascade=0;cascade<CascadeCount;++cascade)XMStoreFloat4x4(&atmosphere.directionalViewProjection[cascade],context.shadowViewProjection[cascade]);
	XMStoreFloat3(&atmosphere.cameraPosition,passWorld.r[3]);
	XMStoreFloat3(&atmosphere.cameraForward,passWorld.r[2]);
	XMStoreFloat3(&atmosphere.lightDirection,context.directional);
	atmosphere.lightColor={frame.style.lightColor[0],frame.style.lightColor[1],frame.style.lightColor[2]};
	atmosphere.lightIntensity=context.constants->lightColorIntensity.w;
	if (context.cloudScene)
	{
		const float cloudEntry = frame.stage == CinematicStage::Cloud ? frame.stageTime : 1.0f;
		const float skyCoverage = std::clamp(cloudEntry, 0.0f, 1.0f);
		atmosphere.highCloudCoverage = skyCoverage * (1.0f - 0.75f * context.weather.storm);
	}
// 嵐では空そのものを暗くする。雲だけ暗くしても、晴れた空が残って天気がつながらない。
	if (context.cloudScene && context.weather.storm > 0.0f)
	{
		const float skyScale = 1.0f - 0.82f * context.weather.storm;
		atmosphere.skyZenith.x *= skyScale;
		atmosphere.skyZenith.y *= skyScale;
		atmosphere.skyZenith.z *= skyScale;
		atmosphere.skyHorizon.x *= skyScale;
		atmosphere.skyHorizon.y *= skyScale;
		atmosphere.skyHorizon.z *= skyScale;
		atmosphere.lightIntensity *= context.weather.sunlight;
	}
	atmosphere.cascadeFar=CascadeFar; atmosphere.wind={.35f,0,.18f}; atmosphere.elapsed=frame.elapsed;
// タイトル表示では霧を薄くして光も少し落とす。作品の顔になる画面なので、通常再生と条件を分ける。
	atmosphere.fogDensity=m_titlePresentation ? .004f : .006f;
	atmosphere.fogColor={.54f,.61f,.60f};
	if (m_titlePresentation) atmosphere.lightIntensity *= .85f;
	atmosphere.nearClip=NearClip; atmosphere.farClip=FarClip; atmosphere.frameIndex=m_frameIndex;
	atmosphere.viewIndex=reflected?1u:0u; atmosphere.reflectionHeight=context.reflectionHeight;
	atmosphere.width=reflected?context.reflectionWidth:m_width; atmosphere.height=reflected?context.reflectionHeightPixels:m_height;
	atmosphere.shadowMapResolution=context.shadowQuality.mapResolution; atmosphere.quality=m_quality;
	atmosphere.shadowsEnabled=m_shadowsEnabled; atmosphere.fogEnabled=context.forestScene&&m_fogEnabled;
	const auto* reflectionRect = reflected ? &context.reflectionColorRect : nullptr;
	m_atmosphere->Render(m_commandList.Get(), output, atmosphere, reflectionRect);
}


// メインと平面反射は同じ遅延描画を使い回す。違うのはカメラ・描画先・解像度だけに寄せる。
// メインと平面反射で共通の遅延描画。描画先と深度は引数で切り替える借り物。
// GBufferと描画先は、終わる時に読み取り状態へ戻して次のパスへ渡す。
void Renderer::RecordDeferredView(const SequenceFrame& frame, const RenderContext& context,
	const PreparedScene& prepared, DrawBindings& bindings, bool reflectionPass, bool geometryOnly)
{
	const UINT passWidth = reflectionPass ? context.reflectionWidth : m_width;
	const UINT passHeight = reflectionPass ? context.reflectionHeightPixels : m_height;
	const D3D12_VIEWPORT passViewport{0,0,static_cast<float>(passWidth),
		static_cast<float>(passHeight),0,1};
	const D3D12_RECT passScissor{0,0,static_cast<LONG>(passWidth),
		static_cast<LONG>(passHeight)};
	m_commandList->SetGraphicsRootSignature(m_rootSignature.Get());

	ID3D12DescriptorHeap* heaps[]{m_srvHeap.Get()};
	m_commandList->SetDescriptorHeaps(1, heaps);
	m_commandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	GpuEventScope geometryEvent(m_commandList.Get(),reflectionPass ? "Planar reflection" : "GBuffer and lighting");
	const char* geometryPassName = geometryOnly
		? (reflectionPass ? "Warmup reflection geometry" : "Warmup main geometry")
		: (reflectionPass ? "Reflection geometry" : "Main geometry");
	auto geometryTiming = MeasureGpuPass(geometryPassName);
	const UINT frameSlot = reflectionPass ? ReflectionFrameSlot : MainFrameSlot;
	m_commandList->SetGraphicsRootConstantBufferView(0,
		bindings.frameAddress + frameSlot * FrameConstantStride);
	auto table = bindings.firstTable;
	if (reflectionPass) table.ptr += SceneSrvCount*static_cast<UINT64>(bindings.srvStride);
	m_commandList->SetGraphicsRootDescriptorTable(1,table);
	m_commandList->SetPipelineState(m_pipelineState.Get());
	std::array<D3D12_RESOURCE_BARRIER,4> gBarriers{};
	std::array<D3D12_CPU_DESCRIPTOR_HANDLE,4> gHandles{};
	for (UINT index = 0; index < 4; ++index)
	{
		gBarriers[index] = TransitionBarrier(m_gBuffer[index].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
			D3D12_RESOURCE_STATE_RENDER_TARGET);
		gHandles[index] = m_rtvStart;
		gHandles[index].ptr += (FrameCount+index)*m_rtvDescriptorSize;
	}

// GBufferは描く前に描画先へ切り替え、ジオメトリが終わったら読み取りへ戻してライティングで使う。
	m_commandList->ResourceBarrier(4,gBarriers.data());
	auto dsv = m_dsvHandle;
	if (reflectionPass)
	{
		const UINT dsvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
		dsv.ptr += (1 + ShadowPassCount) * dsvStride;
	}
	m_commandList->OMSetRenderTargets(4,gHandles.data(),FALSE,&dsv);
	const float zero[4]{};
	// 反射は深度1の画素で背景色を返し、色・法線・材質を読まない。
	// 本画面は空の画素でも後処理が速度を読むため、従来どおり初期化する。
	if (!reflectionPass)
		for (auto handle : gHandles) m_commandList->ClearRenderTargetView(handle,zero,0,nullptr);
	m_commandList->ClearDepthStencilView(dsv,D3D12_CLEAR_FLAG_DEPTH,1,0,0,nullptr);
	m_commandList->RSSetViewports(1,&passViewport);
	const auto& geometryScissor = reflectionPass ? context.reflectionGeometryRect : passScissor;
	m_commandList->RSSetScissorRects(1, &geometryScissor);
	const XMMATRIX passViewProjection = reflectionPass ? context.reflectionViewProjection : context.viewProjection;
	const ScenePass drawPass = reflectionPass ? ScenePass::Reflection : ScenePass::Main;
	DrawVisibleScenePass(passViewProjection, context, prepared, bindings, drawPass);

	for (auto& barrier : gBarriers) std::swap(barrier.Transition.StateBefore,barrier.Transition.StateAfter);
	m_commandList->ResourceBarrier(4,gBarriers.data());
	geometryTiming=GpuProfiler::Scope{};

	if (geometryOnly) return;
	auto* passDepth = reflectionPass ? m_reflectionDepth.Get() : m_depthBuffer.Get();
	auto passDepthBarrier = TransitionBarrier(passDepth, D3D12_RESOURCE_STATE_DEPTH_WRITE,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	m_commandList->ResourceBarrier(1,&passDepthBarrier);

	auto* passColor = reflectionPass ? m_reflectionColor.Get() : m_postProcess->SceneColor();
	auto passColorBarrier = TransitionBarrier(passColor, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
		D3D12_RESOURCE_STATE_RENDER_TARGET);
	m_commandList->ResourceBarrier(1,&passColorBarrier);
	auto output = context.hdrRtv;
	if (reflectionPass)
	{
		output = m_rtvStart;
		output.ptr += (FrameCount+4)*m_rtvDescriptorSize;
	}
	m_commandList->OMSetRenderTargets(1,&output,FALSE,nullptr);
// ライティングはフルスクリーン1枚。反射の時は水面に映る範囲だけへシザーを絞る。
	auto lightingTiming=MeasureGpuPass(reflectionPass?"Reflection lighting":"Main lighting");
	m_commandList->ClearRenderTargetView(output, frame.style.clearColor.data(), 0, nullptr);
	m_commandList->SetPipelineState(m_lightingPipeline.Get());
	m_commandList->SetGraphicsRootDescriptorTable(1,table);
	if (reflectionPass) m_commandList->RSSetScissorRects(1, &context.reflectionColorRect);
	m_commandList->DrawInstanced(3,1,0,0);
	lightingTiming=GpuProfiler::Scope{};
// 反射側にも空と霧を入れてから、色と深度の状態を戻す。戻し忘れると次の水パスで読めなくなる。
	if (reflectionPass)
	{

		if(context.forestScene&&!m_debugView)
		{
			GpuEventScope reflectedAir(m_commandList.Get(),"Reflected sky and fog");
			auto reflectedAirTiming=MeasureGpuPass("Reflection atmosphere");
			RecordAtmospherePass(frame, context, true, output);
		}

		std::swap(passColorBarrier.Transition.StateBefore,passColorBarrier.Transition.StateAfter);
		m_commandList->ResourceBarrier(1,&passColorBarrier);
		std::swap(passDepthBarrier.Transition.StateBefore,passDepthBarrier.Transition.StateAfter);
		m_commandList->ResourceBarrier(1,&passDepthBarrier);
	}
}


// 水は反射・屈折・影・環境をまとめて受ける専用パス。川の見た目はここで決まる。
// 水専用パスへ材料を渡して記録させる。waterObjectは借り物で、記録中だけ有効。
// 反射や深度の資源はRenderer所有で、水側はSRVで借りるだけ。
void Renderer::RecordWaterPass(const SequenceFrame& frame, const RenderContext& context, const SceneObject& waterObject)
{
	GpuEventScope waterEvent(m_commandList.Get(),"Water optics");
	auto waterTiming=MeasureGpuPass("Water");

	WaterFrame water;
	XMStoreFloat4x4(&water.viewProjection, context.viewProjection);
	XMStoreFloat4x4(&water.previousViewProjection,context.previousViewProjection);
	XMStoreFloat4x4(&water.inverseViewProjection,XMMatrixInverse(nullptr,context.view*context.projection));
	XMStoreFloat4x4(&water.reflectionViewProjection,context.reflectionViewProjection);
	for (UINT cascade = 0; cascade < CascadeCount; ++cascade)
		XMStoreFloat4x4(&water.directionalViewProjection[cascade], context.shadowViewProjection[cascade]);
	XMStoreFloat3(&water.cameraPosition, context.cameraWorld.r[3]);
	XMStoreFloat3(&water.cameraRight, context.cameraWorld.r[0]);
	XMStoreFloat3(&water.cameraUp, context.cameraWorld.r[1]);
	XMStoreFloat3(&water.lightDirection, context.directional);
	water.lightColor={frame.style.lightColor[0],frame.style.lightColor[1],frame.style.lightColor[2]};
	water.lightIntensity=context.constants->lightColorIntensity.w; water.cascadeFar=CascadeFar;
	water.environmentIntensity=m_iblEnabled?.55f:0.f;
	water.elapsed=m_waterClockOverride>=0 ? m_waterClockOverride:frame.elapsed;
	water.flowSpeed=m_waterFlowSpeed;
	water.titlePresentation = m_titlePresentation;
	water.surfaceHeight=WaterMaterial::SurfaceHeight;
	water.obstacleMask=m_waterObstacleMask;
// レイアウトで動かした障害物は流れのマスクから外す。見た目の位置と水の避け方がずれると嘘っぽくなる。
	if (m_sceneLayout && m_sceneLayout->HasOverrides(CinematicStage::Forest))
	{
		for (unsigned index = 0; index < RiverFlow::ObstacleCount; ++index)
		{
			const auto offset = m_sceneLayout->RiverObstacleOffset(index);

			if (offset.x != 0 || offset.y != 0 || offset.z != 0)
				water.obstacleMask &= ~(1u << index);
		}
	}

	const float reflectionScaleX = static_cast<float>(context.reflectionWidth) / m_width;
	const float reflectionScaleY = static_cast<float>(context.reflectionHeightPixels) / m_height;
	water.reflectionViewportScale = {reflectionScaleX, reflectionScaleY};
	water.frameIndex=m_frameIndex;water.reflectionEnabled=context.renderReflection;
	water.refractionEnabled=m_waterRefractionEnabled;water.shadowsEnabled=m_shadowsEnabled;
	water.shadowResolution=context.shadowQuality.mapResolution;water.debugView=m_waterDebugView;
	const auto& model=m_productionModels[waterObject.assetMesh];
	D3D12_VERTEX_BUFFER_VIEW waterVertices{model.vertices->GetGPUVirtualAddress(),static_cast<UINT>(model.vertices->GetDesc().Width),sizeof(SceneVertex)};
	D3D12_INDEX_BUFFER_VIEW waterIndices{model.indices->GetGPUVirtualAddress(),static_cast<UINT>(model.indices->GetDesc().Width),model.indexFormat};

	auto velocityRtv = m_rtvStart;
	velocityRtv.ptr += (FrameCount + 3) * m_rtvDescriptorSize;
	m_water->Render(m_commandList.Get(),m_postProcess->SceneColor(),context.hdrRtv,m_depthBuffer.Get(),m_dsvHandle,
		m_gBuffer[3].Get(),velocityRtv,waterVertices,waterIndices,model.mesh.ranges[waterObject.assetRange].geometry,water);
}


// 雲海はレイマーチングで描く一番重い所。Preview 1080pで3.39ms（RTX 3050 Laptop）が今の実測。
// 雲パスへ今の条件を渡して記録させる。履歴を使うかどうかはここで決める。
// 雲側の資源は雲オブジェクト所有で、ここでは作り直さない。
void Renderer::RecordCloudPass(const SequenceFrame& frame, const RenderContext& context)
{
	GpuEventScope cloudEvent(m_commandList.Get(),"Volumetric cloud");
	auto cloudTiming=MeasureGpuPass("Cloud");

	CloudFrame cloud;
	XMStoreFloat4x4(&cloud.viewProjection, context.viewProjection);
	XMStoreFloat4x4(&cloud.inverseViewProjection,XMMatrixInverse(nullptr,context.view*context.projection));
	XMStoreFloat3(&cloud.cameraPosition,context.cameraWorld.r[3]);
	XMStoreFloat3(&cloud.lightDirection,context.directional);
	const float directionalIntensity = context.constants->lightColorIntensity.w;
	cloud.lightRadiance = {frame.style.lightColor[0] * directionalIntensity * context.weather.sunlight,
		frame.style.lightColor[1] * directionalIntensity * context.weather.sunlight,
		frame.style.lightColor[2] * directionalIntensity * context.weather.sunlight};
	cloud.bottom=context.weather.cloudBottom;
	if (m_sceneLayout)
	{

// 雲の配置は晴れ→嵐→回復で補間する。場面の切り替わりで雲が跳ぶと、一気に作り物に見える。
		const float cloudToStorm = AtmosphericWeather::Ramp(frame.elapsed, 52.0f, 56.0f);
		const float stormToClearing = AtmosphericWeather::Ramp(frame.elapsed, 70.0f, 74.0f);
		const auto clear = m_sceneLayout->Offset(CinematicStage::Cloud, SceneLayout::CloudFieldId);
		const auto storm = m_sceneLayout->Offset(CinematicStage::Storm, SceneLayout::CloudFieldId);
		const auto clearing = m_sceneLayout->Offset(CinematicStage::AfterStorm, SceneLayout::CloudFieldId);
		const auto stormApproachOffset = XMVectorLerp(XMLoadFloat3(&clear), XMLoadFloat3(&storm), cloudToStorm);
		const auto currentCloudOffset = XMVectorLerp(stormApproachOffset, XMLoadFloat3(&clearing), stormToClearing);
		XMStoreFloat3(&cloud.offset, currentCloudOffset);
	}
	cloud.top=context.weather.cloudTop;
	cloud.recoveryCrownHeight=context.weather.recoveryCrownHeight;
	cloud.coverage=context.weather.coverage;
	cloud.extinction=context.weather.extinction;
	cloud.storm=context.weather.storm;
	cloud.clearing=context.weather.clearing;
	cloud.hazeEnabled=m_fogEnabled;
	cloud.flash=context.lightning.flash;
	cloud.lightningPosition=context.lightning.position;
	cloud.boltIntensity=context.lightning.bolt;
	if (context.lightning.eventIndex < LightningEvents::Events.size())
	{
		const auto& event=LightningEvents::Events[context.lightning.eventIndex];
		cloud.lightning=LightningEvents::BuildBolt(event);
		cloud.violetLightning=event.horizontalViolet;
	}
	if (m_sceneLayout)
	{

		if (const auto preview = m_sceneLayout->ActiveDebugStrike(frame.stage, frame.stageTime, frame.playing))
		{
			const auto& [strike, age] = *preview;
			const float pulse = LightningEvents::Pulse(age, 0, .012f, .15f);
			cloud.flash = 1.15f * pulse;
			cloud.lightningPosition = strike.position;
			cloud.boltIntensity = .45f * pulse;
			cloud.lightning = LightningEvents::BuildBoltAt(LightningEvents::Events.front(), strike.position);
			cloud.violetLightning = true;
		}
	}
	cloud.wind={context.weather.meanWind[0],context.weather.meanWind[1],context.weather.meanWind[2]};
	cloud.elapsed=frame.elapsed;
	cloud.frameIndex=m_frameIndex;
	cloud.historyRevision=frame.historyRevision;
// フリーカメラでは時間方向の履歴を使わない。カメラが跳ぶと、前フレームの雲が残像になるため。
	cloud.temporalEnabled=!context.freeCamera;
	cloud.quality=m_quality;
	m_cloud->Render(m_commandList.Get(),context.hdrRtv,cloud,m_profilerEnabled?m_profiler.get():nullptr);
}


// 粒子パスへ条件を渡す。rainParticlesで雨か通常かを切り替える。
// 粒子バッファは粒子オブジェクト所有。深度は借り物として渡す。
void Renderer::RecordParticlePass(const SequenceFrame& frame, const RenderContext& context, bool rainParticles)
{
	GpuEventScope particleEvent(m_commandList.Get(),"GPU particles");
	auto particleTiming=MeasureGpuPass("Particle");

	GpuParticleFrame particles;
	XMStoreFloat4x4(&particles.viewProjection, context.viewProjection);  
	XMStoreFloat3(&particles.cameraPosition,context.cameraWorld.r[3]);
	XMStoreFloat3(&particles.cameraRight,context.cameraWorld.r[0]);
	XMStoreFloat3(&particles.cameraUp,context.cameraWorld.r[1]);
	XMStoreFloat3(&particles.cameraForward,context.cameraWorld.r[2]);
	XMStoreFloat3(&particles.lightDirection,context.directional);
	particles.lightRadiance={context.constants->lightColorIntensity.x*context.constants->lightColorIntensity.w,
		context.constants->lightColorIntensity.y*context.constants->lightColorIntensity.w,
		context.constants->lightColorIntensity.z*context.constants->lightColorIntensity.w};
	particles.pointPositionRange=context.constants->pointPositionRange;
	particles.pointColorIntensity=context.constants->pointColorIntensity;
	particles.spotPositionRange=context.constants->spotPositionRange;
	particles.spotDirectionOuterCone=context.constants->spotDirectionOuterCone;
	particles.spotColorIntensity=context.constants->spotColorIntensity;
	particles.spotInnerCone=context.constants->spotInnerCone;
	particles.iceTime = frame.stageTime;
	particles.nearClip = NearClip;
	particles.farClip = FarClip;
	if (context.forestScene)
	{
		particles.mode = ParticleMode::Forest;

		particles.fragmentsEnabled = false;
		particles.elapsedTime = frame.elapsed;
		particles.wind = {0.35f,0,0.18f};
	}
	else if (rainParticles)
	{
		particles.mode = ParticleMode::Rain;
		particles.fragmentsEnabled = false;
		particles.elapsedTime = frame.elapsed;
		particles.opacity = context.weather.rain;

		constexpr float verticalRainSpeed = -9.0f;
		particles.wind = {context.weather.wind[0], verticalRainSpeed, context.weather.wind[2]};
		particles.rainDisplacement = {context.weather.windDisplacement[0], verticalRainSpeed * frame.elapsed,
			context.weather.windDisplacement[2]};
		if (!context.freeCamera)
		{
			const auto velocity = AtmosphericWeather::CameraVelocity(frame.elapsed);
			particles.cameraVelocity = {velocity[0],velocity[1],velocity[2]};
		}
		particles.lightRadiance.x *= context.weather.sunlight;
		particles.lightRadiance.y *= context.weather.sunlight;
		particles.lightRadiance.z *= context.weather.sunlight;
// 雨は稲光で明るくする。空だけ光って雨粒が暗いと、光源の位置が合って見えない。
		particles.lightRadiance.x += .72f * context.lightning.flash;
		particles.lightRadiance.y += .84f * context.lightning.flash;
		particles.lightRadiance.z += 1.12f * context.lightning.flash;
	}
	particles.width = m_width;
	particles.height = m_height;
	particles.frameIndex = m_frameIndex;
	particles.quality = m_quality;
	m_gpuParticles->Render(m_commandList.Get(),context.hdrRtv,particles);
}


// 最後にHDRから表示用へ変換する。露出やブルームなど、場面ごとの絵作りはここへ集める。
// 最後の変換を記録し、深度を次フレームが使える状態へ戻して終える。
// 出力先は借り物で、所有は呼び出し側。
void Renderer::RecordPostProcessPass(const SequenceFrame& frame, const RenderContext& context,
	D3D12_CPU_DESCRIPTOR_HANDLE output)
{

	const auto hdrBarrier = TransitionBarrier(m_postProcess->SceneColor(), D3D12_RESOURCE_STATE_RENDER_TARGET,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	m_commandList->ResourceBarrier(1,&hdrBarrier);
	PostProcessSettings post;
	post.exposureEv = frame.postProcess.exposureEv;
	post.bloomThreshold = frame.postProcess.bloomThreshold;
	post.bloomStrength = frame.postProcess.bloomIntensity;
	post.saturation = frame.postProcess.saturation;
	post.colorTint = frame.postProcess.colorTint;
	post.motionScale = frame.postProcess.motionBlurStrength;
	post.maxDofRadiusPixels = frame.postProcess.dofStrength;
	post.vignette = frame.postProcess.vignette;
	post.whiteBlend = m_transitionEnabled && !context.freeCamera ? frame.postProcess.whiteBlend : 0;
	post.blackBlend = m_transitionEnabled && !context.freeCamera ? frame.postProcess.blackBlend : 0;
	// 森林の最後と雲海の最初で同じ霧を通過する。前後のシーンを同時に描かずに接続する。
	if (m_transitionEnabled && !m_titlePresentation && !frame.forestOnly && !context.freeCamera &&
		(frame.stage == CinematicStage::Forest || frame.stage == CinematicStage::Cloud))
	{
		const float seconds = frame.elapsed - 2.f * CinematicSequence::SceneDuration;
		const float entering = AtmosphericWeather::Ramp(seconds, -1.35f, 0.f);
		const float leaving = AtmosphericWeather::Ramp(seconds, 0.f, 1.25f);
		post.cloudEntrySeconds = seconds;
		post.cloudEntryOpacity = entering * (1.f - leaving);
	}
	if (m_titlePresentation)
	{

		post.overlayOpacity = 1.0f - std::clamp(post.blackBlend, 0.0f, 1.0f);
	}
	else if (m_cinematicMenuAvailable && CinematicMenu::PageFor(frame.stage) == CinematicMenu::Page::End)
	{
		post.overlayOpacity = 1.0f;
	}
	post.focusDistance = context.cameraState.focusDistance;
	post.aperture = context.cameraState.aperture;
	post.nearClip = NearClip;
	post.farClip = FarClip;
	post.bloomEnabled = m_bloomEnabled;

// 被写界深度は雲の場面とフリーカメラでは切る。雲海の広がりをぼかすと、見せたい所が消えるため。
	post.dofEnabled = m_dofEnabled && !context.cloudScene && !context.freeCamera;
	post.motionEnabled = m_motionEnabled && !context.freeCamera;
	post.debugGBuffer = m_debugView;
	{
		GpuEventScope postEvent(m_commandList.Get(),"HDR post processing");
		auto postTiming = MeasureGpuPass("PostProcess");
		m_postProcess->Render(m_commandList.Get(), output, post);
	}

// 深度を深度書き込みへ戻して次フレームへ渡す。パスの終わりで状態を揃えるのが約束。
	const auto depthBarrier = TransitionBarrier(m_depthBuffer.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
		D3D12_RESOURCE_STATE_DEPTH_WRITE);
	m_commandList->ResourceBarrier(1, &depthBarrier);
}


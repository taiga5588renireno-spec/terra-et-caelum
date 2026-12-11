// ============================================================
// ファイル: WaterRenderer.cpp
// 川面の描画。問題は、川底の石が見える透明感と、木々が映る反射を両立させること。
// 考えたのは、不透明シーンをコピーして屈折で読み、別に描いた反射を重ねる形。
// 波は川の流れに沿わせ、岩のまわりでは流れを曲げる。計算はWater.hlsl、材料集めがここ。
// ============================================================
#include "../h/PlaybackShader.h"
#include "WaterRenderer.h"
#include "GpuCapture.h"
#include "RiverFlowData.h"

#include <Windows.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <string>

using namespace DirectX;
using Microsoft::WRL::ComPtr;

namespace
{
	// HDRのまま扱う。トーンマップ前の明るさを残さないと、水面の光の跳ねが潰れる。
	constexpr DXGI_FORMAT ColorFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
	constexpr DXGI_FORMAT DepthFormat = DXGI_FORMAT_R32_TYPELESS;
	constexpr DXGI_FORMAT VelocityFormat = DXGI_FORMAT_R16G16_FLOAT;

	void CheckWater(HRESULT result, const char* operation)
	{
		if (FAILED(result)) throw std::runtime_error(std::string(operation) + " failed.");
	}

	std::wstring WaterShaderPath()
	{
		wchar_t path[MAX_PATH]{};
		const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
		if (length == 0 || length >= MAX_PATH) throw std::runtime_error("Could not locate Water.hlsl.");
		const std::wstring executable(path, length);
		return executable.substr(0, executable.find_last_of(L"\\/") + 1) + L"Water.hlsl";
	}

	D3D12_RESOURCE_BARRIER WaterTransition(ID3D12Resource* resource,
		D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
	{
		D3D12_RESOURCE_BARRIER barrier{};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
		return barrier;
	}
	// コピーできる形かどうかを先に確かめる。サイズや形式が違うと、絵が壊れる前に止めたい。
	// コピー先として使える形か確かめる。resourceは借り物で、nullなら使えない扱い。
	bool CopyCompatible(ID3D12Resource* resource, UINT width, UINT height, DXGI_FORMAT format)
	{
		if (!resource) return false;

		const auto description = resource->GetDesc();
		return description.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
			description.Width == width && description.Height == height &&
			description.DepthOrArraySize == 1 && description.MipLevels == 1 &&
			description.Format == format && description.SampleDesc.Count == 1 &&
			description.SampleDesc.Quality == 0;
	}
}


// 生成の順番は、パイプライン→定数→SRVの器→コピー先→借り物の登録。
// コピー先がSRV枠の先頭2つを占めるので、器を先に用意しておく必要がある。
// deviceはComPtrで保持する。reflection・environment・影・法線はSRVへ焼く借り物で、
// 差し替えたらRebindResourcesかResizeで張り直す。失敗は例外。
// 定数はMapしっぱなしで、破棄時にUnmapする。破棄前にGPUが読み終わっている前提。
WaterRenderer::WaterRenderer(ID3D12Device* device, UINT width, UINT height,
	ID3D12Resource* reflection, ID3D12Resource* environment, ID3D12Resource* directionalShadow, ID3D12Resource* normalTexture)
	: m_device(device), m_width(std::max(1u, width)), m_height(std::max(1u, height))
{
	if (!device) throw std::runtime_error("WaterRenderer needs a D3D12 device.");

	// HLSL側のcbufferとずれていないかの見張り。項目を足したらここが落ちて気付ける。
	static_assert(sizeof(Constants) == 800);
	static_assert(offsetof(Constants, opticalSettings) == 608);
	static_assert(offsetof(Constants, normalSettings) == 656);
	static_assert(offsetof(Constants, secondarySettings) == 672);
	static_assert(offsetof(Constants, flowObstacles) == 688);
	static_assert(offsetof(Constants, flowSettings) == 752);
	static_assert(offsetof(Constants, wakeSettings) == 768);
	static_assert(offsetof(Constants, reflectionViewportScale) == 784);
	static_assert(RiverFlow::MaxObstacles == 4 && RiverFlow::ObstacleCount <= RiverFlow::MaxObstacles);
	CreatePipeline();
	CreateConstantBuffers();
	D3D12_DESCRIPTOR_HEAP_DESC heap{};
	heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	heap.NumDescriptors = SrvCount;
	heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
	CheckWater(m_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&m_srvHeap)), "Create water SRV heap");
	m_srvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	CreateCopyTargets();
	RebindResources(reflection, environment, directionalShadow, normalTexture);
}

// Mapしたまま終わらないよう、定数バッファの対応付けだけ外す。
WaterRenderer::~WaterRenderer()
{

	for (UINT frame = 0; frame < FrameCount; ++frame)
		if (m_constants[frame] && m_mapped[frame]) m_constants[frame]->Unmap(0, nullptr);
}


// SRV枠の住所計算。indexは枠の並び前提で、範囲の確認はしない。
D3D12_CPU_DESCRIPTOR_HANDLE WaterRenderer::Srv(UINT index) const
{
	auto handle = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<SIZE_T>(index) * m_srvStride;
	return handle;
}


// ルートシグネチャは定数1つ＋SRV表1つに絞る。渡すものが増えても表の中身で済ませたい。
void WaterRenderer::CreatePipeline()
{
	D3D12_DESCRIPTOR_RANGE range{};
	range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	range.NumDescriptors = SrvCount;
	D3D12_ROOT_PARAMETER parameters[2]{};

	parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	parameters[0].Descriptor.ShaderRegister = 0;
	parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
	parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[1].DescriptorTable = {1, &range};
	parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	// 画面系はClamp、繰り返す法線はWrap、影は比較サンプラ。用途で分けると端の破綻が減る。
	// 反射や屈折で画面外を引いたときに、反対側の絵が回り込むのは避けたい。
	D3D12_STATIC_SAMPLER_DESC samplers[3]{};
	for (UINT index = 0; index < 2; ++index)
	{
		samplers[index].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
		samplers[index].AddressU = samplers[index].AddressV = samplers[index].AddressW =
			index == 0 ? D3D12_TEXTURE_ADDRESS_MODE_CLAMP : D3D12_TEXTURE_ADDRESS_MODE_WRAP;
		samplers[index].ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
		samplers[index].MaxLOD = D3D12_FLOAT32_MAX;
		samplers[index].ShaderRegister = index;
		samplers[index].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	}
	auto& shadowSampler = samplers[2];
	shadowSampler.Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
	shadowSampler.AddressU = shadowSampler.AddressV = shadowSampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
	shadowSampler.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
	shadowSampler.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
	shadowSampler.MaxLOD = D3D12_FLOAT32_MAX;
	shadowSampler.ShaderRegister = 2;
	shadowSampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

	D3D12_ROOT_SIGNATURE_DESC signature{};
	signature.NumParameters = 2;
	signature.pParameters = parameters;
	signature.NumStaticSamplers = 3;
	signature.pStaticSamplers = samplers;
	signature.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	ComPtr<ID3DBlob> serialized, errors;
	const HRESULT serialization = D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1,
		&serialized, &errors);
	if (FAILED(serialization))
		throw std::runtime_error(errors ? static_cast<const char*>(errors->GetBufferPointer()) : "Serialize water root signature failed.");
	CheckWater(m_device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
		IID_PPV_ARGS(&m_rootSignature)), "Create water root signature");

	// シェーダのコンパイル失敗は、入口名と診断を付けて出す。直す場所をすぐ特定するため。
	const auto path = WaterShaderPath();
	const auto compile = [&](const char* entry, const char* profile, ComPtr<ID3DBlob>& shader)
	{
		errors.Reset();
		const HRESULT result = LoadPlaybackShader(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
			entry, profile, D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &shader, &errors);
		if (FAILED(result))
			throw std::runtime_error(std::string("Water shader ") + entry + ": " +
				(errors ? static_cast<const char*>(errors->GetBufferPointer()) : "compile failed without diagnostics."));
	};
	ComPtr<ID3DBlob> vertex, pixel;
	compile("WaterVS", "vs_5_0", vertex);
	compile("WaterPS", "ps_5_0", pixel);

	// 頂点は位置だけ。水面の高さは定数で決めるので、メッシュ側に持たせない。
	// ブレンドで誤魔化さずシェーダで合成して上書きし、深度も書く。後の処理と辻褄を合わせるため。
	const D3D12_INPUT_ELEMENT_DESC input{"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,
		D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0};
	D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
	pipeline.pRootSignature = m_rootSignature.Get();
	pipeline.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
	pipeline.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
	pipeline.InputLayout = {&input, 1};
	for (UINT target = 0; target < 2; ++target)
	{
		auto& blend = pipeline.BlendState.RenderTarget[target];
		blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
		blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
		blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		blend.LogicOp = D3D12_LOGIC_OP_NOOP;
		blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
	}
	pipeline.BlendState.IndependentBlendEnable = TRUE;
	pipeline.SampleMask = UINT_MAX;
	pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
	pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
	pipeline.RasterizerState.DepthClipEnable = TRUE;
	pipeline.DepthStencilState.DepthEnable = TRUE;
	pipeline.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
	pipeline.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
	pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
	pipeline.NumRenderTargets = 2;
	pipeline.RTVFormats[0] = ColorFormat;
	pipeline.RTVFormats[1] = VelocityFormat;
	pipeline.DSVFormat = DXGI_FORMAT_D32_FLOAT;
	pipeline.SampleDesc.Count = 1;
	CheckWater(m_device->CreateGraphicsPipelineState(&pipeline, IID_PPV_ARGS(&m_pipeline)), "Create water pipeline");
}


// 定数はUploadヒープにフレーム数ぶん。毎フレーム書くものは、読まれている最中の上書きを避ける。
// 定数はフレーム分をMapしっぱなしにする。m_mappedはm_constantsが生きている間だけ有効。
// 書く枠はframeIndexで分け、その枠をGPUが読み終わってから書く前提。
void WaterRenderer::CreateConstantBuffers()
{
	D3D12_HEAP_PROPERTIES heap{};
	heap.Type = D3D12_HEAP_TYPE_UPLOAD;
	heap.CreationNodeMask = heap.VisibleNodeMask = 1;
	D3D12_RESOURCE_DESC description{};
	description.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;

	constexpr UINT64 alignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
	description.Width = (sizeof(Constants) + alignment - 1) & ~(alignment - 1);
	description.Height = description.DepthOrArraySize = description.MipLevels = 1;
	description.SampleDesc.Count = 1;
	description.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	for (UINT frame = 0; frame < FrameCount; ++frame)
	{
		CheckWater(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
			D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_constants[frame])), "Create water constants");
		const D3D12_RANGE noRead{0, 0};
		CheckWater(m_constants[frame]->Map(0, &noRead, &m_mapped[frame]), "Map water constants");
	}
}


// 屈折の材料になる不透明色と深度のコピー先。ここが無いと川底の石を歪めて読めない。
// 深度も写すのは、水の厚みで吸収の強さを変えるため。浅い所は石が残り、深い所は水の色になる。
// コピー先の所有はこのクラス。作り直す時は旧コピー先をGPUが読み終わっている前提。
void WaterRenderer::CreateCopyTargets()
{
	D3D12_HEAP_PROPERTIES heap{};
	heap.Type = D3D12_HEAP_TYPE_DEFAULT;
	heap.CreationNodeMask = heap.VisibleNodeMask = 1;
	D3D12_RESOURCE_DESC description{};
	description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
	description.Width = m_width;
	description.Height = m_height;
	description.DepthOrArraySize = description.MipLevels = 1;
	description.SampleDesc.Count = 1;
	description.Format = ColorFormat;
	description.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
	CheckWater(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&m_opaqueColor)), "Create water opaque HDR copy");

	description.Format = DepthFormat;
	description.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
	CheckWater(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
		D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&m_opaqueDepth)), "Create water opaque depth copy");
	D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
	srv.Format = ColorFormat;
	srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srv.Texture2D.MipLevels = 1;
	// コピー先をt0・t1として読めるようにする。深度はR32として読む形にしておく。
	m_device->CreateShaderResourceView(m_opaqueColor.Get(), &srv, Srv(0));
	srv.Format = DXGI_FORMAT_R32_FLOAT;
	m_device->CreateShaderResourceView(m_opaqueDepth.Get(), &srv, Srv(1));
}


// 借り物の差し替え。nullptrでも枠は埋めておき、有効かどうかはフラグでシェーダへ伝える。
// 反射が無ければ環境光だけ、という落としどころをシェーダ側に持たせるため。
// 借り物の差し替え。SRVは資源を所有しないので、指す先が生きている間だけ有効。
// GPUが古い資源を読んでいる最中に張り替えない前提（差し替え側で待つ）。
void WaterRenderer::RebindResources(ID3D12Resource* reflection, ID3D12Resource* environment,
	ID3D12Resource* directionalShadow, ID3D12Resource* normalTexture)
{

	m_hasReflection = reflection != nullptr;
	m_hasEnvironment = environment != nullptr;
	m_hasDirectionalShadow = directionalShadow != nullptr;
	m_hasNormalTexture = normalTexture != nullptr;
	m_reflectionWidth = reflection ? static_cast<UINT>(reflection->GetDesc().Width) : 1;
	m_reflectionHeight = reflection ? reflection->GetDesc().Height : 1;
	m_environmentMaxMip = environment ? static_cast<float>(std::max<UINT>(1, environment->GetDesc().MipLevels) - 1) : 0;
	D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
	srv.Format = ColorFormat;
	srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srv.Texture2D.MipLevels = 1;
	m_device->CreateShaderResourceView(reflection, &srv, Srv(2));
	srv.Texture2D.MipLevels = environment ? environment->GetDesc().MipLevels : 1;
	m_device->CreateShaderResourceView(environment, &srv, Srv(3));
	srv = {};
	srv.Format = DXGI_FORMAT_R32_FLOAT;
	srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
	srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srv.Texture2DArray.MipLevels = 1;
	srv.Texture2DArray.ArraySize = 3;
	m_device->CreateShaderResourceView(directionalShadow, &srv, Srv(4));
	srv = {};
	srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srv.Texture2D.MipLevels = 1;
	// 法線テクスチャは形式を先に弾く。違う形式を黙って読むと、波の向きが静かに狂う。
	if (normalTexture)
	{
		const auto description = normalTexture->GetDesc();
		if (description.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || description.DepthOrArraySize != 1 ||
			description.Format != DXGI_FORMAT_R8G8B8A8_UNORM || !description.MipLevels)
			throw std::runtime_error("Water normal texture must be a linear RGBA8 2D texture with mip levels.");
		srv.Texture2D.MipLevels = description.MipLevels;
	}
	m_device->CreateShaderResourceView(normalTexture, &srv, Srv(5));
}


// サイズが変わったらコピー先だけ作り直し、借り物は登録し直す。パイプラインは使い回す。
// サイズ変更の入口。コピー先を作り直して借り物を張り直す。
// 呼ぶ前にGPUの完了を待つ前提。パイプラインと定数は使い回す。
void WaterRenderer::Resize(UINT width, UINT height, ID3D12Resource* reflection,
	ID3D12Resource* environment, ID3D12Resource* directionalShadow, ID3D12Resource* normalTexture)
{
	m_width = std::max(1u, width);
	m_height = std::max(1u, height);
	m_opaqueColor.Reset();
	m_opaqueDepth.Reset();
	CreateCopyTargets();
	RebindResources(reflection, environment, directionalShadow, normalTexture);
}


// 本番の描画。まず前提を確かめ、定数を詰め、不透明シーンを写してから水面を描く。
// 前提が崩れたまま描くと絵の壊れ方から原因が読めないので、ここで止める。
// ---- 水面の描画 ----
// commandsと各描画先は借り物。前提の形が合わなければ例外で止める。
// 定数はframeIndexの枠へ書くので、その枠をGPUが読み終わってから呼ぶ前提。
// 不透明シーンをコピーしてから水面を描き、状態は次のパスが使える形へ戻す。
void WaterRenderer::Render(ID3D12GraphicsCommandList* commands, ID3D12Resource* sceneColor,
	D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv, ID3D12Resource* depth, D3D12_CPU_DESCRIPTOR_HANDLE dsv,
	ID3D12Resource* velocity, D3D12_CPU_DESCRIPTOR_HANDLE velocityRtv,
	const D3D12_VERTEX_BUFFER_VIEW& vertices, const D3D12_INDEX_BUFFER_VIEW& indices,
	MeshRange mesh, const WaterFrame& frame)
{
	if (mesh.indexCount == 0) return;
	if (!commands || !CopyCompatible(sceneColor, m_width, m_height, ColorFormat) ||
		!CopyCompatible(depth, m_width, m_height, DepthFormat) ||
		!CopyCompatible(velocity, m_width, m_height, VelocityFormat))
		throw std::runtime_error("WaterRenderer needs matching single-sample HDR, depth and velocity targets after Resize.");
	if (frame.frameIndex >= FrameCount) throw std::runtime_error("Water frame index is outside its constant buffers.");
	if (vertices.StrideInBytes != sizeof(SceneVertex)) throw std::runtime_error("Water needs the SceneVertex buffer layout.");
	// GPUキャプチャで水の区間を見分けるため。重いと言われたときに真っ先に切り分ける場所。
	GpuEventScope waterEvent(commands, "Creek water: reflection and refraction");

	// 行列はHLSLの並びに合わせて転置して渡す。ここを間違えると反射も屈折も全部ずれる。
	Constants constants{};
	const auto transpose = [](XMFLOAT4X4& destination, const XMFLOAT4X4& source)
	{
		XMStoreFloat4x4(&destination, XMMatrixTranspose(XMLoadFloat4x4(&source)));
	};
	transpose(constants.viewProjection, frame.viewProjection);
	transpose(constants.previousViewProjection, frame.previousViewProjection);
	transpose(constants.inverseViewProjection, frame.inverseViewProjection);
	transpose(constants.reflectionViewProjection, frame.reflectionViewProjection);
	for (UINT cascade = 0; cascade < 3; ++cascade)
		transpose(constants.directionalViewProjection[cascade], frame.directionalViewProjection[cascade]);
	constants.cameraPositionTime = {frame.cameraPosition.x, frame.cameraPosition.y, frame.cameraPosition.z, frame.elapsed};
	constants.cameraRight = {frame.cameraRight.x, frame.cameraRight.y, frame.cameraRight.z, 0};
	constants.cameraUp = {frame.cameraUp.x, frame.cameraUp.y, frame.cameraUp.z, 0};
	// 光の向きが潰れていたら真下に落とす。NaNを流すと画面全体が壊れるので先に守る。
	XMVECTOR direction = XMLoadFloat3(&frame.lightDirection);
	if (XMVectorGetX(XMVector3LengthSq(direction)) < 0.000001f) direction = XMVectorSet(0, -1, 0, 0);
	XMFLOAT3 normalized{};
	XMStoreFloat3(&normalized, XMVector3Normalize(direction));
	constants.lightDirectionIntensity = {normalized.x, normalized.y, normalized.z, std::max(0.0f, frame.lightIntensity)};
	constants.lightColorEnvironmentIntensity = {frame.lightColor.x, frame.lightColor.y, frame.lightColor.z,
		std::max(0.0f, frame.environmentIntensity)};
	constants.cascadeFar = {frame.cascadeFar[0], frame.cascadeFar[1], frame.cascadeFar[2], 0};
	constants.viewport = {static_cast<float>(m_width), static_cast<float>(m_height), 1.0f / m_width, 1.0f / m_height};
	// 反射・屈折・影の有効フラグは、設定と実物の有無の両方が揃ったときだけ立てる。
	constants.surfaceSettings = {frame.surfaceHeight, std::clamp(frame.environmentMaxMip, 0.0f, m_environmentMaxMip),
		frame.reflectionEnabled && m_hasReflection ? 1.0f : 0.0f, frame.refractionEnabled ? 1.0f : 0.0f};
	constants.shadowSettings = {1.0f / std::max(1u, frame.shadowResolution),
		frame.shadowsEnabled && m_hasDirectionalShadow ? 1.0f : 0.0f, 0.0004f, static_cast<float>(frame.debugView)};

	// 流速は異常値を弾いてから使う。タイトルでは見せ方に合わせて別の速さへ切り替える。
	// 波が流れに沿って進む速さが狂うと、川というより水面全体が滑って見える。
	const float sceneFlowSpeed = std::isfinite(frame.flowSpeed)
		? std::clamp(frame.flowSpeed, 0.0f, 2.0f)
		: WaterMaterial::FlowSpeed;
	const float flowSpeed = frame.titlePresentation ? WaterMaterial::Title::FlowSpeed : sceneFlowSpeed;
	const float reflectionTexelWidth = 1.0f / std::max(1u, m_reflectionWidth);
	const float reflectionTexelHeight = 1.0f / std::max(1u, m_reflectionHeight);
	constants.resourceSettings = {m_hasEnvironment ? 1.0f : 0.0f,
		reflectionTexelWidth, reflectionTexelHeight, flowSpeed};
	// 水の光学まわりは材質データからそのまま渡す。調整場所を1か所に寄せるため。
	// 吸収と散乱の釣り合いで、石が見える透明感と水らしい色のどちらに寄るかが決まる。
	constants.opticalSettings = {WaterMaterial::Ior, WaterMaterial::F0,
		WaterMaterial::Roughness, WaterMaterial::ReflectionDistortionMetres};
	constants.absorptionNormal = {WaterMaterial::Absorption[0], WaterMaterial::Absorption[1], WaterMaterial::Absorption[2],
		m_hasNormalTexture ? 1.f : 0.f};
	constants.scatteringFoam = {WaterMaterial::Scattering[0], WaterMaterial::Scattering[1], WaterMaterial::Scattering[2],
		frame.titlePresentation ? WaterMaterial::Title::FoamStrength : WaterMaterial::FoamStrength};
	// 法線の強さと泡はタイトル用に差し替える。本編とタイトルで欲しい水の表情が違うため。
	constants.normalSettings = {1.f / WaterMaterial::NormalTileMetres,
		frame.titlePresentation ? WaterMaterial::Title::NormalStrength : WaterMaterial::NormalStrength,
		WaterMaterial::SecondaryScale, WaterMaterial::SecondaryStrength};
	constants.secondarySettings = {WaterMaterial::SecondaryOffset[0], WaterMaterial::SecondaryOffset[1],
		frame.titlePresentation ? WaterMaterial::Title::SecondaryFlowRatio : WaterMaterial::SecondaryFlowRatio,
		static_cast<float>(frame.obstacleMask & 0xFu)};
	// 岩の位置を渡す。流れが岩を避け、後ろに尾を引くことで、川の流れが目で追えるようになる。
	for (UINT index = 0; index < RiverFlow::MaxObstacles; ++index)
	{
		const auto& obstacle = RiverFlow::Obstacles[index];
		constants.flowObstacles[index] = {obstacle[0], obstacle[1], obstacle[2], obstacle[3]};
	}
	constants.flowSettings = {RiverFlow::Strength, RiverFlow::CutoffInnerSquared,
		RiverFlow::CutoffOuterSquared, static_cast<float>(RiverFlow::ObstacleCount)};
	constants.wakeSettings = {RiverFlow::WakeSlopeBoost, RiverFlow::WakeFoamStrength,
		RiverFlow::WakeLengthRadii, RiverFlow::WakeWidthGrowth};
	// 反射の見える範囲の補正とタイトル判定。反射が画面端で切れて見えるのを避ける材料。
	constants.reflectionViewportScale={frame.reflectionViewportScale.x,frame.reflectionViewportScale.y,
		frame.titlePresentation ? 1.0f : 0.0f,0};
	std::memcpy(m_mapped[frame.frameIndex], &constants, sizeof(constants));


	// ここが要。描き終わった不透明シーンをコピーして、屈折で読める材料にする。
	// 写し終わったら元のRTへ戻し、その上に水面を上書きする。
	const D3D12_RESOURCE_BARRIER beforeCopy[]{
		WaterTransition(sceneColor, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE),
		WaterTransition(m_opaqueColor.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
		WaterTransition(depth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE),
		WaterTransition(m_opaqueDepth.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST)};
	commands->ResourceBarrier(4, beforeCopy);
	commands->CopyResource(m_opaqueColor.Get(), sceneColor);
	commands->CopyResource(m_opaqueDepth.Get(), depth);

	// コピー先は読む側へ、描画先は書く側へ戻す。状態の辻褄が合わないと描画自体が通らない。
	const D3D12_RESOURCE_BARRIER beforeDraw[]{
		WaterTransition(sceneColor, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
		WaterTransition(m_opaqueColor.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
		WaterTransition(depth, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE),
		WaterTransition(m_opaqueDepth.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
		WaterTransition(velocity, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET)};
	commands->ResourceBarrier(5, beforeDraw);
	// HDRと速度の2枚へ同時に書く。水面の動きも後段のブラーに乗せるため。
	commands->SetGraphicsRootSignature(m_rootSignature.Get());
	ID3D12DescriptorHeap* heaps[]{m_srvHeap.Get()};
	commands->SetDescriptorHeaps(1, heaps);
	commands->SetGraphicsRootConstantBufferView(0, m_constants[frame.frameIndex]->GetGPUVirtualAddress());
	commands->SetGraphicsRootDescriptorTable(1, m_srvHeap->GetGPUDescriptorHandleForHeapStart());
	commands->SetPipelineState(m_pipeline.Get());
	const D3D12_CPU_DESCRIPTOR_HANDLE targets[]{hdrRtv, velocityRtv};
	commands->OMSetRenderTargets(2, targets, FALSE, &dsv);
	const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(m_width), static_cast<float>(m_height), 0, 1};
	const D3D12_RECT scissor{0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height)};
	commands->RSSetViewports(1, &viewport);
	commands->RSSetScissorRects(1, &scissor);
	commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	commands->IASetVertexBuffers(0, 1, &vertices);
	commands->IASetIndexBuffer(&indices);
	// 水面メッシュを1回だけ描く。反射と屈折の合成はピクセルシェーダの中で終わらせる。
	commands->DrawIndexedInstanced(mesh.indexCount, 1, mesh.firstIndex, 0, 0);

	const D3D12_RESOURCE_BARRIER afterDraw[]{
		WaterTransition(depth, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
		WaterTransition(velocity, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)};
	commands->ResourceBarrier(2, afterDraw);
}

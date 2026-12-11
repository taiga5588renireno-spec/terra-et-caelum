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


WaterRenderer::WaterRenderer(ID3D12Device* device, UINT width, UINT height,
	ID3D12Resource* reflection, ID3D12Resource* environment, ID3D12Resource* directionalShadow, ID3D12Resource* normalTexture)
	: m_device(device), m_width(std::max(1u, width)), m_height(std::max(1u, height))
{
	if (!device) throw std::runtime_error("WaterRenderer needs a D3D12 device.");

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

WaterRenderer::~WaterRenderer()
{

	for (UINT frame = 0; frame < FrameCount; ++frame)
		if (m_constants[frame] && m_mapped[frame]) m_constants[frame]->Unmap(0, nullptr);
}


D3D12_CPU_DESCRIPTOR_HANDLE WaterRenderer::Srv(UINT index) const
{
	auto handle = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<SIZE_T>(index) * m_srvStride;
	return handle;
}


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
	m_device->CreateShaderResourceView(m_opaqueColor.Get(), &srv, Srv(0));
	srv.Format = DXGI_FORMAT_R32_FLOAT;
	m_device->CreateShaderResourceView(m_opaqueDepth.Get(), &srv, Srv(1));
}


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
	GpuEventScope waterEvent(commands, "Creek water: reflection and refraction");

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
	XMVECTOR direction = XMLoadFloat3(&frame.lightDirection);
	if (XMVectorGetX(XMVector3LengthSq(direction)) < 0.000001f) direction = XMVectorSet(0, -1, 0, 0);
	XMFLOAT3 normalized{};
	XMStoreFloat3(&normalized, XMVector3Normalize(direction));
	constants.lightDirectionIntensity = {normalized.x, normalized.y, normalized.z, std::max(0.0f, frame.lightIntensity)};
	constants.lightColorEnvironmentIntensity = {frame.lightColor.x, frame.lightColor.y, frame.lightColor.z,
		std::max(0.0f, frame.environmentIntensity)};
	constants.cascadeFar = {frame.cascadeFar[0], frame.cascadeFar[1], frame.cascadeFar[2], 0};
	constants.viewport = {static_cast<float>(m_width), static_cast<float>(m_height), 1.0f / m_width, 1.0f / m_height};
	constants.surfaceSettings = {frame.surfaceHeight, std::clamp(frame.environmentMaxMip, 0.0f, m_environmentMaxMip),
		frame.reflectionEnabled && m_hasReflection ? 1.0f : 0.0f, frame.refractionEnabled ? 1.0f : 0.0f};
	constants.shadowSettings = {1.0f / std::max(1u, frame.shadowResolution),
		frame.shadowsEnabled && m_hasDirectionalShadow ? 1.0f : 0.0f, 0.0004f, static_cast<float>(frame.debugView)};

	const float sceneFlowSpeed = std::isfinite(frame.flowSpeed)
		? std::clamp(frame.flowSpeed, 0.0f, 2.0f)
		: WaterMaterial::FlowSpeed;
	const float flowSpeed = frame.titlePresentation ? WaterMaterial::Title::FlowSpeed : sceneFlowSpeed;
	const float reflectionTexelWidth = 1.0f / std::max(1u, m_reflectionWidth);
	const float reflectionTexelHeight = 1.0f / std::max(1u, m_reflectionHeight);
	constants.resourceSettings = {m_hasEnvironment ? 1.0f : 0.0f,
		reflectionTexelWidth, reflectionTexelHeight, flowSpeed};
	constants.opticalSettings = {WaterMaterial::Ior, WaterMaterial::F0,
		WaterMaterial::Roughness, WaterMaterial::ReflectionDistortionMetres};
	constants.absorptionNormal = {WaterMaterial::Absorption[0], WaterMaterial::Absorption[1], WaterMaterial::Absorption[2],
		m_hasNormalTexture ? 1.f : 0.f};
	constants.scatteringFoam = {WaterMaterial::Scattering[0], WaterMaterial::Scattering[1], WaterMaterial::Scattering[2],
		frame.titlePresentation ? WaterMaterial::Title::FoamStrength : WaterMaterial::FoamStrength};
	constants.normalSettings = {1.f / WaterMaterial::NormalTileMetres,
		frame.titlePresentation ? WaterMaterial::Title::NormalStrength : WaterMaterial::NormalStrength,
		WaterMaterial::SecondaryScale, WaterMaterial::SecondaryStrength};
	constants.secondarySettings = {WaterMaterial::SecondaryOffset[0], WaterMaterial::SecondaryOffset[1],
		frame.titlePresentation ? WaterMaterial::Title::SecondaryFlowRatio : WaterMaterial::SecondaryFlowRatio,
		static_cast<float>(frame.obstacleMask & 0xFu)};
	for (UINT index = 0; index < RiverFlow::MaxObstacles; ++index)
	{
		const auto& obstacle = RiverFlow::Obstacles[index];
		constants.flowObstacles[index] = {obstacle[0], obstacle[1], obstacle[2], obstacle[3]};
	}
	constants.flowSettings = {RiverFlow::Strength, RiverFlow::CutoffInnerSquared,
		RiverFlow::CutoffOuterSquared, static_cast<float>(RiverFlow::ObstacleCount)};
	constants.wakeSettings = {RiverFlow::WakeSlopeBoost, RiverFlow::WakeFoamStrength,
		RiverFlow::WakeLengthRadii, RiverFlow::WakeWidthGrowth};
	constants.reflectionViewportScale={frame.reflectionViewportScale.x,frame.reflectionViewportScale.y,
		frame.titlePresentation ? 1.0f : 0.0f,0};
	std::memcpy(m_mapped[frame.frameIndex], &constants, sizeof(constants));


	const D3D12_RESOURCE_BARRIER beforeCopy[]{
		WaterTransition(sceneColor, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE),
		WaterTransition(m_opaqueColor.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST),
		WaterTransition(depth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE),
		WaterTransition(m_opaqueDepth.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST)};
	commands->ResourceBarrier(4, beforeCopy);
	commands->CopyResource(m_opaqueColor.Get(), sceneColor);
	commands->CopyResource(m_opaqueDepth.Get(), depth);

	const D3D12_RESOURCE_BARRIER beforeDraw[]{
		WaterTransition(sceneColor, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET),
		WaterTransition(m_opaqueColor.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
		WaterTransition(depth, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE),
		WaterTransition(m_opaqueDepth.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
		WaterTransition(velocity, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET)};
	commands->ResourceBarrier(5, beforeDraw);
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
	commands->DrawIndexedInstanced(mesh.indexCount, 1, mesh.firstIndex, 0, 0);

	const D3D12_RESOURCE_BARRIER afterDraw[]{
		WaterTransition(depth, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
		WaterTransition(velocity, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)};
	commands->ResourceBarrier(2, afterDraw);
}

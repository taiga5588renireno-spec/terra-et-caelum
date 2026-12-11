#include "../h/PlaybackShader.h"
#include "PostProcess.h"

#include <Windows.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <stdexcept>
#include <string>

using Microsoft::WRL::ComPtr;

namespace
{
	void CheckPost(HRESULT result, const char* operation)
	{
		if (FAILED(result)) throw std::runtime_error(std::string(operation) + " failed.");
	}

	std::wstring PostShaderPath()
	{
		wchar_t path[MAX_PATH]{};
		const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
		if (length == 0 || length >= MAX_PATH) throw std::runtime_error("Could not locate PostProcess.hlsl.");
		const std::wstring executable(path, length);
		return executable.substr(0, executable.find_last_of(L"\\/") + 1) + L"PostProcess.hlsl";
	}

	D3D12_RESOURCE_BARRIER PostTransition(ID3D12Resource* resource, D3D12_RESOURCE_STATES from,
		D3D12_RESOURCE_STATES to)
	{
		D3D12_RESOURCE_BARRIER barrier{};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
		return barrier;
	}
}


PostProcess::PostProcess(ID3D12Device* device, UINT width, UINT height,
	ID3D12Resource* depth, ID3D12Resource* velocity, ID3D12Resource* overlayAtlas)
	: m_device(device), m_overlayAtlas(overlayAtlas), m_width(width), m_height(height)
{
	CreatePipeline();
	CreateTargets(depth, velocity);
}


D3D12_CPU_DESCRIPTOR_HANDLE PostProcess::Rtv(UINT index) const
{
	auto handle = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<SIZE_T>(index) * m_rtvStride;
	return handle;
}


D3D12_GPU_DESCRIPTOR_HANDLE PostProcess::Table(UINT index) const
{
	auto handle = m_srvHeap->GetGPUDescriptorHandleForHeapStart();
	handle.ptr += static_cast<UINT64>(index) * DescriptorsPerTable * m_srvStride;
	return handle;
}


D3D12_CPU_DESCRIPTOR_HANDLE PostProcess::SceneColorRtv() const { return Rtv(0); }


void PostProcess::CreatePipeline()
{
	D3D12_ROOT_PARAMETER parameters[2]{};
	parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
	parameters[0].Constants = {0, 0, ConstantCount};
	parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	D3D12_DESCRIPTOR_RANGE range{};
	range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	range.NumDescriptors = DescriptorsPerTable;
	range.OffsetInDescriptorsFromTableStart = 0;
	parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[1].DescriptorTable = {1, &range};
	parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	D3D12_STATIC_SAMPLER_DESC sampler{};
	sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
	sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	sampler.MaxLOD = D3D12_FLOAT32_MAX;
	sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
	D3D12_ROOT_SIGNATURE_DESC signature{};
	signature.NumParameters = 2;
	signature.pParameters = parameters;
	signature.NumStaticSamplers = 1;
	signature.pStaticSamplers = &sampler;
	ComPtr<ID3DBlob> serialized, errors;
	CheckPost(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors), "Serialize post root signature");
	CheckPost(m_device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
		IID_PPV_ARGS(&m_rootSignature)), "Create post root signature");
	const auto shaderPath = PostShaderPath();
	ComPtr<ID3DBlob> vertex, pixel;
	const auto compile = [&](const char* entry, const char* profile, ComPtr<ID3DBlob>& blob)
	{
		const HRESULT result = LoadPlaybackShader(shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
			entry, profile, D3DCOMPILE_ENABLE_STRICTNESS, 0, &blob, &errors);
		if (FAILED(result)) throw std::runtime_error(errors ? static_cast<const char*>(errors->GetBufferPointer()) : entry);
	};
	compile("VSFullScreen", "vs_5_0", vertex);
	constexpr std::array<const char*, 7> entries{"MotionPS", "DofPS", "ExtractPS", "DownsamplePS", "BlurPS", "UpsamplePS", "CompositePS"};
	for (UINT index = 0; index < entries.size(); ++index)
	{
		compile(entries[index], "ps_5_0", pixel);
		D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
		pipeline.pRootSignature = m_rootSignature.Get();
		pipeline.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
		pipeline.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
		auto& blend = pipeline.BlendState.RenderTarget[0];
		blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
		blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
		blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
		blend.LogicOp = D3D12_LOGIC_OP_NOOP;
		blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
		pipeline.SampleMask = UINT_MAX;
		pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
		pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
		pipeline.RasterizerState.DepthClipEnable = TRUE;
		pipeline.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
		pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		pipeline.NumRenderTargets = 1;
		pipeline.RTVFormats[0] = index == static_cast<UINT>(Shader::Composite)
			? DXGI_FORMAT_R8G8B8A8_UNORM : ColorFormat;
		pipeline.SampleDesc.Count = 1;
		CheckPost(m_device->CreateGraphicsPipelineState(&pipeline, IID_PPV_ARGS(&m_pipelines[index])), "Create post pipeline");
	}
}


void PostProcess::CreateTargets(ID3D12Resource* depth, ID3D12Resource* velocity)
{
	D3D12_DESCRIPTOR_HEAP_DESC heap{};
	heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
	heap.NumDescriptors = TargetCount;
	CheckPost(m_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&m_rtvHeap)), "Create post RTV heap");
	heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	heap.NumDescriptors = TableCount * DescriptorsPerTable;
	heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
	CheckPost(m_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&m_srvHeap)), "Create post SRV heap");
	m_rtvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
	m_srvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
	D3D12_HEAP_PROPERTIES properties{};
	properties.Type = D3D12_HEAP_TYPE_DEFAULT;
	properties.CreationNodeMask = properties.VisibleNodeMask = 1;
	for (UINT index = 0; index < TargetCount; ++index)
	{

		const bool fullResolution = index < 3;
		const UINT divisor = fullResolution ? 1u : 1u << ((index - 3) / 2 + 1);
		D3D12_RESOURCE_DESC desc{};
		desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
		desc.Width = std::max(1u, m_width / divisor);
		desc.Height = std::max(1u, m_height / divisor);
		desc.DepthOrArraySize = 1;
		desc.MipLevels = 1;
		desc.Format = ColorFormat;
		desc.SampleDesc.Count = 1;
		desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
		D3D12_CLEAR_VALUE clear{};
		clear.Format = ColorFormat;
		CheckPost(m_device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &desc,
			D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear, IID_PPV_ARGS(&m_targets[index])), "Create post target");
		m_device->CreateRenderTargetView(m_targets[index].Get(), nullptr, Rtv(index));
	}

	constexpr std::array<std::array<UINT, 2>, TableCount> sources{{
		{{0,0}},  
		{{1,1}},  
		{{1,1}},  
		{{3,3}}, {{4,4}},  
		{{3,3}}, {{5,5}}, {{6,6}},  
		{{5,5}}, {{7,7}}, {{8,8}},  
		{{7,7}}, {{9,9}}, {{10,10}},  
		{{9,7}}, {{8,5}}, {{6,3}},  
		{{1,4}},  
		{{0,0}},  
		{{1,0}},  
		{{2,2}}   
	}};
	for (UINT table = 0; table < TableCount; ++table)
	{
		ID3D12Resource* resources[DescriptorsPerTable]{m_targets[sources[table][0]].Get(),
			m_targets[sources[table][1]].Get(), depth, velocity, m_overlayAtlas.Get()};
		for (UINT input = 0; input < DescriptorsPerTable; ++input)
		{
			D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
			srv.Format = input == 2 ? DXGI_FORMAT_R32_FLOAT :
				input >= 4 ? DXGI_FORMAT_R8G8B8A8_UNORM : resources[input]->GetDesc().Format;
			srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
			srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
			srv.Texture2D.MipLevels = 1;
			auto handle = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
			handle.ptr += (static_cast<SIZE_T>(table) * DescriptorsPerTable + input) * m_srvStride;
			m_device->CreateShaderResourceView(resources[input], &srv, handle);
		}
	}
}


void PostProcess::Resize(UINT width, UINT height, ID3D12Resource* depth, ID3D12Resource* velocity)
{

	m_width = width;
	m_height = height;
	for (auto& target : m_targets) target.Reset();
	CreateTargets(depth, velocity);
}


void PostProcess::Draw(ID3D12GraphicsCommandList* commands, Shader shader, UINT table,
	UINT source, UINT destination, Constants constants)
{

	const auto sourceDesc = m_targets[source]->GetDesc();
	constants.sampling[0] = 1.0f / static_cast<float>(sourceDesc.Width);
	constants.sampling[1] = 1.0f / static_cast<float>(sourceDesc.Height);
	const auto outputDesc = m_targets[destination]->GetDesc();

	const auto begin = PostTransition(m_targets[destination].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
	commands->ResourceBarrier(1, &begin);
	const auto output = Rtv(destination);
	commands->OMSetRenderTargets(1, &output, FALSE, nullptr);
	const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(outputDesc.Width), static_cast<float>(outputDesc.Height), 0, 1};
	const D3D12_RECT scissor{0, 0, static_cast<LONG>(outputDesc.Width), static_cast<LONG>(outputDesc.Height)};
	commands->RSSetViewports(1, &viewport);
	commands->RSSetScissorRects(1, &scissor);
	commands->SetPipelineState(m_pipelines[static_cast<UINT>(shader)].Get());
	commands->SetGraphicsRoot32BitConstants(0, ConstantCount, &constants, 0);
	commands->SetGraphicsRootDescriptorTable(1, Table(table));
	commands->DrawInstanced(3, 1, 0, 0);
	const auto end = PostTransition(m_targets[destination].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
	commands->ResourceBarrier(1, &end);
}


void PostProcess::Composite(ID3D12GraphicsCommandList* commands, UINT table,
	D3D12_CPU_DESCRIPTOR_HANDLE output, Constants constants)
{

	constants.sampling[0] = 1.0f / static_cast<float>(m_width);
	constants.sampling[1] = 1.0f / static_cast<float>(m_height);
	const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(m_width), static_cast<float>(m_height), 0, 1};
	const D3D12_RECT scissor{0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height)};
	commands->RSSetViewports(1, &viewport);
	commands->RSSetScissorRects(1, &scissor);
	commands->OMSetRenderTargets(1, &output, FALSE, nullptr);
	commands->SetPipelineState(m_pipelines[static_cast<UINT>(Shader::Composite)].Get());
	commands->SetGraphicsRoot32BitConstants(0, ConstantCount, &constants, 0);
	commands->SetGraphicsRootDescriptorTable(1, Table(table));
	commands->DrawInstanced(3, 1, 0, 0);
}


void PostProcess::Render(ID3D12GraphicsCommandList* commands, D3D12_CPU_DESCRIPTOR_HANDLE output,
	const PostProcessSettings& settings)
{

	Constants constants;
	constants.grading = {settings.exposureEv, settings.bloomEnabled ? settings.bloomStrength : 0.0f, settings.saturation, settings.vignette};
	constants.lens = {settings.focusDistance, settings.aperture, settings.nearClip, settings.farClip};
	constants.options = {settings.bloomThreshold, settings.motionEnabled ? settings.motionScale : 0.0f,
		settings.dofEnabled ? settings.maxDofRadiusPixels : 0.0f, settings.debugGBuffer ? 1.0f : 0.0f};
	constants.colorTint = {settings.colorTint[0], settings.colorTint[1], settings.colorTint[2], std::clamp(settings.whiteBlend,0.0f,1.0f)};
	commands->SetGraphicsRootSignature(m_rootSignature.Get());
	ID3D12DescriptorHeap* heaps[]{m_srvHeap.Get()};
	commands->SetDescriptorHeaps(1, heaps);
	commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	if (settings.debugGBuffer)
	{
		Composite(commands, 18, output, constants);
		return;
	}


	Draw(commands, Shader::Motion, 0, 0, 1, constants);
	if (settings.dofEnabled && settings.maxDofRadiusPixels > 0.0f)
	{
		constants.sampling[2] = 1; constants.sampling[3] = 0;
		Draw(commands, Shader::Dof, 1, 1, 2, constants);
		constants.sampling[2] = 0; constants.sampling[3] = 1;
		Draw(commands, Shader::Dof, 20, 2, 1, constants);
	}
	if (settings.bloomEnabled)
	{

		Draw(commands, Shader::Extract, 2, 1, 3, constants);
		for (UINT level = 0; level < BloomLevels; ++level)
		{
			const UINT bloomTarget = 3 + level * 2;
			const UINT horizontalBlurTarget = bloomTarget + 1;
			const UINT downsampleTable = 2 + level * 3;
			if (level > 0)
				Draw(commands, Shader::Downsample, downsampleTable, bloomTarget - 2, bloomTarget, constants);
			constants.sampling[2] = 1;
			constants.sampling[3] = 0;
			Draw(commands, Shader::Blur, downsampleTable + 1, bloomTarget, horizontalBlurTarget, constants);
			constants.sampling[2] = 0;
			constants.sampling[3] = 1;
			Draw(commands, Shader::Blur, downsampleTable + 2, horizontalBlurTarget, bloomTarget, constants);
		}
		for (UINT step = 0; step < BloomLevels - 1; ++step)
		{
			const UINT level = BloomLevels - 2 - step;
			const UINT source = step == 0 ? 9 : 8 - (step - 1) * 2;
			const UINT combinedBloomTarget = 4 + level * 2;
			Draw(commands, Shader::Upsample, 14 + step, source, combinedBloomTarget, constants);
		}
	}
	constants.sampling[2] = std::clamp(settings.blackBlend, 0.0f, 1.0f);
	constants.sampling[3] = m_overlayAtlas ? std::clamp(settings.overlayOpacity, 0.0f, 1.0f) : 0.0f;
	Composite(commands, settings.bloomEnabled ? 17 : 19, output, constants);
}

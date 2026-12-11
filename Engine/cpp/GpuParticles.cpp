// ============================================================
// ファイル: GpuParticles.cpp
// 氷の粉と破片、森の塵と葉、雨をGPUで動かして描く。CPUは定数を詰めるだけ。
// 計算で粒子バッファを書き、描画で読む。深度は外のものを借りて当たりを見る。
// ============================================================
#include "../h/PlaybackShader.h"
#include "GpuParticles.h"
#include "CinematicScene.h"

#include <Windows.h>
#include <d3dcompiler.h>
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>

using namespace DirectX;
using Microsoft::WRL::ComPtr;

namespace
{
	// 失敗したら操作名付きで例外。どの生成で落ちたか分かる形にする。
	void CheckParticle(HRESULT result, const char* operation)
	{
		if (FAILED(result)) throw std::runtime_error(std::string(operation) + " failed.");
	}
	// シェーダは実行ファイルの隣から読む。起動場所に依存させない。取れなければ例外。
	std::wstring ParticleShaderPath()
	{
		wchar_t path[MAX_PATH]{};
		const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
		if (length == 0 || length >= MAX_PATH) throw std::runtime_error("Could not locate Particle.hlsl.");
		const std::wstring executable(path, length);
		return executable.substr(0, executable.find_last_of(L"\\/") + 1) + L"Particle.hlsl";
	}
	// 状態遷移の記述を作るだけ。resourceは借り物で、実際に積むのは呼び出し側。
	D3D12_RESOURCE_BARRIER ParticleTransition(ID3D12Resource* resource,
		D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
	{
		D3D12_RESOURCE_BARRIER barrier{};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
		return barrier;
	}
	D3D12_RESOURCE_DESC Buffer(UINT64 bytes, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
	{
		D3D12_RESOURCE_DESC description{};
		description.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		description.Width = bytes;
		description.Height = description.DepthOrArraySize = description.MipLevels = 1;
		description.SampleDesc.Count = 1;
		description.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		description.Flags = flags;
		return description;
	}
}


// deviceはComPtrで保持する。depthはSRVへ焼く借り物なので、差し替えたらRebindSceneDepthを呼ぶ。
// 生成順はパイプライン→資源。失敗は例外で、途中まで作ったものはComPtrが片付ける。
// 定数バッファはMapしっぱなしでm_mappedが指す。破棄の前にGPUが読み終わっている前提
// （Renderer側で待つ）で、m_constantsを先にResetしない。
GpuParticles::GpuParticles(ID3D12Device* device, ID3D12Resource* depth) : m_device(device)
{

	static_assert(sizeof(Constants) == 384);
	static_assert(sizeof(Constants) <= ConstantBufferBytes && ConstantBufferBytes%256 == 0);
	CreatePipeline();
	CreateResources(depth);
}


// ---- パイプライン生成 ----
// 計算3種（氷・森・雨）と描画4種を作る。ルートシグネチャは共通。
// シェーダのblobは生成時だけ持ち、PSOを作ったら解放してよい。
void GpuParticles::CreatePipeline()
{
	D3D12_DESCRIPTOR_RANGE ranges[2]{};
	ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
	ranges[0].NumDescriptors = 1;
	ranges[0].OffsetInDescriptorsFromTableStart = 0;
	ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
	ranges[1].NumDescriptors = 2;
	ranges[1].OffsetInDescriptorsFromTableStart = 0;
	D3D12_ROOT_PARAMETER parameters[3]{};
	parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
	parameters[0].Descriptor.ShaderRegister = 0;
	parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[1].DescriptorTable = {1, &ranges[0]};
	parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
	parameters[2].DescriptorTable = {1, &ranges[1]};
	D3D12_ROOT_SIGNATURE_DESC signature{};
	signature.NumParameters = 3;
	signature.pParameters = parameters;
	ComPtr<ID3DBlob> serialized, errors;
	CheckParticle(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1,
		&serialized, &errors), "Serialize particle root signature");
	CheckParticle(m_device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
		IID_PPV_ARGS(&m_signature)), "Create particle root signature");

	const auto path = ParticleShaderPath();
	const auto compile = [&](const char* entry, const char* profile, ComPtr<ID3DBlob>& shader)
	{
		const HRESULT result = LoadPlaybackShader(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
			entry, profile, D3DCOMPILE_ENABLE_STRICTNESS, 0, &shader, &errors);
		if (FAILED(result)) throw std::runtime_error(errors ? static_cast<const char*>(errors->GetBufferPointer()) : entry);
	};
	ComPtr<ID3DBlob> compute, vertex, pixel;
	compile("ComputeIce", "cs_5_0", compute);
	D3D12_COMPUTE_PIPELINE_STATE_DESC computePipeline{};
	computePipeline.pRootSignature = m_signature.Get();
	computePipeline.CS = {compute->GetBufferPointer(), compute->GetBufferSize()};
	CheckParticle(m_device->CreateComputePipelineState(&computePipeline, IID_PPV_ARGS(&m_compute)), "Create particle compute pipeline");
	compile("ComputeForest", "cs_5_0", compute);
	computePipeline.CS = {compute->GetBufferPointer(), compute->GetBufferSize()};
	CheckParticle(m_device->CreateComputePipelineState(&computePipeline, IID_PPV_ARGS(&m_forestCompute)), "Create forest particle compute pipeline");
	compile("ComputeRain", "cs_5_0", compute);
	computePipeline.CS = {compute->GetBufferPointer(), compute->GetBufferSize()};
	CheckParticle(m_device->CreateComputePipelineState(&computePipeline, IID_PPV_ARGS(&m_rainCompute)), "Create rain particle compute pipeline");
	compile("ParticlePS", "ps_5_0", pixel);
	constexpr const char* vertexEntries[]{"DustVS", "FragmentVS", "LeafVS", "RainVS"};
	for (UINT pass = 0; pass < 4; ++pass)
	{
		compile(vertexEntries[pass], "vs_5_0", vertex);
		if (pass == 3) compile("RainPS", "ps_5_0", pixel);
		D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
		pipeline.pRootSignature = m_signature.Get();
		pipeline.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
		pipeline.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
		auto& blend = pipeline.BlendState.RenderTarget[0];
		blend.BlendEnable = TRUE;
		blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
		blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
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
		pipeline.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
		pipeline.SampleDesc.Count = 1;
		auto& output = pass == 0 ? m_dust : (pass == 1 ? m_fragments : (pass == 2 ? m_leaves : m_rain));
		CheckParticle(m_device->CreateGraphicsPipelineState(&pipeline, IID_PPV_ARGS(&output)), "Create particle graphics pipeline");
	}
}


// ---- 資源生成 ----
// 記述子はUAV・SRV・深度の3枠。粒子バッファと定数はこのクラスが所有する。
// 定数はフレーム分をMapしっぱなしにする。書く枠はframeIndexで分け、読まれている最中の上書きを避ける。
void GpuParticles::CreateResources(ID3D12Resource* depth)
{
	D3D12_DESCRIPTOR_HEAP_DESC heap{};
	heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
	heap.NumDescriptors = 3;
	heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
	CheckParticle(m_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&m_heap)), "Create particle descriptor heap");
	m_descriptorStride = m_device->GetDescriptorHandleIncrementSize(heap.Type);
	D3D12_HEAP_PROPERTIES properties{};
	properties.Type = D3D12_HEAP_TYPE_DEFAULT;
	properties.CreationNodeMask = properties.VisibleNodeMask = 1;

	constexpr UINT ParticleStride = 64;
	const auto particleDescription = Buffer(static_cast<UINT64>(Capacity) * ParticleStride,
		D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
	CheckParticle(m_device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &particleDescription,
		m_particleState, nullptr, IID_PPV_ARGS(&m_particles)), "Create GPU particle buffer");
	D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
	uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
	uav.Buffer.NumElements = Capacity;
	uav.Buffer.StructureByteStride = ParticleStride;
	auto handle = m_heap->GetCPUDescriptorHandleForHeapStart();
	m_device->CreateUnorderedAccessView(m_particles.Get(), nullptr, &uav, handle);
	D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
	srv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
	srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srv.Buffer.NumElements = Capacity;
	srv.Buffer.StructureByteStride = ParticleStride;
	handle.ptr += m_descriptorStride;
	m_device->CreateShaderResourceView(m_particles.Get(), &srv, handle);
	SetDepthDescriptor(depth);
	properties.Type = D3D12_HEAP_TYPE_UPLOAD;
	const auto constantsDescription = Buffer(ConstantBufferBytes);
	for (UINT frame = 0; frame < FrameCount; ++frame)
	{
		CheckParticle(m_device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &constantsDescription,
			D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_constants[frame])), "Create particle constants");
		const D3D12_RANGE noRead{0, 0};
		CheckParticle(m_constants[frame]->Map(0, &noRead, &m_mapped[frame]), "Map particle constants");
	}
}


// 深度を3枠目へ焼く。depthの所有は外で、指す先が生きている間だけこの記述子が有効。
// GPUが古い深度を読んでいる最中に張り替えない前提（差し替え側で待つ）。
void GpuParticles::SetDepthDescriptor(ID3D12Resource* depth)
{
	D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
	srv.Format = DXGI_FORMAT_R32_FLOAT;
	srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
	srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
	srv.Texture2D.MipLevels = 1;
	auto handle = m_heap->GetCPUDescriptorHandleForHeapStart();
	handle.ptr += 2 * static_cast<SIZE_T>(m_descriptorStride);
	m_device->CreateShaderResourceView(depth, &srv, handle);
}


// 深度が差し替わった後の入口。Resizeの後に呼ぶ。
void GpuParticles::RebindSceneDepth(ID3D12Resource* depth)
{

	SetDepthDescriptor(depth);
}


// ---- 計算と描画 ----
// commandsとhdrRtvは借り物。frameが今の条件で、mode・emission・opacityが無効なら何も積まずに戻る。
// frameIndexが定数バッファの範囲外なら例外。その枠をGPUが読み終わってから呼ぶ前提。
// 粒子バッファは計算で書いて描画で読む。状態はm_particleStateに残し、次回のRenderが前提にする。
// 深度はSRVで読むだけで書かない。描画先はhdrRtv。
void GpuParticles::Render(ID3D12GraphicsCommandList* commands, D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv,
	const GpuParticleFrame& frame)
{
	if ((frame.mode != ParticleMode::Ice && frame.mode != ParticleMode::Forest && frame.mode != ParticleMode::Rain) ||
		frame.emission <= 0.0f || frame.opacity <= 0.0f) return;
	if (frame.frameIndex >= FrameCount) throw std::runtime_error("Particle frame index is outside its constant buffers.");
	const bool forest = frame.mode == ParticleMode::Forest;
	const bool rain = frame.mode == ParticleMode::Rain;
	auto counts = rain ? GetRainParticleCounts(frame.quality) :
		(forest ? GetForestParticleCounts(frame.quality) : GetParticleCounts(frame.quality));

	const float burstProgress = std::clamp((frame.iceTime - 15.8f) / 1.4f, 0.0f, 1.0f);
	const float smoothBurst = burstProgress * burstProgress * (3 - 2 * burstProgress);
	const float burst = (forest || rain) ? 0.0f : smoothBurst;
	const float dustMultiplier = 1 + burst * 3;
	const UINT boostedDustCount = static_cast<UINT>(counts.dust * dustMultiplier);
	counts.dust = std::min(65536u, boostedDustCount);
	if (!frame.dustEnabled) counts.dust = 0;
	if (!frame.fragmentsEnabled) counts.fragments = 0;
	if (counts.dust + counts.fragments == 0) return;
	Constants constants{};
	XMStoreFloat4x4(&constants.viewProjection, XMMatrixTranspose(XMLoadFloat4x4(&frame.viewProjection)));
	constants.cameraPositionTime = XMFLOAT4(frame.cameraPosition.x, frame.cameraPosition.y,
		frame.cameraPosition.z, std::max(0.0f, (forest || rain) ? frame.elapsedTime : frame.iceTime));
	constants.cameraRightNear = XMFLOAT4(frame.cameraRight.x, frame.cameraRight.y, frame.cameraRight.z, frame.nearClip);
	constants.cameraUpFar = XMFLOAT4(frame.cameraUp.x, frame.cameraUp.y, frame.cameraUp.z, frame.farClip);
	constants.cameraForwardOpacity = XMFLOAT4(frame.cameraForward.x, frame.cameraForward.y, frame.cameraForward.z,
		std::clamp(frame.opacity, 0.0f, 1.0f));
	constants.counts = {counts.dust, counts.fragments, counts.dust + counts.fragments, static_cast<UINT>(frame.mode)};
	constants.windEmission = XMFLOAT4(frame.wind.x, frame.wind.y, frame.wind.z, std::clamp(frame.emission, 0.0f, 8.0f));
	constants.viewport = XMFLOAT4(static_cast<float>(std::max(1u, frame.width)),
		static_cast<float>(std::max(1u, frame.height)), forest ? 0.14f : 0.018f, 0.0f);
	constants.motionBurst = XMFLOAT4(0,0,burst,IceContactHeight);
	constants.iceJump = XMFLOAT4(IceJumpTakeoff,IceJumpLanding,IceJumpBothBlades,IceJumpCarveEnd);
	XMVECTOR direction=XMLoadFloat3(&frame.lightDirection);
	if (XMVectorGetX(XMVector3LengthSq(direction)) < 1e-10f) direction=XMVectorSet(0,-1,0,0);
	XMStoreFloat4(&constants.lightDirection,XMVector3Normalize(direction));
	constants.lightRadiance = XMFLOAT4(std::max(0.0f,frame.lightRadiance.x),
		std::max(0.0f,frame.lightRadiance.y),std::max(0.0f,frame.lightRadiance.z),0);
	constants.pointPositionRange=frame.pointPositionRange;
	constants.pointColorIntensity=frame.pointColorIntensity;
	constants.spotPositionRange=frame.spotPositionRange;
	constants.spotDirectionOuterCone=frame.spotDirectionOuterCone;
	constants.spotColorIntensity=frame.spotColorIntensity;
	constants.spotInnerCone=frame.spotInnerCone;
	constants.cameraVelocityShutter=XMFLOAT4(frame.cameraVelocity.x,frame.cameraVelocity.y,frame.cameraVelocity.z,
		std::clamp(frame.shutterSeconds,0.0f,0.05f));
	constants.rainDisplacement=XMFLOAT4(frame.rainDisplacement.x,frame.rainDisplacement.y,frame.rainDisplacement.z,0);
	// 定数はMap済みの枠へ直接書く。Unmapはしないので、書き先の寿命はm_constants側にある。
	std::memcpy(m_mapped[frame.frameIndex], &constants, sizeof(constants));
	ID3D12DescriptorHeap* heaps[]{m_heap.Get()};
	commands->SetDescriptorHeaps(1, heaps);
	if (m_particleState != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
	{
		const auto barrier = ParticleTransition(m_particles.Get(), m_particleState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
		commands->ResourceBarrier(1, &barrier);
	}
	commands->SetComputeRootSignature(m_signature.Get());
	commands->SetComputeRootConstantBufferView(0, m_constants[frame.frameIndex]->GetGPUVirtualAddress());
	commands->SetComputeRootDescriptorTable(1, m_heap->GetGPUDescriptorHandleForHeapStart());
	commands->SetPipelineState(rain ? m_rainCompute.Get() : (forest ? m_forestCompute.Get() : m_compute.Get()));

	constexpr UINT threadsPerGroup = 64;
	const UINT groupCount = (constants.counts[2] + threadsPerGroup - 1) / threadsPerGroup;
	commands->Dispatch(groupCount, 1, 1);

	const auto readable = ParticleTransition(m_particles.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
		D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
	commands->ResourceBarrier(1, &readable);
	m_particleState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
	commands->SetGraphicsRootSignature(m_signature.Get());
	commands->SetGraphicsRootConstantBufferView(0, m_constants[frame.frameIndex]->GetGPUVirtualAddress());
	auto table = m_heap->GetGPUDescriptorHandleForHeapStart();
	table.ptr += m_descriptorStride;
	commands->SetGraphicsRootDescriptorTable(2, table);
	commands->OMSetRenderTargets(1, &hdrRtv, FALSE, nullptr);
	const D3D12_VIEWPORT viewport{0, 0, constants.viewport.x, constants.viewport.y, 0, 1};
	const D3D12_RECT scissor{0, 0, static_cast<LONG>(frame.width), static_cast<LONG>(frame.height)};
	commands->RSSetViewports(1, &viewport);
	commands->RSSetScissorRects(1, &scissor);
	commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	commands->IASetVertexBuffers(0, 0, nullptr);
	commands->IASetIndexBuffer(nullptr);
	if (counts.dust)
	{
		commands->SetPipelineState(rain ? m_rain.Get() : m_dust.Get());
		commands->DrawInstanced(6, counts.dust, 0, 0);
	}
	if (counts.fragments)
	{
		commands->SetPipelineState(forest ? m_leaves.Get() : m_fragments.Get());
		commands->DrawInstanced(forest ? 6 : 24, counts.fragments, 0, 0);
	}
}

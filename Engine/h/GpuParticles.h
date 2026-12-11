#pragma once

#include "QualitySettings.h"
#include "RenderFrameCount.h"
#include <DirectXMath.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <array>

enum class ParticleMode : UINT { Ice, Rain, Forest };

struct GpuParticleFrame
{
	DirectX::XMFLOAT4X4 viewProjection{};  
	DirectX::XMFLOAT3 cameraPosition{};
	DirectX::XMFLOAT3 cameraRight{1, 0, 0};
	DirectX::XMFLOAT3 cameraUp{0, 1, 0};
	DirectX::XMFLOAT3 cameraForward{0, 0, 1};
	DirectX::XMFLOAT3 wind{};
	DirectX::XMFLOAT3 cameraVelocity{};
	DirectX::XMFLOAT3 rainDisplacement{};  
	DirectX::XMFLOAT3 lightDirection{0.2f, -0.8f, 0.3f};  
	DirectX::XMFLOAT3 lightRadiance{0.24f, 0.24f, 0.24f};  
	DirectX::XMFLOAT4 pointPositionRange{0,1,0,1}, pointColorIntensity{};
	DirectX::XMFLOAT4 spotPositionRange{0,1,0,1}, spotDirectionOuterCone{0,-1,0,0.5f};
	DirectX::XMFLOAT4 spotColorIntensity{}, spotInnerCone{0.7f,0,0,0};
	float iceTime = 0.0f;
	float elapsedTime = 0.0f;  
	float shutterSeconds = 0.018f;
	float nearClip = 0.1f;
	float farClip = 100.0f;
	float emission = 1.0f;
	float opacity = 1.0f;
	UINT frameIndex = 0;  
	UINT width = 1;
	UINT height = 1;
	QualityPreset quality = QualityPreset::Preview;
	ParticleMode mode = ParticleMode::Ice;
	bool dustEnabled = true;
	bool fragmentsEnabled = true;
};

struct ParticleCounts { UINT dust; UINT fragments; };
constexpr ParticleCounts GetParticleCounts(QualityPreset quality)
{
	switch (quality)
	{
	case QualityPreset::High: return {8192, 1024};
	case QualityPreset::Cinematic: return {16384, 2048};
	default: return {4096, 512};
	}
}

constexpr ParticleCounts GetForestParticleCounts(QualityPreset quality)
{
	switch (quality)
	{
	case QualityPreset::High: return {1024, 128};
	case QualityPreset::Cinematic: return {2048, 256};
	default: return {512, 64};
	}
}

constexpr ParticleCounts GetRainParticleCounts(QualityPreset quality)
{
	switch (quality)
	{
	case QualityPreset::High: return {8192, 0};
	case QualityPreset::Cinematic: return {12288, 0};
	default: return {4096, 0};
	}
}



class GpuParticles final
{
public:
	GpuParticles(ID3D12Device* device, ID3D12Resource* depth);
	void RebindSceneDepth(ID3D12Resource* depth);
	void Render(ID3D12GraphicsCommandList* commands, D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv,
		const GpuParticleFrame& frame);

private:
	static constexpr UINT FrameCount = RenderFrameCount;
	static constexpr UINT Capacity = 65536 + 4096;
	static constexpr UINT ConstantBufferBytes = 512;
	struct alignas(16) Constants
	{
		DirectX::XMFLOAT4X4 viewProjection;
		DirectX::XMFLOAT4 cameraPositionTime;
		DirectX::XMFLOAT4 cameraRightNear;
		DirectX::XMFLOAT4 cameraUpFar;
		DirectX::XMFLOAT4 cameraForwardOpacity;
		DirectX::XMFLOAT4 icePathPadding;  
		std::array<UINT, 4> counts;
		DirectX::XMFLOAT4 windEmission;
		DirectX::XMFLOAT4 viewport;
		DirectX::XMFLOAT4 motionBurst;  
		DirectX::XMFLOAT4 iceJump;  
		DirectX::XMFLOAT4 lightDirection;
		DirectX::XMFLOAT4 lightRadiance;
		DirectX::XMFLOAT4 pointPositionRange, pointColorIntensity;
		DirectX::XMFLOAT4 spotPositionRange, spotDirectionOuterCone;
		DirectX::XMFLOAT4 spotColorIntensity, spotInnerCone;
		DirectX::XMFLOAT4 cameraVelocityShutter;
		DirectX::XMFLOAT4 rainDisplacement;
	};
	void CreatePipeline();
	void CreateResources(ID3D12Resource* depth);
	void SetDepthDescriptor(ID3D12Resource* depth);
	Microsoft::WRL::ComPtr<ID3D12Device> m_device;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_heap;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> m_signature;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_compute;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_forestCompute;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_rainCompute;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_dust;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_fragments;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_leaves;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_rain;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_particles;
	std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, FrameCount> m_constants;
	std::array<void*, FrameCount> m_mapped{};
	D3D12_RESOURCE_STATES m_particleState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
	UINT m_descriptorStride = 0;
};

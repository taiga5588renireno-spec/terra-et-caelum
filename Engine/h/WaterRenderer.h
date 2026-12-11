#pragma once

#include "CinematicScene.h"
#include "RenderFrameCount.h"
#include "WaterMaterialData.h"
#include <DirectXMath.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <array>

struct WaterFrame
{

	DirectX::XMFLOAT4X4 viewProjection{};
	DirectX::XMFLOAT4X4 previousViewProjection{};
	DirectX::XMFLOAT4X4 inverseViewProjection{};
	DirectX::XMFLOAT4X4 reflectionViewProjection{};
	std::array<DirectX::XMFLOAT4X4, 3> directionalViewProjection{};
	DirectX::XMFLOAT3 cameraPosition{};
	DirectX::XMFLOAT3 cameraRight{1, 0, 0};
	DirectX::XMFLOAT3 cameraUp{0, 1, 0};

	DirectX::XMFLOAT3 lightDirection{0.5f, -0.8f, 0.3f};
	DirectX::XMFLOAT3 lightColor{1.0f, 0.88f, 0.68f};
	std::array<float, 3> cascadeFar{6.0f, 18.0f, 50.0f};
	float elapsed = 0.0f;

	float flowSpeed = WaterMaterial::FlowSpeed;
	bool titlePresentation = false;
	DirectX::XMFLOAT2 reflectionViewportScale{1,1};
	float lightIntensity = 2.2f;
	float environmentIntensity = 0.55f;
	float environmentMaxMip = 9.0f;
	float surfaceHeight = WaterMaterial::SurfaceHeight;
	UINT shadowResolution = 1024;
	UINT frameIndex = 0;  
	bool reflectionEnabled = true;
	bool refractionEnabled = true;
	bool shadowsEnabled = true;
	UINT debugView = 0;  
	UINT obstacleMask = 0xFu;  
};






class WaterRenderer final
{
public:
	WaterRenderer(ID3D12Device* device, UINT width, UINT height, ID3D12Resource* reflection,
		ID3D12Resource* environment, ID3D12Resource* directionalShadow, ID3D12Resource* normalTexture = nullptr);
	~WaterRenderer();
	WaterRenderer(const WaterRenderer&) = delete;
	WaterRenderer& operator=(const WaterRenderer&) = delete;
	void Resize(UINT width, UINT height, ID3D12Resource* reflection,
		ID3D12Resource* environment, ID3D12Resource* directionalShadow, ID3D12Resource* normalTexture = nullptr);
	void RebindResources(ID3D12Resource* reflection, ID3D12Resource* environment,
		ID3D12Resource* directionalShadow, ID3D12Resource* normalTexture = nullptr);
	void Render(ID3D12GraphicsCommandList* commands, ID3D12Resource* sceneColor,
		D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv, ID3D12Resource* depth, D3D12_CPU_DESCRIPTOR_HANDLE dsv,
		ID3D12Resource* velocity, D3D12_CPU_DESCRIPTOR_HANDLE velocityRtv,
		const D3D12_VERTEX_BUFFER_VIEW& vertices, const D3D12_INDEX_BUFFER_VIEW& indices,
		MeshRange mesh, const WaterFrame& frame);

private:
	static constexpr UINT FrameCount = RenderFrameCount;
	static constexpr UINT SrvCount = 6;
	struct alignas(16) Constants
	{
		DirectX::XMFLOAT4X4 viewProjection;
		DirectX::XMFLOAT4X4 previousViewProjection;
		DirectX::XMFLOAT4X4 inverseViewProjection;
		DirectX::XMFLOAT4X4 reflectionViewProjection;
		std::array<DirectX::XMFLOAT4X4, 3> directionalViewProjection;
		DirectX::XMFLOAT4 cameraPositionTime;
		DirectX::XMFLOAT4 cameraRight;
		DirectX::XMFLOAT4 cameraUp;
		DirectX::XMFLOAT4 lightDirectionIntensity;
		DirectX::XMFLOAT4 lightColorEnvironmentIntensity;
		DirectX::XMFLOAT4 cascadeFar;
		DirectX::XMFLOAT4 viewport;  
		DirectX::XMFLOAT4 surfaceSettings;  
		DirectX::XMFLOAT4 shadowSettings;  
		DirectX::XMFLOAT4 resourceSettings;  
		DirectX::XMFLOAT4 opticalSettings;  
		DirectX::XMFLOAT4 absorptionNormal;  
		DirectX::XMFLOAT4 scatteringFoam;  
		DirectX::XMFLOAT4 normalSettings;  
		DirectX::XMFLOAT4 secondarySettings;  
		std::array<DirectX::XMFLOAT4, 4> flowObstacles;  
		DirectX::XMFLOAT4 flowSettings;  
		DirectX::XMFLOAT4 wakeSettings;  
		DirectX::XMFLOAT4 reflectionViewportScale;
	};
	void CreatePipeline();
	void CreateConstantBuffers();
	void CreateCopyTargets();
	D3D12_CPU_DESCRIPTOR_HANDLE Srv(UINT index) const;
	Microsoft::WRL::ComPtr<ID3D12Device> m_device;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_srvHeap;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSignature;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_pipeline;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_opaqueColor;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_opaqueDepth;
	std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, FrameCount> m_constants;
	std::array<void*, FrameCount> m_mapped{};
	UINT m_width = 1;
	UINT m_height = 1;
	UINT m_srvStride = 0;
	UINT m_reflectionWidth = 1;
	UINT m_reflectionHeight = 1;
	float m_environmentMaxMip = 0;
	bool m_hasReflection = false;
	bool m_hasEnvironment = false;
	bool m_hasDirectionalShadow = false;
	bool m_hasNormalTexture = false;
};

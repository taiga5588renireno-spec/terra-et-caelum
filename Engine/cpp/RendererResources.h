#pragma once

#include "Renderer.h"
#include <stdexcept>

namespace RendererDetail
{
	using namespace DirectX;
	constexpr DXGI_FORMAT BackBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
	constexpr UINT TextureWidth = 256;
	constexpr UINT TextureHeight = 256;
	constexpr UINT CascadeCount = 3;
	constexpr UINT ShadowPassCount = CascadeCount + 1 + 6;
	constexpr UINT MainFrameSlot = 0;
	constexpr UINT ReflectionFrameSlot = 1;
	constexpr UINT MaxSceneObjects = 2048;
	constexpr float NearClip = 0.1f;
	constexpr float FarClip = 500.0f;

	constexpr UINT DrawSlotCount = (ShadowPassCount + 3) * MaxSceneObjects;
	constexpr std::array<float, CascadeCount> CascadeFar{6.0f, 18.0f, 50.0f};
	constexpr std::array<DXGI_FORMAT, 4> GBufferFormats{DXGI_FORMAT_R16G16B16A16_FLOAT,
		DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16_FLOAT};

	inline void Check(HRESULT result, const char* operation)
	{
		if (FAILED(result))
		{

			char errorCode[9]{};
			sprintf_s(errorCode, "%08lX", static_cast<unsigned long>(result));
			throw std::runtime_error(std::string(operation) + " failed (HRESULT 0x" + errorCode + ").");
		}
	}

	inline D3D12_HEAP_PROPERTIES HeapProperties(D3D12_HEAP_TYPE type)
	{

		D3D12_HEAP_PROPERTIES properties{};
		properties.Type = type;
		properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
		properties.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
		properties.CreationNodeMask = 1;
		properties.VisibleNodeMask = 1;
		return properties;
	}

	inline D3D12_RESOURCE_DESC BufferDescription(UINT64 size)
	{

		D3D12_RESOURCE_DESC description{};
		description.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		description.Width = size;
		description.Height = 1;
		description.DepthOrArraySize = 1;
		description.MipLevels = 1;
		description.Format = DXGI_FORMAT_UNKNOWN;
		description.SampleDesc.Count = 1;
		description.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		return description;
	}

	inline std::wstring ShaderPath()
	{

		wchar_t executablePath[MAX_PATH]{};
		const DWORD length = GetModuleFileNameW(nullptr, executablePath, MAX_PATH);
		if (length == 0 || length >= MAX_PATH)
		{
			throw std::runtime_error("Could not determine the HLSL shader path.");
		}
		std::wstring path(executablePath, length);
		const size_t separator = path.find_last_of(L"\\/");
		if (separator == std::wstring::npos)
		{
			throw std::runtime_error("Could not locate the application output directory.");
		}
		path.resize(separator + 1);
		path += L"TexturedMesh.hlsl";
		return path;
	}

struct alignas(16) FrameConstants
{
	XMFLOAT4 textureTint;
	XMFLOAT4 lightDirection;
	XMFLOAT4 lightColorIntensity;
	XMFLOAT4 cameraPosition;
	XMFLOAT4X4 inverseViewProjection;
	XMFLOAT4 backgroundDebug;
	XMFLOAT4 pointPositionRange;
	XMFLOAT4 pointColorIntensity;
	XMFLOAT4 spotPositionRange;
	XMFLOAT4 spotDirectionOuterCone;
	XMFLOAT4 spotColorIntensity;
	XMFLOAT4 spotInnerCone;
	std::array<XMFLOAT4X4, CascadeCount> directionalViewProjection;
	XMFLOAT4X4 spotViewProjection;
	XMFLOAT4 cameraForward;
	XMFLOAT4 cascadeFar;
	XMFLOAT4 shadowSettings;
	XMFLOAT4 pointNearFar;
	XMFLOAT4X4 reflectionViewProjection;
	XMFLOAT4 reflectionSettings;  
	XMFLOAT4 sceneTimeWind;  
	std::array<XMFLOAT4,9> environmentSh;
	XMFLOAT4 environmentSettings;
	XMFLOAT4 reflectionPlane;
	XMFLOAT4 riverTerrain;  
};



struct alignas(16) DrawConstants
{
	XMFLOAT4X4 world;
	XMFLOAT4X4 worldViewProjection;
	XMFLOAT4X4 previousWorldViewProjection;
	XMFLOAT4X4 worldNormal;
	XMFLOAT4 baseColor;
	XMFLOAT4 material;
	XMFLOAT4 surface;  
	XMFLOAT4 impostorCenterRadius;
	XMFLOAT4 impostorView;  
	XMFLOAT4 impostorUvBounds;
	XMFLOAT4 impostorAtlas;
	XMFLOAT4 impostorRight,impostorUp;
};
constexpr UINT AlignConstantBuffer(UINT bytes)
{

	constexpr UINT alignment = D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT;
	return (bytes + alignment - 1) & ~(alignment - 1);
}
constexpr UINT FrameConstantStride = AlignConstantBuffer(sizeof(FrameConstants));
constexpr UINT DrawConstantStride = AlignConstantBuffer(sizeof(DrawConstants));
constexpr UINT DrawArenaOffset = 2 * FrameConstantStride;
constexpr UINT ConstantBufferSize = DrawArenaOffset + DrawSlotCount * DrawConstantStride;
constexpr UINT TrailVertexBytes = MaxIceTrailVertices * sizeof(SceneVertex);
constexpr UINT TrailBufferSize = TrailVertexBytes + MaxIceTrailIndices * sizeof(std::uint32_t);
static_assert(sizeof(FrameConstants) == 848);
static_assert(sizeof(DrawConstants) == 400);
static_assert(sizeof(SceneVertex) == 64);

	inline D3D12_RESOURCE_BARRIER TransitionBarrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
		D3D12_RESOURCE_STATES after)
	{

		D3D12_RESOURCE_BARRIER barrier{};
		barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
		barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
		return barrier;
	}
}

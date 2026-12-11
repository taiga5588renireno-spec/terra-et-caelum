#pragma once

#include "QualitySettings.h"
#include "RenderFrameCount.h"
#include "LightningEvents.h"
#include <DirectXMath.h>
#include <array>
#include <cstdint>
#include <d3d12.h>
#include <wrl/client.h>

class GpuProfiler;

struct CloudFrame
{
    DirectX::XMFLOAT4X4 viewProjection{}, inverseViewProjection{};
    DirectX::XMFLOAT3 cameraPosition{}, lightDirection{-.45f, -.6f, -.55f};
    DirectX::XMFLOAT3 lightRadiance{3.2f, 2.82f, 2.18f}, wind{.7f, 0, .2f};
    float elapsed = 0, bottom = 17, top = 45, coverage = .48f, extinction = .84f;
    float storm = 0, clearing = 0, flash = 0, recoveryCrownHeight = 0;
    DirectX::XMFLOAT3 lightningPosition{};
    LightningEvents::Bolt lightning{};
    DirectX::XMFLOAT3 offset{};  
    float boltIntensity = 0;
    bool violetLightning = false;
    UINT frameIndex = 0;
    std::uint64_t historyRevision = 0;
    QualityPreset quality = QualityPreset::Preview;
    bool temporalEnabled = true;
    bool hazeEnabled = true;
};



class VolumetricCloud final
{
  public:
    VolumetricCloud(ID3D12Device *device, UINT width, UINT height, ID3D12Resource *depth);
    ~VolumetricCloud();
    void Resize(UINT width, UINT height, ID3D12Resource *depth);  
    void Render(ID3D12GraphicsCommandList *commands, D3D12_CPU_DESCRIPTOR_HANDLE hdr, const CloudFrame &frame,
                GpuProfiler *profiler = nullptr);


    std::array<std::uint64_t, 2> HistoryCounts() const
    {
        return m_historyCounts;
    }
    static UINT ViewSteps(QualityPreset quality);

  private:
    struct alignas(16) Constants
    {
        DirectX::XMFLOAT4X4 inverseViewProjection, viewProjection, previousViewProjection;
        DirectX::XMFLOAT4 cameraTime, previousCamera, sunDirectionExtinction, sunColorCoverage;
        DirectX::XMFLOAT4 layer, windAndClearing, previousWind, resolution, samples, temporal;
        DirectX::XMFLOAT4 lightningPositionFlash, lightningSettings;
        std::array<LightningEvents::Segment, LightningEvents::MaxSegments> lightning;
        DirectX::XMFLOAT4 cloudOffset;
    };
    void CreatePipeline();
    void CreateNoise();
    void CreateTargets(ID3D12Resource *depth);
    D3D12_GPU_DESCRIPTOR_HANDLE Table(UINT index) const;
    D3D12_CPU_DESCRIPTOR_HANDLE Rtv(UINT index, bool metadata = false) const;
    Microsoft::WRL::ComPtr<ID3D12Device> m_device;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_signature;
    std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, 4> m_pipeline;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_srvHeap, m_rtvHeap;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> m_noise;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 3> m_color, m_metadata;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, RenderFrameCount> m_constants;
    std::array<void *, RenderFrameCount> m_mapped{};
    UINT m_width = 1, m_height = 1, m_srvStride = 0, m_rtvStride = 0, m_history = 0;
    bool m_historyValid = false;
    std::array<std::uint64_t, 2> m_historyCounts{};  
    CloudFrame m_previous{};
};

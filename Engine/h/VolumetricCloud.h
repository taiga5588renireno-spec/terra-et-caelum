// ============================================================
// ファイル: VolumetricCloud.h
// 体積雲の担当。半解像度でレイマーチし、履歴と混ぜて重さと見た目を両立させる。
// 空と霧はAtmosphere、合成先のHDRは呼び出し側のもの。
// ============================================================
// 体積雲の入口。雲の形を作るノイズ生成と、半解像度で描いて履歴と混ぜる流れを持つ。
// 問題はフル解像度でレイマーチすると重いこと。考えは画素数を落とし、時間方向で補うこと。
// 結果として Preview 1080p で 3.39ms（RTX 3050 Laptop 実測）に収めた。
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

// 1フレーム分の入力。シーン側はここだけ埋めればよく、雲内部の都合は持ち込まない。
// 前フレームと比較して履歴が使えるか判定するので、見た目を変える値は全部ここに集める。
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



// 担当は雲だけ。空と霧は Atmosphere、合成先の HDR は呼び出し側のもの。
class VolumetricCloud final
{
  public:
    // deviceはComPtrで保持する。depthは借り物で、作り直したらResizeで知らせる。
    // 破棄・再生成前にGPU完了を待つこと。生成失敗時は例外で知らせる前提。
    VolumetricCloud(ID3D12Device *device, UINT width, UINT height, ID3D12Resource *depth);
    ~VolumetricCloud();
    // サイズと深度を更新し、半解像度ターゲットと履歴を作り直す。Renderより先に呼ぶ。
    void Resize(UINT width, UINT height, ID3D12Resource *depth);  
    // March（半解像度）→ Temporal（前フレーム再投影）→ Composite（HDR へ）の順で積む。
    void Render(ID3D12GraphicsCommandList *commands, D3D12_CPU_DESCRIPTOR_HANDLE hdr, const CloudFrame &frame,
                GpuProfiler *profiler = nullptr);


    // 履歴が使えた／捨てた回数。捨ててばかりなら条件が厳しすぎる、と気付くための計測。
    std::array<std::uint64_t, 2> HistoryCounts() const
    {
        return m_historyCounts;
    }
    // 品質ごとのレイマーチ歩数。歩数を増やすほど層の境目が滑らかになるが、そのまま重くなる。
    static UINT ViewSteps(QualityPreset quality);

  private:
    // シェーダへ渡す定数。float4 単位に詰めるのは、HLSL 側の並びとずらさないため。
    struct alignas(16) Constants
    {
        DirectX::XMFLOAT4X4 inverseViewProjection, viewProjection, previousViewProjection;
        DirectX::XMFLOAT4 cameraTime, previousCamera, sunDirectionExtinction, sunColorCoverage;
        DirectX::XMFLOAT4 layer, windAndClearing, previousWind, resolution, samples, temporal;
        DirectX::XMFLOAT4 lightningPositionFlash, lightningSettings;
        std::array<LightningEvents::Segment, LightningEvents::MaxSegments> lightning;
        DirectX::XMFLOAT4 cloudOffset;
    };
    // パイプライン4本（March / Temporal / Composite / Lightning）を用意する。
    void CreatePipeline();
    // 雲の形の元になる3Dノイズを起動時に焼く。毎フレーム作るものではない。
    void CreateNoise();
    // 半解像度の色＋メタデータと、入力を束ねたテーブルを作り直す。履歴はここで無効になる。
    void CreateTargets(ID3D12Resource *depth);
    D3D12_GPU_DESCRIPTOR_HANDLE Table(UINT index) const;
    D3D12_CPU_DESCRIPTOR_HANDLE Rtv(UINT index, bool metadata = false) const;
    // 所有資源はこの下のComPtr群。m_mappedはm_constantsへの借りた書き込み先。
    // 深度は所有せず、CreateTargetsでビューだけ張る。
    Microsoft::WRL::ComPtr<ID3D12Device> m_device;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_signature;
    // 描画パス4本分。順番は CreatePipeline の entries と対応する。
    std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, 4> m_pipeline;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_srvHeap, m_rtvHeap;
    // 大きい形用と細部用の3Dテクスチャ。役割を分けないと、もこもこ感と輪郭が両立しない。
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> m_noise;
    // [0]=今フレームの March 結果、[1][2]=履歴を交互に使う。メタデータは再投影の手がかり。
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 3> m_color, m_metadata;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, RenderFrameCount> m_constants;
    std::array<void *, RenderFrameCount> m_mapped{};
    UINT m_width = 1, m_height = 1, m_srvStride = 0, m_rtvStride = 0, m_history = 0;
    // 履歴が信用できるか。リサイズ直後や場面が跳んだ直後は false から始める。
    bool m_historyValid = false;
    std::array<std::uint64_t, 2> m_historyCounts{};  
    // 前フレームの入力そのもの。再投影と「履歴を捨てるべきか」の判定に使う。
    CloudFrame m_previous{};
};

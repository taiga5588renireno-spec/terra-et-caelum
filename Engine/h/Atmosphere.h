// ============================================================
// ファイル: Atmosphere.h
// 空と霧をHDRへ重ねる担当。深度と影を見て、遠くほど空気に溶ける見え方を作る。
// シーン本体は描かず、描かれた絵の奥行きに空気を足すだけに絞る。
// ============================================================
#pragma once

#include "QualitySettings.h"
#include "RenderFrameCount.h"
#include <DirectXMath.h>
#include <array>
#include <d3d12.h>
#include <wrl/client.h>

// 1フレーム分の入力。呼び出し側が埋め、Renderの間だけ生きていればよい（参照のみ）。
// 行列・光・霧・空の色をここに集め、内部の定数レイアウトは外へ出さない。
struct AtmosphereFrame
{

    DirectX::XMFLOAT4X4 inverseViewProjection{};
    std::array<DirectX::XMFLOAT4X4, 3> directionalViewProjection{};
    DirectX::XMFLOAT3 cameraPosition{};
    DirectX::XMFLOAT3 cameraForward{0, 0, 1};

    DirectX::XMFLOAT3 lightDirection{0.5f, -0.8f, 0.3f};
    DirectX::XMFLOAT3 lightColor{1.0f, 0.88f, 0.68f};
    float lightIntensity = 3.2f;
    std::array<float, 3> cascadeFar{6.0f, 18.0f, 50.0f};
    DirectX::XMFLOAT3 wind{0.45f, 0.0f, 0.2f};
    float elapsed = 0.0f;
    float fogDensity = 0.012f;
    float fogHeightFalloff = 0.18f;
    DirectX::XMFLOAT3 fogColor{0.52f, 0.60f, 0.48f};
    DirectX::XMFLOAT3 skyZenith{0.11f, 0.25f, 0.46f};
    float highCloudCoverage = 0.0f;
    DirectX::XMFLOAT3 skyHorizon{0.54f, 0.66f, 0.73f};
    float nearClip = 0.1f;
    float farClip = 500.0f;
    UINT frameIndex = 0;  
    UINT viewIndex = 0;   
    float reflectionHeight = -0.16f;  
    UINT width = 1;
    UINT height = 1;
    UINT shadowMapResolution = 1024;
    QualityPreset quality = QualityPreset::Preview;
    bool shadowsEnabled = true;
    bool fogEnabled = true;
    bool skyEnabled = true;
};




// 空と霧の描画担当。パイプライン・ヒープ・定数バッファはComPtrで所有する。
// depth／影／反射深度は借り物で所有しない。差し替えたらRebindResourcesかResizeで知らせる。
// 破棄・再生成の前に、GPUがこの資源を使い終わっていること（呼び出し側で待つ）。
class Atmosphere final
{
  public:
    // deviceはComPtrで保持する。depth等は借り物で、使う間は呼び出し側が生かす。
    // reflectionDepthはnullptr可（反射なし）。生成失敗時は例外で知らせる前提。
    Atmosphere(ID3D12Device *device, ID3D12Resource *depth, ID3D12Resource *directionalShadow,
               ID3D12Resource *reflectionDepth = nullptr);
    ~Atmosphere();
    Atmosphere(const Atmosphere &) = delete;
    Atmosphere &operator=(const Atmosphere &) = delete;
    // 借り物の差し替えだけを行う。サイズが変わる場合はResizeを使う。
    // 旧資源をGPUが使用中なら、先に完了を待ってから呼ぶ。
    void RebindResources(ID3D12Resource *depth, ID3D12Resource *directionalShadow,
                         ID3D12Resource *reflectionDepth = nullptr);
    // 出力サイズと借り物をまとめて更新する。リサイズ後にRenderより先に呼ぶ。
    void Resize(UINT width, UINT height, ID3D12Resource *depth, ID3D12Resource *directionalShadow,
                ID3D12Resource *reflectionDepth = nullptr);
    // hdrRtvへ空と霧を積む。commandsは呼び出し側のもので、ここでは提出しない。
    // reflectionRectは反射描画時の切り取り範囲。不要ならnullptr。
    // 前提: depth等が読み取り可能な状態で、frameのサイズがResizeと一致していること。
    void Render(ID3D12GraphicsCommandList *commands, D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv, const AtmosphereFrame &frame,
                const D3D12_RECT *reflectionRect);

  private:
    static constexpr UINT FrameCount = RenderFrameCount;
    static constexpr UINT ViewConstantStride = 512;
    // HLSLのcbufferと1対1。順番を変えたらシェーダ側も必ず合わせる。
    struct alignas(16) Constants
    {
        DirectX::XMFLOAT4X4 inverseViewProjection;
        std::array<DirectX::XMFLOAT4X4, 3> directionalViewProjection;
        DirectX::XMFLOAT4 cameraPositionTime;
        DirectX::XMFLOAT4 cameraForwardFar;
        DirectX::XMFLOAT4 lightDirectionIntensity;
        DirectX::XMFLOAT4 lightColor;
        DirectX::XMFLOAT4 skyZenith;
        DirectX::XMFLOAT4 skyHorizon;
        DirectX::XMFLOAT4 fogColorDensity;
        DirectX::XMFLOAT4 fogSettings;  
        DirectX::XMFLOAT4 wind;
        DirectX::XMFLOAT4 cascadeFar;
        DirectX::XMFLOAT4 shadowSettings;  
        DirectX::XMFLOAT4 viewport;        
    };
    void CreatePipeline();
    void CreateConstantBuffers();
    // 所有する資源はこの下のComPtr群。m_mappedはm_constantsへの借りた書き込み先で、
    // 対応する定数バッファより長く使わない。破棄は宣言の逆順に自動で進む。
    Microsoft::WRL::ComPtr<ID3D12Device> m_device;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_heap;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> m_signature;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> m_skyFog;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, FrameCount> m_constants;
    std::array<void *, FrameCount> m_mapped{};
    UINT m_width = 1;
    UINT m_height = 1;
    bool m_hasDirectionalShadow = false;
};

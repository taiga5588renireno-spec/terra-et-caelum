// ============================================================
// ファイル: GpuParticles.h
// 氷の粉・雨・森の塵をGPU側で動かして描く担当。CPUで1粒ずつ追わない。
// 場面で粒の意味が変わるので、モードとフレーム入力で切り替える。
// ============================================================
#pragma once

#include "QualitySettings.h"
#include "RenderFrameCount.h"
#include <DirectXMath.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <array>

// 粒の意味。Iceは氷の粉、Rainは雨、Forestは森の塵と葉。
enum class ParticleMode : UINT { Ice, Rain, Forest };

// 1フレーム分の入力。参照で渡され、Renderの間だけ生きていればよい。
// カメラ・風・光・時刻を集め、粒の内部状態は外へ出さない。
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
// 品質ごとの粒数（塵／破片）。増やすほど密度は上がるが、そのまま重くなる。
constexpr ParticleCounts GetParticleCounts(QualityPreset quality)
{
	switch (quality)
	{
	case QualityPreset::High: return {8192, 1024};
	case QualityPreset::Cinematic: return {16384, 2048};
	default: return {4096, 512};
	}
}

// 森用。画面を埋めすぎないよう、本編より控えめな個数。
constexpr ParticleCounts GetForestParticleCounts(QualityPreset quality)
{
	switch (quality)
	{
	case QualityPreset::High: return {1024, 128};
	case QualityPreset::Cinematic: return {2048, 256};
	default: return {512, 64};
	}
}

// 雨用。破片は使わないので0。
constexpr ParticleCounts GetRainParticleCounts(QualityPreset quality)
{
	switch (quality)
	{
	case QualityPreset::High: return {8192, 0};
	case QualityPreset::Cinematic: return {12288, 0};
	default: return {4096, 0};
	}
}



// パイプライン・粒バッファ・定数はComPtrで所有する。depthは借り物。
// 差し替えたらRebindSceneDepthで知らせる。破棄・再生成前にGPU完了を待つこと。
class GpuParticles final
{
public:
	// deviceは保持する。depthは借り物で、使う間は呼び出し側が生かす。
	GpuParticles(ID3D12Device* device, ID3D12Resource* depth);
	// 深度の差し替え。リサイズ等で深度を作り直したらRenderより先に呼ぶ。
	void RebindSceneDepth(ID3D12Resource* depth);
	// 粒を更新してhdrRtvへ描く。commandsは借り物で、提出は呼び出し側。
	// 前提: depthが読み取り可能で、frame.modeと場面が合っていること。
	void Render(ID3D12GraphicsCommandList* commands, D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv,
		const GpuParticleFrame& frame);

private:
	static constexpr UINT FrameCount = RenderFrameCount;
	static constexpr UINT Capacity = 65536 + 4096;
	static constexpr UINT ConstantBufferBytes = 512;
	// HLSLのcbufferと1対1。順番を変えたらシェーダ側も合わせる。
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
	// 所有資源はこの下のComPtr群。m_mappedはm_constantsへの借りた書き込み先。
	// m_particlesは更新と描画で状態が変わるので、m_particleStateで今の状態を追う。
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

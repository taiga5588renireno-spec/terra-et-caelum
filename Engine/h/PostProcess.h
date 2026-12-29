// ============================================================
// ファイル: PostProcess.h
// HDRの絵を、画面に出せる絵に仕上げる担当。露出・ブルーム・被写界深度・動きのぼけをここでまとめる。
// シーン描画とは分け、最後の見え方の調整だけを扱う。
// ============================================================
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>

// 仕上げの調整値。場面ごとに補間された値が入る。値渡しの受け皿。
struct PostProcessSettings
{
	float exposureEv = 0.0f;
	float bloomStrength = 0.35f;
	float saturation = 1.05f;
	std::array<float, 3> colorTint{1.0f, 1.0f, 1.0f};
	float vignette = 0.12f;
	float whiteBlend = 0.0f;
	float blackBlend = 0.0f;
	float cloudEntrySeconds = 0.0f;
	float cloudEntryOpacity = 0.0f;
	float overlayOpacity = 0.0f;
	float focusDistance = 4.8f;
	float aperture = 2.8f;
	float nearClip = 0.1f;
	float farClip = 100.0f;
	float bloomThreshold = 1.0f;
	float motionScale = 0.5f;
	float maxDofRadiusPixels = 18.0f;
	bool bloomEnabled = true;
	bool dofEnabled = true;
	bool motionEnabled = true;
	bool debugGBuffer = false;
};



// HDRを画面用に仕上げる。ターゲット・パイプライン・ヒープはComPtrで所有する。
// depth／velocity／overlayAtlasは借り物。作り直したらResizeで知らせる。
// 破棄・再生成前にGPU完了を待つこと。SceneColorは内部所有で外は借りるだけ。
class PostProcess final
{
public:
	// deviceは保持する。depth等は借り物で、使う間は呼び出し側が生かす。
	PostProcess(ID3D12Device* device, UINT width, UINT height, ID3D12Resource* depth,
		ID3D12Resource* velocity, ID3D12Resource* overlayAtlas);
	// サイズと借り物を更新し、内部ターゲットを作り直す。Renderより先に呼ぶ。
	void Resize(UINT width, UINT height, ID3D12Resource* depth, ID3D12Resource* velocity);
	// SceneColorへ描かれた絵を仕上げてoutputへ出す。commandsは借り物で提出しない。
	// 前提: シーン描画が済み、depth／velocityが読み取り可能な状態であること。
	void Render(ID3D12GraphicsCommandList* commands, D3D12_CPU_DESCRIPTOR_HANDLE output,
		const PostProcessSettings& settings);
	// シーン描画先への借りたポインタ。このオブジェクトが生きている間だけ有効。
	// リサイズで作り直されるので、保持せず毎回取り直す。
	ID3D12Resource* SceneColor() const { return m_targets[0].Get(); }
	// SceneColorの描画先ビュー。リサイズ後は取り直す。
	D3D12_CPU_DESCRIPTOR_HANDLE SceneColorRtv() const;
	static constexpr DXGI_FORMAT ColorFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

private:
	static constexpr UINT BloomLevels = 4;
	static constexpr UINT TargetCount = 3 + BloomLevels * 2;
	static constexpr UINT TableCount = 21;
	static constexpr UINT DescriptorsPerTable = 5;
	enum class Shader { Motion, Dof, Extract, Downsample, Blur, Upsample, Composite, Count };
	// シェーダへ渡す定数。float4単位に詰め、HLSL側と並びを合わせる。
	struct Constants
	{
		std::array<float, 4> sampling{};
		std::array<float, 4> grading{};
		std::array<float, 4> lens{};
		std::array<float, 4> options{};
		std::array<float, 4> colorTint{};
		std::array<float, 4> cloudEntry{};
	};
	static_assert(sizeof(Constants) == 96);
	static constexpr UINT ConstantCount = sizeof(Constants) / sizeof(float);
	void CreatePipeline();
	void CreateTargets(ID3D12Resource* depth, ID3D12Resource* velocity);
	void Draw(ID3D12GraphicsCommandList* commands, Shader shader, UINT table, UINT source,
		UINT destination, Constants constants);
	void Composite(ID3D12GraphicsCommandList* commands, UINT table,
		D3D12_CPU_DESCRIPTOR_HANDLE output, Constants constants);
	D3D12_CPU_DESCRIPTOR_HANDLE Rtv(UINT index) const;
	D3D12_GPU_DESCRIPTOR_HANDLE Table(UINT index) const;

	// 所有資源はこの下のComPtr群。m_targetsが色・ブルーム等の作業場。
	// m_overlayAtlasは借り物をComPtrで保持し、寿命だけ延ばす。
	Microsoft::WRL::ComPtr<ID3D12Device> m_device;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_srvHeap;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSignature;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_overlayAtlas;
	std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, static_cast<UINT>(Shader::Count)> m_pipelines;
	std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, TargetCount> m_targets;
	UINT m_rtvStride = 0;
	UINT m_srvStride = 0;
	UINT m_width = 0;
	UINT m_height = 0;
};

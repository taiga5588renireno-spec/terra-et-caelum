#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <array>

struct PostProcessSettings
{
	float exposureEv = 0.0f;
	float bloomStrength = 0.35f;
	float saturation = 1.05f;
	std::array<float, 3> colorTint{1.0f, 1.0f, 1.0f};
	float vignette = 0.12f;
	float whiteBlend = 0.0f;
	float blackBlend = 0.0f;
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



class PostProcess final
{
public:
	PostProcess(ID3D12Device* device, UINT width, UINT height, ID3D12Resource* depth,
		ID3D12Resource* velocity, ID3D12Resource* overlayAtlas);
	void Resize(UINT width, UINT height, ID3D12Resource* depth, ID3D12Resource* velocity);
	void Render(ID3D12GraphicsCommandList* commands, D3D12_CPU_DESCRIPTOR_HANDLE output,
		const PostProcessSettings& settings);
	ID3D12Resource* SceneColor() const { return m_targets[0].Get(); }
	D3D12_CPU_DESCRIPTOR_HANDLE SceneColorRtv() const;
	static constexpr DXGI_FORMAT ColorFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

private:
	static constexpr UINT BloomLevels = 4;
	static constexpr UINT TargetCount = 3 + BloomLevels * 2;
	static constexpr UINT TableCount = 21;
	static constexpr UINT DescriptorsPerTable = 5;
	enum class Shader { Motion, Dof, Extract, Downsample, Blur, Upsample, Composite, Count };
	struct Constants
	{
		std::array<float, 4> sampling{};
		std::array<float, 4> grading{};
		std::array<float, 4> lens{};
		std::array<float, 4> options{};
		std::array<float, 4> colorTint{};
	};
	static_assert(sizeof(Constants) == 80);
	static constexpr UINT ConstantCount = sizeof(Constants) / sizeof(float);
	void CreatePipeline();
	void CreateTargets(ID3D12Resource* depth, ID3D12Resource* velocity);
	void Draw(ID3D12GraphicsCommandList* commands, Shader shader, UINT table, UINT source,
		UINT destination, Constants constants);
	void Composite(ID3D12GraphicsCommandList* commands, UINT table,
		D3D12_CPU_DESCRIPTOR_HANDLE output, Constants constants);
	D3D12_CPU_DESCRIPTOR_HANDLE Rtv(UINT index) const;
	D3D12_GPU_DESCRIPTOR_HANDLE Table(UINT index) const;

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

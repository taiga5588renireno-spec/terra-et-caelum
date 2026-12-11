// ============================================================
// ファイル: WaterRenderer.h
// 川面の描画担当。川底が見える屈折と、木々が映る実景反射を同時に出す。
// 波の計算はWater.hlsl側。ここは材料を揃えて渡す入口。
// ============================================================
// 川面の描画担当。川底の石が見える屈折と、木々が映る実景反射を同時に出すための入口。
// 波の計算自体はWater.hlsl側で、ここはその材料（行列・コピー・材質値）を揃えて渡す。
// 流れに沿う波や岩まわりの乱れも、値の受け渡しはここに集約する。
#pragma once

#include "CinematicScene.h"
#include "RenderFrameCount.h"
#include "WaterMaterialData.h"
#include <DirectXMath.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <array>

// 1フレームごとに変わるものだけを集めた受け皿。材質の固定値はWaterMaterial側に置く。
// こう分けると、見た目の調整と毎フレームの状態更新が混ざらない。
struct WaterFrame
{

	// 本描画・前フレーム（速度用）・逆行列（深度から川底の位置を戻す用）・反射用を並べる。
	// 屈折は「どこまで沈んでいるか」が要るので、色だけでなく深度と逆行列がセットになる。
	DirectX::XMFLOAT4X4 viewProjection{};
	DirectX::XMFLOAT4X4 previousViewProjection{};
	DirectX::XMFLOAT4X4 inverseViewProjection{};
	DirectX::XMFLOAT4X4 reflectionViewProjection{};
	std::array<DirectX::XMFLOAT4X4, 3> directionalViewProjection{};
	DirectX::XMFLOAT3 cameraPosition{};
	DirectX::XMFLOAT3 cameraRight{1, 0, 0};
	DirectX::XMFLOAT3 cameraUp{0, 1, 0};

	// 光と影の向き。影は近・中・遠の3段で、川辺の木影が粗くならないよう分けてある。
	DirectX::XMFLOAT3 lightDirection{0.5f, -0.8f, 0.3f};
	DirectX::XMFLOAT3 lightColor{1.0f, 0.88f, 0.68f};
	std::array<float, 3> cascadeFar{6.0f, 18.0f, 50.0f};
	float elapsed = 0.0f;

	// 流速は波が川の流れに沿って進む速さ。タイトル用は見せ方が違うので別扱いにする。
	float flowSpeed = WaterMaterial::FlowSpeed;
	bool titlePresentation = false;
	DirectX::XMFLOAT2 reflectionViewportScale{1,1};
	// 反射が取れない場面でも水面が真っ黒にならないよう、環境光の強さも一緒に持つ。
	float lightIntensity = 2.2f;
	float environmentIntensity = 0.55f;
	float environmentMaxMip = 9.0f;
	// 水面の高さと、反射・屈折・影を切るスイッチ。切って比べられることが調整の前提。
	float surfaceHeight = WaterMaterial::SurfaceHeight;
	UINT shadowResolution = 1024;
	UINT frameIndex = 0;  
	bool reflectionEnabled = true;
	bool refractionEnabled = true;
	bool shadowsEnabled = true;
	// debugViewは反射だけ・屈折だけ等を単独で見るため。合成後だと原因が切り分けられない。
	// obstacleMaskは岩ごとの流れの乱れを個別に止めるためのもの。
	UINT debugView = 0;  
	UINT obstacleMask = 0xFu;  
};






// 水面メッシュを1回描くためのクラス。半透明ブレンドには頼らず、シェーダで合成して上書きする。
class WaterRenderer final
{
public:
	// 反射・環境・影・法線は外で作ったものを借りる。無いものはnullptrで渡してよい。
	WaterRenderer(ID3D12Device* device, UINT width, UINT height, ID3D12Resource* reflection,
		ID3D12Resource* environment, ID3D12Resource* directionalShadow, ID3D12Resource* normalTexture = nullptr);
	~WaterRenderer();
	WaterRenderer(const WaterRenderer&) = delete;
	WaterRenderer& operator=(const WaterRenderer&) = delete;
	// Resizeは画面サイズ依存のコピー先だけ作り直す。Rebindは借り物の差し替えだけ。
	// 分けておくと、解像度変更のたびにパイプラインまで作り直さずに済む。
	void Resize(UINT width, UINT height, ID3D12Resource* reflection,
		ID3D12Resource* environment, ID3D12Resource* directionalShadow, ID3D12Resource* normalTexture = nullptr);
	void RebindResources(ID3D12Resource* reflection, ID3D12Resource* environment,
		ID3D12Resource* directionalShadow, ID3D12Resource* normalTexture = nullptr);
	// 描画済みの不透明シーンを受け取り、水面をHDRと速度の両方へ書く。
	// 速度も書くのは、水面だけモーションブラーから外れて浮いて見えないため。
	void Render(ID3D12GraphicsCommandList* commands, ID3D12Resource* sceneColor,
		D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv, ID3D12Resource* depth, D3D12_CPU_DESCRIPTOR_HANDLE dsv,
		ID3D12Resource* velocity, D3D12_CPU_DESCRIPTOR_HANDLE velocityRtv,
		const D3D12_VERTEX_BUFFER_VIEW& vertices, const D3D12_INDEX_BUFFER_VIEW& indices,
		MeshRange mesh, const WaterFrame& frame);

private:
	static constexpr UINT FrameCount = RenderFrameCount;
	static constexpr UINT SrvCount = 6;
	// HLSLのcbufferと1対1で並ぶ定数。順番を変えたらシェーダ側も必ず合わせる。
	// float4単位に詰めるのは、境界をまたいで値がずれる事故を避けるため。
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
		// ここから下は水の見た目そのもの。屈折率・吸収・散乱・泡・法線の強さをまとめて渡す。
		// 川底の石を残しつつ水の色を乗せるかは、この辺のバランスで決まる。
		DirectX::XMFLOAT4 opticalSettings;  
		DirectX::XMFLOAT4 absorptionNormal;  
		DirectX::XMFLOAT4 scatteringFoam;  
		DirectX::XMFLOAT4 normalSettings;  
		DirectX::XMFLOAT4 secondarySettings;  
		// 岩の位置と影響範囲。流れが岩を避けて曲がる・後ろに尾を引く表現の材料になる。
		std::array<DirectX::XMFLOAT4, 4> flowObstacles;  
		DirectX::XMFLOAT4 flowSettings;  
		DirectX::XMFLOAT4 wakeSettings;  
		DirectX::XMFLOAT4 reflectionViewportScale;
	};
	// 生成はパイプライン／定数／コピー先の3つに分ける。失敗した場所を追いやすくするため。
	void CreatePipeline();
	void CreateConstantBuffers();
	void CreateCopyTargets();
	D3D12_CPU_DESCRIPTOR_HANDLE Srv(UINT index) const;
	// SRVは6枠固定：不透明色・不透明深度・反射・環境・影・法線。順番がシェーダのt0〜t5に対応する。
	// 所有資源はこの下のComPtr群。反射・環境・影・法線は借り物で、
	// ビューだけ張る。差し替えたらRebindResources／Resizeで知らせる。
	// m_mappedはm_constantsへの借りた書き込み先。破棄前にGPU完了を待つこと。
	Microsoft::WRL::ComPtr<ID3D12Device> m_device;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_srvHeap;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSignature;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_pipeline;
	// 屈折で読むためのコピー先。描画中のRTはそのまま読めないので、石や川底を先に写し取る。
	Microsoft::WRL::ComPtr<ID3D12Resource> m_opaqueColor;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_opaqueDepth;
	// 定数はフレーム数ぶん持ち、書き込み中のものをGPUが読む競合を避ける。
	std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, FrameCount> m_constants;
	std::array<void*, FrameCount> m_mapped{};
	UINT m_width = 1;
	UINT m_height = 1;
	UINT m_srvStride = 0;
	UINT m_reflectionWidth = 1;
	UINT m_reflectionHeight = 1;
	float m_environmentMaxMip = 0;
	// 借り物があるかどうか。無いのに読むと壊れるので、シェーダへ渡す有効フラグの元になる。
	bool m_hasReflection = false;
	bool m_hasEnvironment = false;
	bool m_hasDirectionalShadow = false;
	bool m_hasNormalTexture = false;
};

// ============================================================
// ファイル: Renderer.h
// 描画全体の司令塔。影・反射・本編・水・空と雲・ポストの順序を決める。
// シーンの評価は持たず、渡されたフレームをどう描くかだけを決める。
// ============================================================
#pragma once

// Rendererの公開面と、1フレーム描くのに必要な状態を全部ここに集める。
// デバイス生成・パス記録・資産アップロードの実装はRenderer*.cpp側に分けた。
// ここを見れば「何を切り替えられて、何を持っているか」が分かる形にしたい。
#include <Windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include "Camera.h"
#include "CinematicSequence.h"
#include "CinematicScene.h"
#include "QualitySettings.h"
#include "RenderFrameCount.h"
#include "ProductionAssets.h"
#include "AssetTexture.h"
#include "GpuProfiler.h"
#include "WaterMaterialData.h"
#include "SceneLayout.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <iosfwd>
#include <span>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class PostProcess;
class GpuParticles;
class Atmosphere;
class VolumetricCloud;
class WaterRenderer;

struct ID3D12CommandAllocator;
struct ID3D12CommandQueue;
struct ID3D12Device;
struct ID3D12GraphicsCommandList;
struct ID3D12DescriptorHeap;
struct ID3D12PipelineState;
struct ID3D12Resource;
struct ID3D12RootSignature;
struct ID3D12Fence;
struct IDXGISwapChain3;
struct IDXGIAdapter3;

// 計測結果はGPU名が分からないと比べられない。だから数値と一緒に素性を返す。
struct RenderProfileDevice
{
	std::string adapterName, adapterLuid;
	UINT vendorId=0, deviceId=0;
	bool software=false, gpuTimestampAvailable=false;
	UINT64 timestampFrequency=0, localMemoryBudget=0, localMemoryUsage=0;
	UINT width=0, height=0;
};

// 描画回数だけだと、LODで減ったのかカリングで減ったのか分からない。
// 本編・反射・影で分けて数え、効いた場所を特定できるようにした。
struct RenderDrawStats : GpuProfiler::DrawWork
{
	std::uint64_t farLodDrawCalls=0;
	std::uint64_t impostorDrawCalls=0,reducedDrawCalls=0;
	std::unordered_map<std::string,std::uint64_t> trianglesByModel;
};
// 本編・反射・影の描画統計の組。レポートと画面表示の材料。
struct RenderSceneStats
{
	RenderDrawStats main, reflection, shadow;
};

// 描画の司令塔。シーン評価そのものは持たず、渡されたフレームをどう描くかだけ決める。
class Renderer final
{
public:
	// windowは借り物で所有しない。width／heightは初期の描画サイズ。
	// 生成順はデバイス→ターゲット→パイプライン。失敗時は例外で知らせる前提。
	// 破棄前にGPU完了を待ち、所有するComPtrと各担当を逆順に解放する。
	Renderer(HWND window, UINT width, UINT height, bool showCinematicMenu, bool titlePresentation, bool displayPacing,
		QualityPreset quality);
	~Renderer();

	Renderer(const Renderer&) = delete;
	Renderer& operator=(const Renderer&) = delete;

// 入口はここだけ。影→反射→本編→水→空/雲→ポストの順序はRender側で固定する。
	void Render(const SequenceFrame& frame, const CameraState* freeCamera = nullptr);
	// layoutは参照だけ保持する。Rendererより長く生きている必要がある。
	void SetSceneLayout(const SceneLayout& layout) { m_sceneLayout = &layout; }
	void SetTitlePresentation(bool enabled) { m_titlePresentation = enabled; }
	// frame時点の配置を、編集・表示側が使う形で返す。所有権は呼び出し側へ移る。
	std::vector<SceneLayoutObject> MapObjects(const SequenceFrame& frame) const;
// リサイズとキャプチャはGPUが触っている資源を差し替える。安全側に倒して待ってから行う。
	void Resize(UINT width, UINT height);
	// 現在の絵をPNGへ書き出す。filePathは書き込み可能なパス前提。
	void CaptureFrameToPng(const wchar_t* filePath);
	// 生のRGBAをoutputへ流す。ストリームの寿命と失敗確認は呼び出し側。
	void CaptureFrameToRgba(std::ostream& output);
	bool HasCinematicMenu() const { return m_cinematicMenuAvailable; }
	float RenderAspect() const { return static_cast<float>(m_width) / m_height; }
	void SetDebugView(bool enabled) { m_debugView = enabled; }
	void SetLightMask(UINT mask) { m_lightMask = mask; }
// ここから下の切り替えは、見た目の問題か速度の問題かを切り分けるためのスイッチ。
// 全部切れるようにしておくと、重い・おかしいの原因を1つずつ潰せる。
	// 画質を切り替える。資源の作り直しを伴うので、描画の合間に呼ぶ。
	void SetQuality(QualityPreset preset);
	void SetShadowsEnabled(bool enabled) { m_shadowsEnabled = enabled; }
	void SetShadowDemo(bool enabled)
	{
		if (m_shadowDemo != enabled) m_historyValid = false;
		m_shadowDemo = enabled;
	}
	void SetBloomEnabled(bool enabled) { m_bloomEnabled = enabled; }
	void SetDofEnabled(bool enabled) { m_dofEnabled = enabled; }
	void SetMotionBlurEnabled(bool enabled) { m_motionEnabled = enabled; }
	void SetReflectionEnabled(bool enabled) { m_reflectionEnabled = enabled; }
	void SetParticlesEnabled(bool enabled) { m_particlesEnabled = enabled; }
	void SetIceTrailEnabled(bool enabled) { m_iceTrailEnabled = enabled; }
	void SetFogEnabled(bool enabled) { m_fogEnabled = enabled; }
	void SetTransitionEnabled(bool enabled) { m_transitionEnabled = enabled; }
	void SetAssetDemo(bool enabled) { m_assetDemo = enabled; m_historyValid = false; }
	void SetIblEnabled(bool enabled) { m_iblEnabled = enabled; }
	void SetContactAoEnabled(bool enabled) { m_contactAoEnabled=enabled; }
// 水は反射・屈折・デバッグ表示を別々に切れる。川がおかしい時に層を分けて見たいため。
	void SetWaterEnabled(bool enabled) { m_waterEnabled=enabled; }
	void SetWaterRefractionEnabled(bool enabled) { m_waterRefractionEnabled=enabled; }
	void SetWaterDebugView(UINT view) { m_waterDebugView=view; }

	void SetWaterClockOverride(float seconds) { m_waterClockOverride=seconds; }
	void SetWaterFlowSpeed(float metresPerSecond) { m_waterFlowSpeed=metresPerSecond; }
// 木は本数が多く、遠くでも同じモデルだと頂点処理がそのまま重さになる。
// 距離でモデルを落とすLODを入れた結果、実測で20.17ms→16.66msまで下がった。
// 影側・遠景側も別スイッチにして、効きと見た目の崩れを個別に確かめられる。
	void SetTreeLodEnabled(bool enabled) { m_treeLodEnabled=enabled; }
	void SetTreeShadowLodEnabled(bool enabled) { m_treeShadowLodEnabled=enabled; }
	void SetFarTreeLodEnabled(bool enabled) { m_farTreeLodEnabled=enabled; }
	void SetSceneCullingEnabled(bool enabled) { m_sceneCullingEnabled=enabled; }
	void SetFrontToBackEnabled(bool enabled) { m_frontToBackEnabled=enabled; }
	void SetShadowReceiverCullingEnabled(bool enabled) { m_shadowReceiverCullingEnabled=enabled; }
	void SetPostDemo(bool enabled)
	{
		if (m_postDemo != enabled) m_historyValid = false;
		m_postDemo = enabled;
	}
// プロファイラは常時ONにしない。計測自体がフレームを変えてしまうため。
	// GPU側の検証を有効化する。問題の切り分け用で、通常は使わない。
	void ValidateGpu();
	void SetProfilerEnabled(bool enabled) { m_profilerEnabled=enabled; }
	void SetPresentationSync(bool enabled) { m_presentationSync=enabled; }
	void SetPresentInterval(UINT refreshes) { m_presentInterval = refreshes; }
	HANDLE PresentReadyEvent() const { return m_presentReadyEvent.get(); }
	void SetProfileLoopTiming(double cpuUpdateMs, double loopIntervalMs, double titleTime,
		const GpuProfiler::LoopWork& loopWork)
	{
		m_cpuUpdateMs = cpuUpdateMs;
		m_loopIntervalMs = loopIntervalMs;
		m_profileTitleTime = titleTime;
		m_profileLoopWork = loopWork;
	}
	// 計測結果を回収する。drain=trueなら残りも待って集める。
	std::vector<GpuProfiler::Result> CollectProfileResults(bool drain=false);
	// 最新の計測結果。無ければnullptr。次のフレームで無効になり得る。
	const GpuProfiler::Result* LatestProfile() const;
	// GPUの素性と解像度を返す。数字を比べる時の前提として残す。
	RenderProfileDevice ProfileDeviceInfo() const;
	const RenderSceneStats& SceneStatistics() const { return m_sceneStats; }
	// 雲の履歴が使えた／捨てた回数。条件が厳しすぎないか見るため。
	std::array<std::uint64_t,2> CloudHistoryCounts() const;

private:
// ここから下は内部。外に見せるのは上の切り替えと入口だけに絞る。
	std::vector<std::byte> ReadbackFrame();
	static constexpr UINT FrameCount = RenderFrameCount;
	static constexpr UINT SceneSrvCount = 18;  

// 生成順には依存がある。デバイス→ターゲット→パイプラインの順を崩すと参照先が無い。
	void CreateDeviceAndSwapChain(HWND window, UINT width, UINT height, bool displayPacing);
	void CreateRenderTargets();
	void CreateDepthBuffer();
	void CreateGBuffer();
	void CreateReflectionTargets();
	void CreateSceneDescriptorTables();
	void CreateShadowMaps();
	void CreatePipeline();
	void CreateMeshBuffers();
	enum class VertexLayout { Scene, Colored, SharedColor };
    void UploadMeshBuffers(const ProceduralGeometry& geometry,
		Microsoft::WRL::ComPtr<ID3D12Resource>& vertexBuffer,
		Microsoft::WRL::ComPtr<ID3D12Resource>& indexBuffer, VertexLayout layout = VertexLayout::Scene,
		DXGI_FORMAT indexFormat = DXGI_FORMAT_R32_UINT);
	void CreateCheckerTexture();
	void CreateProductionAssets();
	SceneSnapshot BuildProductionForest(const std::unordered_map<unsigned, float>& treeHeights) const;
// 森林は配置が決まってからでないと、どの木をどのLODに寄せるか決められない。
	void ConfigureTreeLods();
	struct ForestShotDistance
	{
		float trunkMetres;
		float boundsMetres;
		bool impostorClearOfCameras;
	};
	using ForestShotDistances = std::unordered_map<std::uint32_t, ForestShotDistance>;
	void BuildForestShotDistances(std::span<const CameraState> cameraSamples, ForestShotDistances& distances,
		bool includeReducedProps) const;
// 同じ木でも本編・影・反射で必要な細かさが違う。選定は1か所に集めて食い違いを防ぐ。
	UINT SelectTreeModel(const SceneObject& object, bool geometryPass, UINT shadowPass, bool reflectionPass,
		const CameraState* freeCamera) const;
	struct TextureUploadBatch;
// テクスチャ転送はまとめて流したい。バッチを渡せる形にして待ちを減らす。
	Microsoft::WRL::ComPtr<ID3D12Resource> UploadAssetTexture(const AssetTexture& texture,
		TextureUploadBatch* batch = nullptr);
	void CreateFrameConstants();
// 待つ場所を散らすと、どこで止まっているか追えなくなる。同期はこの3つに寄せる。
	void SubmitAndWait();
	void WaitForGpu();
	void WaitForFrame(UINT frameIndex);
	struct PreparedScene;
	struct RenderContext;
	struct DrawBindings;
// 影・反射・本編は描く物がほぼ同じで、見え方だけ違う。パスを型で分けて共通処理に流す。
	enum class ScenePass { Shadow, Reflection, Main };
// 記録に入る前に、描くシーン・カメラ・定数を確定させる。記録中は判断を増やさない。
	void PrepareScene(const SequenceFrame& frame, bool technicalDemo, RenderContext& context, PreparedScene& prepared);
	void PrepareView(const SequenceFrame& frame, const PreparedScene& prepared, bool technicalDemo,
		bool cameraModeChanged, RenderContext& context);
	void PrepareReflectionAperture(RenderContext& context);
	void FillFrameConstants(const SequenceFrame& frame, const SceneSnapshot& scene, RenderContext& context);
	D3D12_RESOURCE_BARRIER BeginFrameRecording(ID3D12PipelineState* initialPipeline);
	D3D12_CPU_DESCRIPTOR_HANDLE BackBufferRtv() const;
	DrawBindings BindScenePipelineState();
	GpuProfiler::Scope MeasureGpuPass(std::string_view name);
// 見えない物まで描くと、木の本数分だけ無駄が積み上がる。
// 先に見える物だけ集めて手前から並べ、早期Zで後ろの描画も落とす。
	void PrepareVisibleDraws(DirectX::FXMMATRIX passViewProjection, const RenderContext& context,
		const PreparedScene& prepared, ScenePass pass, UINT shadowPass, RenderDrawStats& statistics);
	bool DrawBoundsReachReceiver(const SceneBounds& bounds, DirectX::FXMMATRIX world,
		const RenderContext& context, ScenePass pass, UINT shadowPass) const;
	void DrawVisibleScenePass(DirectX::FXMMATRIX passViewProjection, const RenderContext& context,
		const PreparedScene& prepared, DrawBindings& bindings, ScenePass pass, UINT shadowPass = UINT_MAX);
// ICEから森林へ切れた瞬間に初回描画が集中すると、そこで引っかかる。
// 白い遷移で画面が覆われている間に、森林のジオメトリだけ先に流しておく。
	void RecordForestCutWarmup(const SequenceFrame& frame, float aspectRatio);
// 影は本編より先。ライティングで読むので、後から描いても間に合わない。
	void RecordShadowPass(const RenderContext& context, const PreparedScene& prepared, DrawBindings& bindings);
	void RecordAtmospherePass(const SequenceFrame& frame, const RenderContext& context, bool reflected,
		D3D12_CPU_DESCRIPTOR_HANDLE output);
	void RecordDeferredView(const SequenceFrame& frame, const RenderContext& context,
		const PreparedScene& prepared, DrawBindings& bindings, bool reflectionPass, bool geometryOnly = false);
// 水は反射結果と本編の色が要る。だから通常の不透明描画より後に置く。
	void RecordWaterPass(const SequenceFrame& frame, const RenderContext& context, const SceneObject& waterObject);
	void RecordCloudPass(const SequenceFrame& frame, const RenderContext& context);
	void RecordParticlePass(const SequenceFrame& frame, const RenderContext& context, bool rainParticles);
	void RecordPostProcessPass(const SequenceFrame& frame, const RenderContext& context,
		D3D12_CPU_DESCRIPTOR_HANDLE output);
// 提出とPresent、計測の締めはここ。記録側はコマンドを積むことだけに集中させる。
	void SubmitFrame(const SequenceFrame& frame, const D3D12_RESOURCE_BARRIER& toRenderTarget,
		std::chrono::steady_clock::time_point recordBegin, double fenceWaitMs);
	void UpdateFrameHistory(const SequenceFrame& frame, DirectX::FXMMATRIX viewProjection,
		const SceneSnapshot* movingScene);

// 資源はComPtrで持つ。終了順を手で管理すると、解放漏れより二重解放が怖い。
	Microsoft::WRL::ComPtr<ID3D12Device> m_device;
	Microsoft::WRL::ComPtr<ID3D12CommandQueue> m_commandQueue;
	Microsoft::WRL::ComPtr<IDXGISwapChain3> m_swapChain;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_rtvHeap;
	Microsoft::WRL::ComPtr<ID3D12RootSignature> m_rootSignature;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_pipelineState;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_treeStaticPipeline, m_opaqueForestPipeline;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_foliagePipeline, m_treePackedPipeline, m_treePackedStaticPipeline, m_treePackedShadowPipeline;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_treeImpostorPipeline, m_levelImpostorPipeline, m_treeImpostorShadowPipeline;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_lightingPipeline;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_shadowPipeline;
	Microsoft::WRL::ComPtr<ID3D12PipelineState> m_treeOpaqueShadowPipeline;
	// 太陽・スポット・点光源の影が、全画素で深度1に初期化済みかを記録する。
	std::array<bool, 3> m_emptyShadowMaps{};
	Microsoft::WRL::ComPtr<ID3D12Resource> m_directionalShadow;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_spotShadow;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_pointShadow;
	std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 4> m_gBuffer;
	Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> m_commandList;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_vertexBuffer;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_indexBuffer;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_forestVertexBuffer;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_forestIndexBuffer;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_texture;
// モデルとマテリアルは対応がずれるのが一番厄介。頂点・索引・材質番号を束ねて持つ。
	struct ProductionModel
	{
		AssetMesh mesh;
		Microsoft::WRL::ComPtr<ID3D12Resource> vertices, indices;
		DXGI_FORMAT indexFormat = DXGI_FORMAT_R32_UINT;
		std::vector<UINT> materials;
		VertexLayout layout = VertexLayout::Scene;
	};
	struct ProductionMaterial
	{
		AssetMaterial material;
		std::array<Microsoft::WRL::ComPtr<ID3D12Resource>,3> textures;
	};
	std::vector<ProductionModel> m_productionModels;
	std::vector<ProductionMaterial> m_productionMaterials;
	SceneSnapshot m_productionForest;
	// 借りた参照。所有しないので、配置側が先に消えないことが前提。
	const SceneLayout* m_sceneLayout = nullptr;
	SceneSnapshot m_editedForest;
	std::uint64_t m_layoutRevision = 0;
	std::unordered_set<std::uint32_t> m_movedForestRanges;
// 元モデル番号からLOD先を引く表。毎フレーム名前で探すと、その探索自体が無駄になる。
	std::unordered_map<UINT,UINT> m_treeCoarseModels;
	std::unordered_map<UINT,UINT> m_treeCachedModels;
	std::unordered_map<UINT,UINT> m_treeFarModels;
	std::unordered_map<UINT,UINT> m_treeImpostorModels;
	std::unordered_map<UINT,UINT> m_forestReducedModels;
	ForestShotDistances m_filmForestDistances;
	ForestShotDistances m_titleForestDistances;
	bool m_treeLodEnabled=true,m_treeShadowLodEnabled=true;
	bool m_farTreeLodEnabled=true;
	bool m_sceneCullingEnabled=true,m_frontToBackEnabled=true;
	bool m_shadowReceiverCullingEnabled=true;
	RenderSceneStats m_sceneStats;
	bool m_assetDemo=false;
	bool m_iblEnabled=true;
	bool m_contactAoEnabled=true;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_environment, m_brdf, m_waterNormal;
	std::vector<DirectX::XMFLOAT2> m_waterOutline;
	std::vector<DirectX::XMFLOAT4> m_reflectionAperture;
	std::array<DirectX::XMFLOAT4,9> m_environmentSh{};
	Microsoft::WRL::ComPtr<ID3D12Resource> m_depthBuffer;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_reflectionColor;
	Microsoft::WRL::ComPtr<ID3D12Resource> m_reflectionDepth;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_srvHeap;
	Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> m_dsvHeap;
	Microsoft::WRL::ComPtr<ID3D12Fence> m_fence;
	std::array<Microsoft::WRL::ComPtr<ID3D12CommandAllocator>, FrameCount> m_commandAllocators;
	std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, FrameCount> m_renderTargets;
	std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, FrameCount> m_frameConstants;
	std::array<void*, FrameCount> m_mappedFrameConstants{};
	std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, FrameCount> m_trailBuffers;
	std::array<void*, FrameCount> m_mappedTrailBuffers{};
	Camera m_camera;
	std::array<UINT64, FrameCount> m_frameFenceValues{};
	UINT64 m_nextFenceValue = 1;

	D3D12_CPU_DESCRIPTOR_HANDLE m_rtvStart{};
	D3D12_CPU_DESCRIPTOR_HANDLE m_dsvHandle{};
	UINT m_rtvDescriptorSize = 0;
	UINT m_frameIndex = 0;
	UINT m_lastRenderedIndex = FrameCount;
	UINT m_indexCount = 0;
	UINT m_vertexCount = 0;
	UINT m_forestVertexCount = 0;
	UINT m_forestIndexCount = 0;
	std::array<MeshRange, static_cast<std::size_t>(PrimitiveMesh::Count)> m_meshes{};
	std::array<MeshRange, static_cast<std::size_t>(PrimitiveMesh::Count)> m_forestMeshes{};
	UINT m_width = 0;
	UINT m_height = 0;
	struct EventCloser
	{
		void operator()(HANDLE event) const noexcept { CloseHandle(event); }
	};
	std::unique_ptr<void, EventCloser> m_fenceEvent;
	std::unique_ptr<void, EventCloser> m_presentReadyEvent;
	UINT m_swapChainFlags = 0;
	UINT m_presentInterval = 1;

// 可視判定の結果は小さく持つ。描画時に必要な番号と深度だけあれば足りる。
	// objectはシーン側への借りたポインタ。描画の間だけ有効で、保持しない。
	struct VisibleDraw
	{
		const SceneObject* object;
		UINT modelIndex;
		UINT rangeIndex;
		float nearestDepth;
		bool cutout;
		bool impostor;
	};
	std::vector<VisibleDraw> m_visibleDraws;
	bool m_debugView = false;
	UINT m_lightMask = 7;
	QualityPreset m_quality = QualityPreset::Preview;
	bool m_shadowsEnabled = true;
	bool m_shadowDemo = false;
// 空・雲・水・ポストは担当を分けた。Rendererは順序と受け渡しだけ見る。
	// 各担当はunique_ptrで所有する。生成は資源が揃ってから、破棄はGPU完了後。
	std::unique_ptr<PostProcess> m_postProcess;
	bool m_cinematicMenuAvailable = false;
	std::unique_ptr<GpuParticles> m_gpuParticles;
	std::unique_ptr<Atmosphere> m_atmosphere;
	std::unique_ptr<VolumetricCloud> m_cloud;
	std::unique_ptr<WaterRenderer> m_water;
	std::unique_ptr<GpuProfiler> m_profiler;
	Microsoft::WRL::ComPtr<IDXGIAdapter3> m_profileAdapter;
	std::string m_adapterName, m_adapterLuid;
	UINT m_adapterVendorId=0,m_adapterDeviceId=0;
	bool m_adapterSoftware=false;
	bool m_profilerEnabled=false,m_presentationSync=true;
	std::uint64_t m_profileFrameNumber=0;
	double m_cpuUpdateMs=0,m_loopIntervalMs=0;
	double m_profileTitleTime = -1.0;
	GpuProfiler::LoopWork m_profileLoopWork;
	bool m_waterEnabled=true;
	bool m_waterRefractionEnabled=true;
	UINT m_waterDebugView=0;
	UINT m_waterObstacleMask=0;
	float m_waterClockOverride=-1.0f;
	bool m_titlePresentation = false;
	float m_waterFlowSpeed=WaterMaterial::FlowSpeed;
	bool m_fogEnabled = true;
	bool m_transitionEnabled = true;
	bool m_bloomEnabled = true;
	bool m_dofEnabled = true;
	bool m_motionEnabled = true;
	bool m_reflectionEnabled = true;
	bool m_particlesEnabled = true;
	bool m_iceTrailEnabled = true;
	bool m_postDemo = false;
// 前フレームを使う処理は、カットを跨ぐと残像になる。使ってよい条件をここで一括管理する。
	bool m_historyValid = false;
	float m_previousElapsed = 0.0f;
	CinematicStage m_previousStage = CinematicStage::Title;
	std::uint64_t m_previousHistoryRevision = 0;
	bool m_previousFreeCamera = false;
	DirectX::XMFLOAT4X4 m_previousViewProjection{};
	std::unordered_map<std::uint32_t, DirectX::XMFLOAT4X4> m_previousObjectWorlds;
};

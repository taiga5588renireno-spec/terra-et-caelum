// ============================================================
// ファイル: RendererFrameContext.h
// 1フレームの描画で共有する値の置き場。パス同士で引数を増やさないための束。
// 所有は持たない。指す先はRenderer側の資源で、フレームの記録が終わるまで生きている前提。
// ============================================================
#pragma once

#include "RendererResources.h"
#include "SceneVisibility.h"
#include "AtmosphericWeather.h"
#include "LightningEvents.h"



// 1フレーム分の確定値。カメラ・行列・影の範囲・天気・描画先をパスへ渡す束。
// freeCameraとconstants、reflectionConstantsは借り物で、記録が終わるまで指す先が生きている前提。
// constantsはMap済み定数バッファの中を指す。ここへ書いた値はそのままGPUへ渡る。
// hdrRtvは記述子の値の写しで、資源そのものの所有はRenderer側。
struct Renderer::RenderContext
{
	const CameraState* freeCamera = nullptr;
	CameraState cameraState;
	float aspectRatio, fovRadians;
	XMMATRIX view, projection, viewProjection, previousViewProjection, cameraWorld, reflectionViewProjection, mirror;
	XMVECTOR directional;
	FrameConstants* constants;
	FrameConstants* reflectionConstants;
	std::array<XMMATRIX, ShadowPassCount> shadowViewProjection;
	std::array<SceneVisibility::DirectionalReceiverVolume, CascadeCount> mainReceiverVolumes, reflectedReceiverVolumes;
	std::array<float, CascadeCount> receiverMargins;
	ShadowQuality shadowQuality;
	AtmosphericWeather::State weather;
	LightningEvents::State lightning;
	D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv;
	float reflectionHeight;
	UINT reflectionWidth, reflectionHeightPixels;
	D3D12_RECT reflectionColorRect, reflectionGeometryRect;
	bool forestScene, cloudScene, useProductionForest;
	bool drawWater, renderReflection, useHistory, cullShadowReceivers;
};

// 描くシーンの確定結果。localSceneが実体を持つ場合と、外のシーンを指す場合がある。
// activeSceneとwaterObjectは借り物で、フレームの記録中だけ有効。
struct Renderer::PreparedScene
{

	SceneSnapshot localScene;
	const SceneSnapshot* activeScene = nullptr;
	const SceneObject* waterObject = nullptr;
	ProceduralGeometry trail;
	UINT iceModelIndex = 0;
};

// シーン描画で共通の結び付け。アドレスと記述子の値だけを持ち、資源は所有しない。
// nextDrawSlotはドロー定数の書き込み位置で、記録の途中で進む。使い回さない前提。
struct Renderer::DrawBindings
{
	D3D12_GPU_VIRTUAL_ADDRESS frameAddress;
	D3D12_GPU_DESCRIPTOR_HANDLE firstTable;
	UINT srvStride;
	D3D12_VERTEX_BUFFER_VIEW vertexView;
	D3D12_INDEX_BUFFER_VIEW indexView;

	UINT nextDrawSlot = 0;
};

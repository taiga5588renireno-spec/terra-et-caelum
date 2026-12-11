#pragma once

#include "RendererResources.h"
#include "SceneVisibility.h"
#include "AtmosphericWeather.h"
#include "LightningEvents.h"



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

struct Renderer::PreparedScene
{

	SceneSnapshot localScene;
	const SceneSnapshot* activeScene = nullptr;
	const SceneObject* waterObject = nullptr;
	ProceduralGeometry trail;
	UINT iceModelIndex = 0;
};

struct Renderer::DrawBindings
{
	D3D12_GPU_VIRTUAL_ADDRESS frameAddress;
	D3D12_GPU_DESCRIPTOR_HANDLE firstTable;
	UINT srvStride;
	D3D12_VERTEX_BUFFER_VIEW vertexView;
	D3D12_INDEX_BUFFER_VIEW indexView;

	UINT nextDrawSlot = 0;
};

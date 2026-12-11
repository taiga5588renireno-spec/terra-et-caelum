#pragma once

#include "Timeline.h"
#include <DirectXMath.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

enum class PrimitiveMesh : std::uint32_t { Box, Plane, Sphere, Capsule, IceTrail, ForestBatch, Imported, Count };

enum class SurfaceKind : std::uint32_t { Solid, Checker, Ice, Emissive, IceTrail, ForestLeaf, ScannedIce = 9 };

struct SceneVertex
{
	DirectX::XMFLOAT3 position;
	DirectX::XMFLOAT3 normal;
	DirectX::XMFLOAT2 uv;
	DirectX::XMFLOAT4 material;
	DirectX::XMFLOAT4 baseColor;  
};

struct MeshRange
{
	std::uint32_t firstIndex = 0;
	std::uint32_t indexCount = 0;
};

struct ProceduralGeometry
{
	std::vector<SceneVertex> vertices;
	std::vector<std::uint32_t> indices;
	std::array<MeshRange, static_cast<std::size_t>(PrimitiveMesh::Count)> meshes;
};

struct SceneMaterial
{
	DirectX::XMFLOAT4 baseColor{1, 1, 1, 1};  
	DirectX::XMFLOAT4 pbr{0.7f, 0, 1, 0};    
	SurfaceKind surface = SurfaceKind::Solid;
	DirectX::XMFLOAT2 uvScale{1, 1};
	bool useVertexMaterial = false;
};

struct SceneObject
{
	std::uint32_t stableId = 0;
	PrimitiveMesh mesh = PrimitiveMesh::Box;
	DirectX::XMFLOAT4X4 world{};
	SceneMaterial material;
	bool castsShadow = true;
	bool appearsInReflection = true;
	std::uint32_t assetMesh = 0;
	std::uint32_t assetRange = 0;
};

struct SceneBounds
{
	DirectX::XMFLOAT3 minimum{-1, -1, -1};
	DirectX::XMFLOAT3 maximum{1, 1, 1};
};

struct SceneSnapshot
{
	std::vector<SceneObject> objects;
	SceneBounds casterBounds;
	bool iceScene = false;
	bool overrideLocalLights = false;
	PointLight pointLight;
	SpotLight spotLight;
};


#include "IcePerformanceData.h"
inline constexpr std::uint32_t IceTrailSamplesPerSecond = 60;
inline constexpr float IceTrailLifetime = 18.0f;
inline constexpr float IceContactHeight = 0.003f;
inline constexpr float IceTrailHalfWidth = 0.015f;  
inline constexpr std::uint32_t MaxIceTrailSegments = 1081;
inline constexpr std::uint32_t MaxIceTrailVertices = MaxIceTrailSegments * 2 * 4;
inline constexpr std::uint32_t MaxIceTrailIndices = MaxIceTrailSegments * 2 * 6;


struct IceContactPose
{
	DirectX::XMFLOAT3 position;
	DirectX::XMFLOAT3 forward;
	std::array<DirectX::XMFLOAT3, 2> bladeContacts;
	DirectX::XMFLOAT3 velocity;
};

ProceduralGeometry BuildProceduralGeometry();
ProceduralGeometry BuildIceTrail(float localTime);

ProceduralGeometry BuildForestGeometry();
SceneBounds ForestSceneBounds();
IceContactPose EvaluateIceContacts(float localTime);
bool IceBladeTouches(float localTime, std::size_t blade);
float IceContactPressure(float localTime, std::size_t blade);
SceneSnapshot EvaluateScene(CinematicStage stage, float localTime, bool technicalDemo = false);
CameraState EvaluateIceCamera(float localTime);
CameraState EvaluateForestCamera(float localTime);
CameraState EvaluateTitleForestCamera(float progress);
CameraState EvaluateCloudCamera(float localTime);
CameraState EvaluateStormCamera(float localTime);
CameraState EvaluateAfterStormCamera(float localTime);

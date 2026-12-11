// ============================================================
// ファイル: CinematicScene.h
// 場面の中身を、時刻から組み立てるための型と入口。
// 描画側はここで作った形を受け取るだけにして、場面の決めごとはこちらに寄せる。
// ============================================================
#pragma once

#include "Timeline.h"
#include <DirectXMath.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

// 形の種類。Countは種類の数で、meshes配列の大きさに使う。
// 種類を足すときはCountより前へ入れること。
enum class PrimitiveMesh : std::uint32_t { Box, Plane, Sphere, Capsule, IceTrail, ForestBatch, Imported, Count };

// 見た目の分け方。番号は描画側の分岐と対応するので、既存の番号は変えない。
// ScannedIceが9なのもそのためで、空き番号には意味がある。
enum class SurfaceKind : std::uint32_t { Solid, Checker, Ice, Emissive, IceTrail, ForestLeaf, ScannedIce = 9 };

// 頂点1つ分。materialとbaseColorは、頂点ごとに色や質感を変えたい所で使う。
struct SceneVertex
{
	DirectX::XMFLOAT3 position;
	DirectX::XMFLOAT3 normal;
	DirectX::XMFLOAT2 uv;
	DirectX::XMFLOAT4 material;
	DirectX::XMFLOAT4 baseColor;  
};

// 1つの形がindicesのどこから何個分か。firstIndexからindexCount個を読む。
struct MeshRange
{
	std::uint32_t firstIndex = 0;
	std::uint32_t indexCount = 0;
};

// 形の実体。vertices / indicesを持ち、meshesが種類ごとの範囲を指す。
// 値で渡して、受け取った側が持つ。
struct ProceduralGeometry
{
	std::vector<SceneVertex> vertices;
	std::vector<std::uint32_t> indices;
	std::array<MeshRange, static_cast<std::size_t>(PrimitiveMesh::Count)> meshes;
};

// 質感の設定。useVertexMaterialが真のときは頂点側の色や質感を優先する。
struct SceneMaterial
{
	DirectX::XMFLOAT4 baseColor{1, 1, 1, 1};  
	DirectX::XMFLOAT4 pbr{0.7f, 0, 1, 0};    
	SurfaceKind surface = SurfaceKind::Solid;
	DirectX::XMFLOAT2 uvScale{1, 1};
	bool useVertexMaterial = false;
};

// 置かれた物1つ。stableIdは編集や対応付けで使う、変わらない番号。
// assetMesh / assetRangeは、取り込んだモデルのどれかを示す。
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

// 影を落とす範囲の目安。minimum / maximumはワールド座標で単位はメートル。
struct SceneBounds
{
	DirectX::XMFLOAT3 minimum{-1, -1, -1};
	DirectX::XMFLOAT3 maximum{1, 1, 1};
};

// その時刻の場面一式。objectsを持ち、描画側はこれを読んで描く。
// overrideLocalLightsが真のときだけ、中のライトを使う。
struct SceneSnapshot
{
	std::vector<SceneObject> objects;
	SceneBounds casterBounds;
	bool iceScene = false;
	bool overrideLocalLights = false;
	PointLight pointLight;
	SpotLight spotLight;
};


// 氷の跡の決めごと。寿命18秒は場面の長さと同じで、跡は場面の間だけ残る。
// 上限は1場面分をまかなえる数で、跡の入れ物はこれで先に確保する。
#include "IcePerformanceData.h"
inline constexpr std::uint32_t IceTrailSamplesPerSecond = 60;
inline constexpr float IceTrailLifetime = 18.0f;
inline constexpr float IceContactHeight = 0.003f;
inline constexpr float IceTrailHalfWidth = 0.015f;  
inline constexpr std::uint32_t MaxIceTrailSegments = 1081;
inline constexpr std::uint32_t MaxIceTrailVertices = MaxIceTrailSegments * 2 * 4;
inline constexpr std::uint32_t MaxIceTrailIndices = MaxIceTrailSegments * 2 * 6;


// その時刻の刃の位置と進む向き。bladeContactsは左右の刃（0と1）。
// 位置と速度の単位はメートルとメートル毎秒。
struct IceContactPose
{
	DirectX::XMFLOAT3 position;
	DirectX::XMFLOAT3 forward;
	std::array<DirectX::XMFLOAT3, 2> bladeContacts;
	DirectX::XMFLOAT3 velocity;
};

// 形を作る入口。戻り値は値渡しで、呼んだ側が持つ。
// Evaluate〜はlocalTime（場面が始まってからの秒）からその時刻の姿を出す。
// 同じ時刻なら同じ結果になる。再生を止めても姿勢がぶれないようにしたい。
// technicalDemoは光と影を見るための市松の画面。通常再生では付けない。
// EvaluateTitleForestCameraだけは進み具合（0〜1）で受ける。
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

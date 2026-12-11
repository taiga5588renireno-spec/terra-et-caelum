// ============================================================
// ファイル: ProductionAssets.h
// 制作素材のメッシュを読み込み、描画側が使いやすい形に整える入口。
// 素材の都合はここで吸収し、Rendererには頂点・マテリアル・範囲だけ渡す。
// ============================================================
#pragma once

#include "CinematicScene.h"
#include <filesystem>
#include <string>
#include <vector>

// マテリアル1つ分。texturesは役割順のパスで、実体はまだ読み込んでいない。
struct AssetMaterial
{
    DirectX::XMFLOAT4 baseColor{1, 1, 1, 1};
    DirectX::XMFLOAT4 pbr{.8f, 0, 1, 0};
    bool cutout = false;
    float alphaCutoff = .45f;
    std::array<std::filesystem::path, 3> textures;  
};
// 描画範囲の小分け。カリングの単位を細かくするための塊。
struct AssetChunk
{
    MeshRange geometry;
    SceneBounds bounds;
};
// 同じマテリアルで描ける範囲。materialはAssetMesh::materialsへの番号。
struct AssetRange
{
    MeshRange geometry;
    std::uint32_t material = 0;


    SceneBounds bounds;

    std::vector<AssetChunk> chunks;
};
// 読み込み結果。頂点・索引・マテリアル・範囲を値で所有し、呼び出し側へ移る。
// boundsとboundingSphereRadiusはカリングとLOD判定の材料。
struct AssetMesh
{
    std::string name;
    std::vector<SceneVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::vector<AssetMaterial> materials;
    std::vector<AssetRange> ranges;
    SceneBounds bounds;
    float boundingSphereRadius = 0;  
};



// pathの素材を読み、描画側の形にして返す。読めない場合は失敗が分かる形で返す前提。
AssetMesh LoadProductionMesh(const std::filesystem::path &path);
// 素材フォルダの場所。実行場所に依らず同じ素材を指すため。
std::filesystem::path ProductionAssetFolder();
// 素材読み込みの自己診断。終了コード（0が成功）を返す。
int RunProductionAssetSelfTest();

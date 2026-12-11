#pragma once

#include "CinematicScene.h"
#include <filesystem>
#include <string>
#include <vector>

struct AssetMaterial
{
    DirectX::XMFLOAT4 baseColor{1, 1, 1, 1};
    DirectX::XMFLOAT4 pbr{.8f, 0, 1, 0};
    bool cutout = false;
    float alphaCutoff = .45f;
    std::array<std::filesystem::path, 3> textures;  
};
struct AssetChunk
{
    MeshRange geometry;
    SceneBounds bounds;
};
struct AssetRange
{
    MeshRange geometry;
    std::uint32_t material = 0;


    SceneBounds bounds;

    std::vector<AssetChunk> chunks;
};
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



AssetMesh LoadProductionMesh(const std::filesystem::path &path);
std::filesystem::path ProductionAssetFolder();
int RunProductionAssetSelfTest();

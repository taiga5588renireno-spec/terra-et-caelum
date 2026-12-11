#pragma once
#include <cstdint>
#include <d3d12.h>
#include <filesystem>
#include <vector>

struct TextureMip
{
    UINT width = 0, height = 0;
    std::vector<std::uint8_t> pixels;
};
struct AssetTexture
{
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    std::vector<TextureMip> mips;
};
enum class TextureRole
{
    Albedo,
    Normal,
    Orm,
    Ui
};


AssetTexture LoadAssetTexture(const std::filesystem::path &path, TextureRole role, float cutoff = 0);

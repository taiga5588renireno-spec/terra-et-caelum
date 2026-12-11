// ============================================================
// ファイル: AssetTexture.h
// 画像ファイルを、GPUへ載せる前のCPU側データとして読み込む入口。
// 役割ごとに色空間や圧縮の扱いを変えたいので、用途も一緒に渡す。
// ============================================================
#pragma once
#include <cstdint>
#include <d3d12.h>
#include <filesystem>
#include <vector>

// 1段分のミップ。pixelsはこの構造体が所有するCPU側の生データで、
// GPUへ転送し終わるまでAssetTextureごと生きている必要がある。
struct TextureMip
{
    UINT width = 0, height = 0;
    std::vector<std::uint8_t> pixels;
};
// 読み込み結果。mips[0]が最大で、以降は半分ずつ小さくなる想定。
// formatは転送先の形式。所有権は値として呼び出し側へ移る。
struct AssetTexture
{
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    std::vector<TextureMip> mips;
};
// 用途。Albedoは色、Normalは法線、Ormは粗さ等の詰め込み、Uiは画面用。
// 役割で色空間の解釈が変わるので、読み込み時に必ず指定する。
enum class TextureRole
{
    Albedo,
    Normal,
    Orm,
    Ui
};


// pathの画像を読み、roleに合う形式とミップ列にして返す。
// cutoffはアルファ切り抜きのしきい値（0なら切り抜きなし）。
// 読めない場合は失敗が分かる形で返る前提で、呼び出し側が結果を確認する。
AssetTexture LoadAssetTexture(const std::filesystem::path &path, TextureRole role, float cutoff = 0);

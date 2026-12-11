// ============================================================
// ファイル: WaterMaterialData.h
// 川の水の見た目を決める数値。屈折と反射で水らしく見せつつ、流れが目で追えるようにしたい。
// タイトルは川辺を長く見せるので、本編とは別に流れの強さを弱めてある。
// 単位はメートルと割合。SurfaceHeightは水面の高さ、NormalTileMetresは法線の模様1枚分の大きさ。
// Absorption / ScatteringはRGBの順。Titleはタイトル用に流れと泡だけ弱めた差分。
// NormalTextureFileは素材フォルダ内のファイル名。
// SourceSha256は元の設定の照合用で、描画では使わない。
// ============================================================


#pragma once
#include <array>

namespace WaterMaterial
{
    inline constexpr float SurfaceHeight = -0.16f;
    inline constexpr float Ior = 1.333f;
    inline constexpr float Roughness = 0.08f;
    inline constexpr float FlowSpeed = 0.55f;
    inline constexpr float NormalTileMetres = 2.56f;
    inline constexpr float NormalStrength = 1.6f;
    inline constexpr float SecondaryScale = 2.73f;
    inline constexpr float SecondaryStrength = 0.32f;
    inline constexpr float SecondaryFlowRatio = 1.13f;
    inline constexpr float ReflectionDistortionMetres = 0.38f;
    inline constexpr float FoamStrength = 0.05f;
    inline constexpr float F0 = 0.0203731878f;
    inline constexpr std::array<float, 3> Absorption{0.9f, 0.25f, 0.12f};
    inline constexpr std::array<float, 3> Scattering{0.025f, 0.06f, 0.07f};
    inline constexpr std::array<float, 2> SecondaryOffset{0.37f, 0.61f};
    inline constexpr char NormalTextureFile[] = "river_water_normal.png";

    namespace Title
    {
        inline constexpr float LoopSeconds = 90.0f;
        inline constexpr float FlowSpeed = 0.455111111f;
        inline constexpr float SecondaryFlowRatio = 1.14468864f;
        inline constexpr float NormalStrength = 1.3f;
        inline constexpr float FoamStrength = 0.0f;
    }
    inline constexpr char SourceSha256[] = "0d28c5910fd2bfba07cd11ce54ea19748392104a4d170cde10bed9b8a905843a";
}

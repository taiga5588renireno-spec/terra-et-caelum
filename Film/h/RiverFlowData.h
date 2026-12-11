// ============================================================
// ファイル: RiverFlowData.h
// 川の流れが岩を避けるための表。岩の場所と、避け方・尾の引き方の強さを持つ。
// 岩の周りで流れが曲がって、後ろに尾を引くことで、川の流れが目で追えるようにしたい。
// Obstaclesは岩ごとに{川の中心からの横ずれ, 流れ方向の位置, 横の半径, 縦の半径}で、単位はメートル。
// シェーダーはこの楕円で流れを曲げる。SourceMeshNames / SourcePlacementIdsは同じ添字で対応し、
// どの岩の配置かを示す。岩が読み込めていない、または配置を動かしたときは、その岩の流れは止める。
// Cutoffは半径で割った距離の2乗で、内側から外側へ弱まる。
// Wakeは岩の後ろの尾の長さ（縦の半径の何倍か）と広がり方。
// SourceSha256は元の表の照合用で、描画では使わない。
// ============================================================

#pragma once
#include <array>

namespace RiverFlow
{
    inline constexpr unsigned ObstacleCount = 4u;
    inline constexpr unsigned MaxObstacles = 4u;
    inline constexpr std::array<std::array<float, 4>, MaxObstacles> Obstacles{{
        {{-0.841795191f, 3.74589082f, 0.858074485f, 0.826458309f}},  
        {{0.0995551075f, 16.9081598f, 0.624827568f, 0.684747019f}},  
        {{-0.578177955f, 21.2725945f, 0.377282501f, 0.72218928f}},  
        {{-0.439443028f, 29.3301101f, 0.369683483f, 0.317733928f}},  
    }};
    inline constexpr std::array<const char*, MaxObstacles> SourceMeshNames{{
        "rock_moss_set_01_rock03",
        "rock_moss_set_01_rock06",
        "rock_moss_set_01_rock01",
        "rock_moss_set_01_rock03",
    }};
    inline constexpr std::array<unsigned, MaxObstacles> SourcePlacementIds{{
        125536u,
        126112u,
        124896u,
        127072u,
    }};
    inline constexpr float Strength = 0.85f;
    inline constexpr float CutoffInnerSquared = 2.25f;
    inline constexpr float CutoffOuterSquared = 12.25f;
    inline constexpr float WakeSlopeBoost = 0.35f;
    inline constexpr float WakeFoamStrength = 0.018f;
    inline constexpr float WakeLengthRadii = 4.0f;
    inline constexpr float WakeWidthGrowth = 0.2f;
    inline constexpr char SourceSha256[] = "781c7e63864252530e6533f865a312e2f211e45bc5b55a947eabde0df4b13266";
}

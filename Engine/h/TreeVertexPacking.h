#pragma once

#include "CinematicScene.h"
#include "ProductionAssets.h"

#include <cstddef>
#include <type_traits>

// GPUへ送る木の頂点。48バイト固定で、シェーダ側の入力レイアウトと一致させる。
// 下のstatic_assertが並びとサイズを保証する。変えたらシェーダ側も合わせる。
struct PackedTreeVertex
{
    DirectX::XMFLOAT3 position;
    DirectX::XMFLOAT3 normal;
    DirectX::XMFLOAT2 uv;
    DirectX::XMFLOAT4 baseColor;
};

static_assert(std::is_standard_layout_v<PackedTreeVertex>);
static_assert(std::is_trivially_copyable_v<PackedTreeVertex>);
static_assert(sizeof(PackedTreeVertex) == 48);
static_assert(offsetof(PackedTreeVertex, position) == 0);
static_assert(offsetof(PackedTreeVertex, normal) == 12);
static_assert(offsetof(PackedTreeVertex, uv) == 24);
static_assert(offsetof(PackedTreeVertex, baseColor) == 32);

// シーン側の頂点から必要な項目だけ詰める。参照は呼び出し中だけ有効でよい。
inline PackedTreeVertex PackTreeVertex(const SceneVertex &vertex) noexcept
{
    // 頂点ごとの色と揺れの重みをそのまま残す。
    return {vertex.position, vertex.normal, vertex.uv, vertex.baseColor};
}

// 頂点色を材質から復元できる木の頂点。32バイト固定。
struct CompactTreeVertex
{
    DirectX::XMFLOAT3 position;
    DirectX::XMFLOAT3 normal;
    DirectX::XMFLOAT2 uv;
};

static_assert(std::is_standard_layout_v<CompactTreeVertex>);
static_assert(std::is_trivially_copyable_v<CompactTreeVertex>);
static_assert(sizeof(CompactTreeVertex) == 32);
static_assert(offsetof(CompactTreeVertex, position) == 0);
static_assert(offsetof(CompactTreeVertex, normal) == 12);
static_assert(offsetof(CompactTreeVertex, uv) == 24);
// 描画側は両形式で同じ入力レイアウトを使うため、先頭3項目の位置をそろえる。
static_assert(offsetof(CompactTreeVertex, uv) == offsetof(PackedTreeVertex, uv));

// 位置と法線は丸めずに残し、共有できる色だけを別にする。
inline CompactTreeVertex PackCompactTreeVertex(const SceneVertex &vertex) noexcept
{
    // 復元できる頂点色だけを省き、位置・法線・UVの精度は保つ。
    return {vertex.position, vertex.normal, vertex.uv};
}

inline bool CanShareTreeColors(const AssetMesh& mesh)
{
    // 材質番号と索引範囲は検証済み。描画で参照する頂点だけを調べる。
    for (const auto& range : mesh.ranges)
    {
        // アルファに格納した揺れの重みを材質から復元する。
        const float wind = mesh.materials[range.material].cutout ? 1.f : 0.f;
        const std::size_t first = range.geometry.firstIndex;
        const std::size_t end = first + range.geometry.indexCount;

        for (std::size_t i = first; i < end; ++i)
        {
            const auto& color = mesh.vertices[mesh.indices[i]].baseColor;

            // 色むらや揺れの違いを失わないよう、全成分の完全一致を求める。
            if (color.x != 1.f || color.y != 1.f || color.z != 1.f || color.w != wind)
                return false;
        }
    }

    return true;
}

// 共有色は頂点配列の末尾に一組だけ置く。後ろの成分は風で動く割合。
inline constexpr DirectX::XMFLOAT4 SharedTreeColors[] = {
    {1, 1, 1, 0}, // 幹
    {1, 1, 1, 1}  // 葉
};

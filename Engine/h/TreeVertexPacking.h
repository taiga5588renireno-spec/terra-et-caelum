// ============================================================
// ファイル: TreeVertexPacking.h
// 木の頂点を、GPUへ送る固定レイアウトに詰める定義。
// 本数が多いので、並びとサイズを静的に保証して事故を防ぐ。
// ============================================================
#pragma once

#include "CinematicScene.h"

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

    return {vertex.position, vertex.normal, vertex.uv, vertex.baseColor};
}

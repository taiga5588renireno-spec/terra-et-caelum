#pragma once

#include "CinematicScene.h"

#include <cstddef>
#include <type_traits>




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

inline PackedTreeVertex PackTreeVertex(const SceneVertex &vertex) noexcept
{

    return {vertex.position, vertex.normal, vertex.uv, vertex.baseColor};
}

// ============================================================
// ファイル: SceneVisibility.h
// 見えない物を描かないための判定。木が多いので、描く前に落とすことが速度に直結する。
// 迷ったら描く側に倒す。消えてはいけない物が消える方が困る。
// ============================================================
#pragma once

#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <span>

namespace SceneVisibility
{
    // 影を受ける範囲を表す平面の集合。count個だけが有効。値渡しで所有権なし。
    struct DirectionalReceiverVolume
    {

        std::array<DirectX::XMFLOAT4, 20> planes{};
        unsigned count = 0;
    };

    // 影を落とす側でなく、受ける側に届く範囲を作る。不要な影描画を落とすため。
    // 数値が壊れた平面は捨てる。結果が空なら、判定側は描く側に倒れる前提。
    inline DirectionalReceiverVolume BuildDirectionalReceiverVolume(DirectX::FXMMATRIX receiverViewProjection,
        const DirectX::XMFLOAT4& mainNearDepthPlane, const DirectX::XMFLOAT4& mainFarDepthPlane,
        DirectX::FXMVECTOR lightDirection)
    {
        using namespace DirectX;
        DirectionalReceiverVolume result;

        const XMMATRIX columns = XMMatrixTranspose(receiverViewProjection);
        const std::array<XMVECTOR, 8> planes{columns.r[3] + columns.r[0], columns.r[3] - columns.r[0],
            columns.r[3] + columns.r[1], columns.r[3] - columns.r[1], columns.r[2], columns.r[3] - columns.r[2],
            XMLoadFloat4(&mainNearDepthPlane), XMLoadFloat4(&mainFarDepthPlane)};
        struct LightPlane { XMVECTOR normalAndDistance; float raySlope; };
        std::array<LightPlane, planes.size()> entering{}, leaving{};
        unsigned enteringCount = 0, leavingCount = 0;
        constexpr float slopeTolerance = 32.0f * FLT_EPSILON;
        for (const XMVECTOR plane : planes)
        {
            const float length = XMVectorGetX(XMVector3Length(plane));
            if (!std::isfinite(length) || length <= 1.e-8f || !std::isfinite(XMVectorGetW(plane))) continue;
            const XMVECTOR normalized = plane / length;
            const float downstream = XMVectorGetX(XMVector3Dot(normalized, lightDirection));

            if (!std::isfinite(downstream)) continue;
            if (downstream > slopeTolerance) entering[enteringCount++] = {normalized, downstream};
            if (downstream < -slopeTolerance)
            {
                leaving[leavingCount++] = {normalized, downstream};
                XMStoreFloat4(&result.planes[result.count++], normalized);
            }
        }
        for (unsigned i = 0; i < enteringCount; ++i) for (unsigned j = 0; j < leavingCount; ++j)
        {

            const auto& entry = entering[i];
            const auto& exit = leaving[j];
            const XMVECTOR silhouette = entry.normalAndDistance * -exit.raySlope +
                exit.normalAndDistance * entry.raySlope;
            const float length = XMVectorGetX(XMVector3Length(silhouette));
            if (std::isfinite(length) && length > 1.e-6f && std::isfinite(XMVectorGetW(silhouette)))
                XMStoreFloat4(&result.planes[result.count++], silhouette / length);
        }
        return result;
    }

    // 影のフィルタとバイアス分のはみ出し許容。解像度が低いほど大きくなる。
    // 前提が壊れていればFLT_MAXを返し、カリングしない側に倒す。
    inline float DirectionalReceiverMargin(DirectX::FXMMATRIX shadowViewProjection, unsigned resolution)
    {
        using namespace DirectX;
        const XMMATRIX columns = XMMatrixTranspose(shadowViewProjection);
        const float xyScale = std::min(XMVectorGetX(XMVector3Length(columns.r[0])),
            XMVectorGetX(XMVector3Length(columns.r[1])));
        const float depthScale = XMVectorGetX(XMVector3Length(columns.r[2]));
        if (!resolution || !std::isfinite(xyScale) || !std::isfinite(depthScale) || xyScale <= 1.e-8f || depthScale <= 1.e-8f)
            return FLT_MAX;

        const float filterMargin = 8.0f / (static_cast<float>(resolution) * xyScale);
        // 正の深度バイアスは影を受ける点から遮蔽物を遠ざける向きに働く。
        // 光と直交する方向には広がらないので、PCFの範囲と丸め誤差だけを残す。
        return filterMargin + .02f;
    }

    // AABBが平面群の内側に少しでも残るか。trueなら描く候補、falseなら落としてよい。
    // localPaddingは少し膨らませて、際で消える事故を防ぐ。非有限値はtrue（描く）。
    inline bool IntersectsWorldPlanes(const DirectX::XMFLOAT3& minimum,
        const DirectX::XMFLOAT3& maximum, DirectX::FXMMATRIX localToWorld,
        std::span<const DirectX::XMFLOAT4> planes, float worldMargin, float localPadding = .15f)
    {
        using namespace DirectX;
        const XMVECTOR low = XMLoadFloat3(&minimum), high = XMLoadFloat3(&maximum);
        const XMVECTOR center = XMVectorSetW((low + high) * .5f, 1.f);
        const XMVECTOR extent = XMVectorSetW((high - low) * .5f + XMVectorReplicate(localPadding), 0.f);
        const XMMATRIX worldTranspose = XMMatrixTranspose(localToWorld);
        for (const auto& worldPlane : planes)
        {

            const XMVECTOR plane = XMVector4Transform(XMLoadFloat4(&worldPlane), worldTranspose);
            const XMVECTOR absolutePlane = XMVectorAbs(plane);
            const float radius = XMVectorGetX(XMVector4Dot(extent, absolutePlane));
            const float support = XMVectorGetX(XMVector4Dot(center, plane)) + radius;
            const float magnitude = XMVectorGetX(XMVector4Dot(XMVectorAbs(center), absolutePlane)) + radius;
            if (!std::isfinite(support) || !std::isfinite(magnitude) || !std::isfinite(worldMargin)) return true;
            if (support + worldMargin < -8.f * FLT_EPSILON * std::max(1.f, magnitude)) return false;
        }
        return true;
    }

    // 上の判定を影の受光範囲用に包んだもの。
    inline bool IntersectsDirectionalReceiverVolume(const DirectX::XMFLOAT3& minimum,
        const DirectX::XMFLOAT3& maximum, DirectX::FXMMATRIX localToWorld,
        const DirectionalReceiverVolume& volume, float worldMargin)
    {
        return IntersectsWorldPlanes(minimum, maximum, localToWorld,
            {volume.planes.data(), volume.count}, worldMargin);
    }





    // 視錐台の6平面。行列から作り、使い回す。
    using ClipPlanes = std::array<DirectX::XMVECTOR, 6>;

    // localToClipから6平面を取り出す。座標系は行列が決める。
    inline ClipPlanes BuildClipPlanes(DirectX::FXMMATRIX localToClip)
    {

        const auto columns = DirectX::XMMatrixTranspose(localToClip);
        using namespace DirectX;
        return {columns.r[3] + columns.r[0], columns.r[3] - columns.r[0],
            columns.r[3] + columns.r[1], columns.r[3] - columns.r[1], columns.r[2], columns.r[3] - columns.r[2]};
    }

    // AABBが視錐台と交わるか。非有限値はtrue（描く側）に倒す。
    inline bool IntersectsClipVolume(const DirectX::XMFLOAT3& minimum,
        const DirectX::XMFLOAT3& maximum, const ClipPlanes& planes, float localPadding = .15f)
    {
        using namespace DirectX;
        const XMVECTOR low = XMLoadFloat3(&minimum), high = XMLoadFloat3(&maximum);
        const XMVECTOR center = XMVectorSetW((low + high) * .5f, 1.f);
        const XMVECTOR extent = XMVectorSetW((high - low) * .5f + XMVectorReplicate(localPadding), 0.f);
        for (const XMVECTOR plane : planes)
        {
            const XMVECTOR absolutePlane = XMVectorAbs(plane);
            const float radius = XMVectorGetX(XMVector4Dot(extent, absolutePlane));
            const float support = XMVectorGetX(XMVector4Dot(center, plane)) + radius;
            const float magnitude = XMVectorGetX(XMVector4Dot(XMVectorAbs(center), absolutePlane)) + radius;

            if (!std::isfinite(support) || !std::isfinite(magnitude)) return true;
            if (support < -8.f * FLT_EPSILON * std::max(1.f, magnitude)) return false;
        }
        return true;
    }

    inline bool IntersectsClipVolume(const DirectX::XMFLOAT3& minimum,
        const DirectX::XMFLOAT3& maximum, DirectX::FXMMATRIX localToClip, float localPadding = .15f)
    {

        return IntersectsClipVolume(minimum, maximum, BuildClipPlanes(localToClip), localPadding);
    }

    // AABBの最も手前の深度。手前から描く並び替えの材料。壊れた値は-FLT_MAX。
    inline float NearestDepth(const DirectX::XMFLOAT3& minimum,
        const DirectX::XMFLOAT3& maximum, DirectX::FXMMATRIX localToClip)
    {
        using namespace DirectX;
        const XMVECTOR low = XMLoadFloat3(&minimum), high = XMLoadFloat3(&maximum);
        const XMVECTOR center = XMVectorSetW((low + high) * .5f, 1.f);
        const XMVECTOR extent = XMVectorSetW((high - low) * .5f, 0.f);
        const XMVECTOR plane = XMMatrixTranspose(localToClip).r[2];

        const auto centreDepth = XMVector4Dot(center, plane);
        const auto depthRadius = XMVector4Dot(extent, XMVectorAbs(plane));
        const float depth = XMVectorGetX(centreDepth - depthRadius);
        return std::isfinite(depth) ? depth : -FLT_MAX;
    }
}

// ============================================================
// ファイル: LightningEvents.h
// 嵐の雷をいつ、どこで光らせるかの表と、その形の作り方。
// 光と音で同じ表を見ることで、光った場所と雷鳴の遅れが食い違わないようにする。
// 時刻は本編全体の秒、長さはメートル。
// ============================================================
#pragma once

#include "CinematicScene.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>



namespace LightningEvents
{
    // 雷1発分。位置は、その時刻のカメラから前・右・上へ何メートルかで決める。
    // seedが同じなら形も同じになる。thunderVolume / visibleChannelは音量と見える強さの割合。
    // horizontalVioletは横向きの紫の雷にする印。
    struct Event
    {
        std::uint64_t id;
        float time, intensity;
        float forwardMetres, rightMetres, upMetres, heightMetres;
        std::uint32_t seed;
        float thunderVolume;
        float visibleChannel;
        bool horizontalViolet = false;
    };

    // 時刻順に5発。最後の1発だけ画面が白く飛ぶ扱いになるので、順番を変えると演出が変わる。
    inline constexpr std::array<Event, 5> Events{{
        {1400, 55.42f, .82f, 60.0f, 11.0f, 14.0f, 33.0f, 601u, .48f, .48f, true},
        {1401, 56.80f, 1.00f, 63.0f, -19.0f, 9.0f, 24.0f, 817u, 0.60f, .015f},
        {1402, 61.20f, 0.90f, 48.0f, 12.0f, 1.0f, 28.0f, 239u, 0.70f, .75f},
        {1403, 66.40f, 1.05f, 72.0f,  18.0f, 8.0f, 23.0f, 691u, 0.65f, .025f},
        {1404, 71.15f, 1.40f, 32.0f,  5.0f, 1.0f, 30.0f, 431u, 0.85f, 1.0f}
    }};

    inline DirectX::XMVECTOR CameraRotation(const CameraState& camera)
    {

        const auto rotation = DirectX::XMVectorSet(camera.rotation[0], camera.rotation[1],
            camera.rotation[2], camera.rotation[3]);
        return DirectX::XMQuaternionNormalize(rotation);
    }

    // 戻り値: 雷の中心のワールド座標（メートル）。
    // カメラ基準で決めるので、カメラの動きを変えると雷の場所も付いて動く。
    inline DirectX::XMFLOAT3 Position(const Event& event)
    {
        using namespace DirectX;
        const auto camera = EvaluateStormCamera(event.time - 54.0f);
        const XMVECTOR rotation = CameraRotation(camera);
        const XMVECTOR forward = XMVector3Rotate(XMVectorSet(0, 0, 1, 0), rotation);
        const XMVECTOR right = XMVector3Rotate(XMVectorSet(1, 0, 0, 0), rotation);
        XMFLOAT3 result{};

        const auto cameraPosition = XMVectorSet(camera.position[0], camera.position[1], camera.position[2], 1);
        const auto horizontalPosition = cameraPosition + forward * event.forwardMetres + right * event.rightMetres;
        XMStoreFloat3(&result, horizontalPosition + XMVectorSet(0, event.upMetres, 0, 0));
        return result;
    }

    // カメラから雷までの距離（メートル）。雷鳴の遅れと大きさに使う。
    inline float DistanceMetres(const Event& event)
    {
        using namespace DirectX;
        const auto camera = EvaluateStormCamera(event.time - 54.0f);
        const auto position = Position(event);

        const auto cameraPosition = XMVectorSet(camera.position[0], camera.position[1], camera.position[2], 1);
        const auto offset = XMLoadFloat3(&position) - cameraPosition;
        return XMVectorGetX(XMVector3Length(offset));
    }

    inline float Pulse(float age, float start, float rise, float decay)
    {
        if (age <= start) return 0.0f;
        const float time = age - start;

        const float attack = 1.0f - std::exp(-time / rise);
        const float release = std::exp(-time / decay);
        return attack * release;
    }

    // その時刻の雷の状態。eventIndexがEventsの大きさと同じなら、光っている雷はない。
    struct State
    {
        std::size_t eventIndex = Events.size();
        float flash = 0, bolt = 0, whiteBlend = 0;
        DirectX::XMFLOAT3 position{};
    };

    // absoluteTime: 本編全体の秒。光るのは発火から0.65秒だけ。
    // 範囲外やNaNでは、何も光らない状態を返す。
    inline State Evaluate(float absoluteTime)
    {
        State result;
        if (!std::isfinite(absoluteTime)) return result;
        for (std::size_t index = 0; index < Events.size(); ++index)
        {
            const auto& event = Events[index];
            const float age = absoluteTime - event.time;
            if (age <= 0.0f || age >= 0.65f) continue;

            const float envelope = Pulse(age, 0.0f, .004f, .060f)
                + .65f * Pulse(age, .085f, .003f, .050f);
            const float tail = std::max(0.0f, 1.0f - age / .65f);
            result.eventIndex = index;
            result.flash = event.intensity * (envelope + .10f * Pulse(age, 0, .012f, .16f)) * tail;
            result.bolt = event.intensity * envelope * tail * event.visibleChannel;
            if (index + 1 == Events.size())
            {


                const float rise = std::clamp(age / .006f, 0.0f, 1.0f);
                const float release = std::clamp((age - .034f) / .066f, 0.0f, 1.0f);
                result.whiteBlend = rise * (1.0f - release);
            }
            result.position = Position(event);
            break;
        }
        return result;
    }

    // 雷の線1本分。start / endのwは太さと明るさ。
    // Boltは最大MaxSegments本までで、countが実際に使う本数。
    struct Segment
    {
        DirectX::XMFLOAT4 start{};  
        DirectX::XMFLOAT4 end{};    
    };
    inline constexpr std::size_t MaxSegments = 64;
    inline constexpr unsigned TrunkSegments = 28, BranchSegments = 7;
    inline constexpr std::array<unsigned, 3> BranchRoots{5, 12, 21};
    struct Bolt
    {
        std::array<Segment, MaxSegments> segments{};
        unsigned count = 0;
    };

    // centerを中心に、seedから毎回同じ形を作る。状態を持たないので何度呼んでもよい。
    inline Bolt BuildBoltAt(const Event& event, DirectX::XMFLOAT3 center)
    {
        using namespace DirectX;
        Bolt result;

        std::uint32_t seed = event.seed;
        auto random = [&]()
        {
            seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
            return static_cast<float>(seed & 0x00ffffffu) / 16777216.0f - .5f;
        };
        auto append = [&](XMFLOAT3 a, XMFLOAT3 b, float radius, float brightness)
        {
            if (event.horizontalViolet)
            {
                const auto across = [&](XMFLOAT3 p) -> XMFLOAT3 {
                    return {center.x + (center.y - p.y), center.y + (p.x - center.x) * .65f, p.z};
                };
                a = across(a);
                b = across(b);
            }
            if (result.count < MaxSegments)
                result.segments[result.count++] = {{a.x, a.y, a.z, radius}, {b.x, b.y, b.z, brightness}};
        };
        constexpr unsigned SegmentsPerBend = 4;
        std::array<XMFLOAT2, TrunkSegments / SegmentsPerBend + 1> bends{};
        for (auto& bend : bends) bend = {random() * 4.4f, random() * 3.6f};
        std::array<XMFLOAT3, TrunkSegments + 1> trunk{};
        for (unsigned point = 0; point <= TrunkSegments; ++point)
        {
            const float fraction = static_cast<float>(point) / TrunkSegments;
            const unsigned bend = std::min(point / SegmentsPerBend, static_cast<unsigned>(bends.size() - 2));
            const float bendFraction = static_cast<float>(point - bend * SegmentsPerBend) / SegmentsPerBend;

            trunk[point] = {center.x + std::lerp(bends[bend].x, bends[bend + 1].x, bendFraction) + random() * 1.2f,
                center.y + event.heightMetres * (.5f - fraction) + random() * .48f,
                center.z + std::lerp(bends[bend].y, bends[bend + 1].y, bendFraction) + random()};
            if (point) append(trunk[point - 1], trunk[point], .022f * (1.0f - .55f * fraction), 1.0f);
        }
        for (unsigned branch = 0; branch < BranchRoots.size(); ++branch)
        {
            XMFLOAT3 previous = trunk[BranchRoots[branch]];
            const float direction = branch == 1 ? -1.0f : 1.0f;
            for (unsigned piece = 0; piece < BranchSegments; ++piece)
            {
                const float fraction = static_cast<float>(piece + 1) / BranchSegments;
                const XMFLOAT3 next{previous.x + direction * (.84f + random() * 1.36f),
                    previous.y - .48f - std::abs(random()) * 1.4f, previous.z + random() * 1.4f};
                append(previous, next, .014f * (1.0f - .65f * fraction), .72f * (1.0f - .70f * fraction));
                previous = next;
            }
        }
        return result;
    }

    inline Bolt BuildBolt(const Event& event)
    {

        return BuildBoltAt(event, Position(event));
    }
}

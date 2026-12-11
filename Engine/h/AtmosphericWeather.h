// ============================================================
// ファイル: AtmosphericWeather.h
// 90秒の映像の中で、雲・雨・風が時刻とともにどう変わるかを決める。
// 描画はしない。絶対時刻から今の天候を一意に返すので、シークしても絵がぶれない。
// ============================================================
#pragma once

#include "CinematicScene.h"
#include <algorithm>
#include <array>
#include <cmath>



namespace AtmosphericWeather
{
    // ある時刻の天候。雲の上下限・覆い・嵐／雨の強さ・風をまとめた値。
    // 値渡しで所有権の問題はない。windDisplacementは開始からの累積移動量。
    struct State
    {
        float cloudBottom = 17.0f;
        float cloudTop = 45.0f;
        float recoveryCrownHeight = 0.0f;
        float coverage = 0.50f;
        float extinction = 0.84f;
        float sunlight = 1.0f;
        float storm = 0.0f;
        float clearing = 0.0f;
        float rain = 0.0f;
        std::array<float, 3> wind{0.7f, 0.0f, 0.2f};
        std::array<float, 3> windDisplacement{};
        std::array<float, 3> meanWind{0.7f, 0.0f, 0.2f};
    };

    // firstからlastへ滑らかに0→1になる割合。範囲外は0／1に張り付く。
    inline float Ramp(float time, float first, float last)
    {

        const float duration = last - first;
        const float amount = std::clamp((time - first) / duration, 0.0f, 1.0f);
        return amount * amount * (3.0f - 2.0f * amount);
    }

    // Rampの積分。風速が変わる間の移動量を、フレーム積分なしに時刻から求めるため。
    // これでシークやフレーム落ちでも雲の位置がずれない。
    inline float IntegratedRamp(float time, float first, float last)
    {
        const float duration = last - first;
        const float amount = std::clamp((time - first) / duration, 0.0f, 1.0f);

        const float rampArea = amount * amount * amount - 0.5f * amount * amount * amount * amount;
        const float secondsAfterRamp = std::max(0.0f, time - last);
        return duration * rampArea + secondsAfterRamp;
    }


    // 絶対時刻（秒、0〜90に丸める）から天候を返す。非有限値は0秒として扱う。
    // 嵐の到来・雨・晴れ上がりの境目はこの関数の中だけに置く。
    inline State Evaluate(float absoluteTime)
    {
        const float time = std::isfinite(absoluteTime) ? std::clamp(absoluteTime, 0.0f, 90.0f) : 0.0f;
        const float arrival = Ramp(time, 50.0f, 54.0f);
        const float clearing = Ramp(time, 72.0f, 86.0f);
        State result;
        result.clearing = clearing;
        result.storm = arrival * (1.0f - clearing);

        const float stormBankHeight = 17.0f * result.storm;
        const float remainingBankHeight = 7.0f * Ramp(time, 79.0f, 86.0f);
        result.cloudTop += stormBankHeight + remainingBankHeight;
        result.recoveryCrownHeight = 10.0f * Ramp(time, 82.0f, 88.0f);
        result.coverage += 0.30f * result.storm - 0.10f * clearing;
        result.extinction += 0.13f * result.storm;
        result.sunlight = 1.0f - 0.68f * result.storm;
        const float rainArrival = Ramp(time, 52.0f, 56.0f);
        const float rainClearing = Ramp(time, 72.0f, 85.0f);
        result.rain = rainArrival * (1.0f - rainClearing);

        constexpr std::array<float, 3> stormWind{2.7f, 0.0f, 0.9f};
        constexpr std::array<float, 3> clearWind{0.8f, 0.0f, 0.25f};
        for (std::size_t axis = 0; axis < 3; ++axis)
        {
            const float baseSpeed = result.wind[axis];
            const float stormSpeedChange = stormWind[axis] - baseSpeed;
            const float clearingSpeedChange = clearWind[axis] - stormWind[axis];
            const float baseTravel = baseSpeed * time;
            const float stormTravel = stormSpeedChange * IntegratedRamp(time, 50.0f, 54.0f);
            const float clearingTravel = clearingSpeedChange * IntegratedRamp(time, 72.0f, 86.0f);
            result.windDisplacement[axis] = baseTravel + stormTravel + clearingTravel;
            result.wind[axis] += stormSpeedChange * arrival + clearingSpeedChange * clearing;
            result.meanWind[axis] = time <= 50.0f ? result.wind[axis] : result.windDisplacement[axis] / time;
        }
        return result;
    }

    // 時刻で雲海／嵐／嵐の後カメラへ切り替える。境目はEvaluateの天候と揃える。
    inline CameraState CameraAt(float absoluteTime)
    {

        if (absoluteTime < 54.0f) return EvaluateCloudCamera(std::clamp(absoluteTime - 36.0f, 0.0f, 18.0f));
        if (absoluteTime < 72.0f) return EvaluateStormCamera(absoluteTime - 54.0f);
        return EvaluateAfterStormCamera(std::clamp(absoluteTime - 72.0f, 0.0f, 18.0f));
    }

    // 前後を少しずらして差分を取る。雨や粒をカメラの動きに合わせるための速度。
    inline std::array<float, 3> CameraVelocity(float absoluteTime)
    {

        constexpr float interval = 1.0f / 120.0f;
        const auto before = CameraAt(absoluteTime - interval);
        const auto after = CameraAt(absoluteTime + interval);
        std::array<float, 3> result{};
        for (std::size_t axis = 0; axis < 3; ++axis)
            result[axis] = (after.position[axis] - before.position[axis]) / (2.0f * interval);
        return result;
    }
}

// ============================================================
// ファイル: Timeline.h
// 時刻から場面・カメラ・見た目の状態を決める土台。
// キーフレームで意図を置き、評価は時刻だけで決まる形にする。
// ============================================================
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

// 映像の場面。タイトルから氷・森・雲・嵐・嵐の後へ進む順番そのもの。
enum class CinematicStage
{
	Title,
	Ice,
	Forest,
	Cloud,
	Storm,
	AfterStorm,
	End
};


// 点光源の位置・色・強さ・届く範囲。場面の見た目を決める値。
struct PointLight
{
	std::array<float, 3> position{-2.2f, 0.25f, -2.0f};
	std::array<float, 3> color{1.0f, 0.45f, 0.18f};
	float intensity = 28.0f;
	float range = 6.0f;
};

// スポットライト。向きと内／外の円錐角で、照らす範囲を決める。
struct SpotLight
{
	std::array<float, 3> position{2.0f, 2.4f, -3.0f};
	std::array<float, 3> direction{-2.0f, -2.4f, 3.0f};
	std::array<float, 3> color{0.28f, 0.62f, 1.0f};
	float intensity = 70.0f;
	float range = 8.0f;
	float innerConeDegrees = 18.0f;
	float outerConeDegrees = 32.0f;
};

// 場面の見た目の組。光と色をまとめて補間できる形にする。
struct SceneStyle
{
	std::array<float, 4> clearColor;
	std::array<float, 4> textureTint;
	std::array<float, 3> lightDirection{0.2f, -1.0f, -0.3f};
	std::array<float, 3> lightColor{1.0f, 0.96f, 0.88f};
	float lightIntensity = 3.0f;
	PointLight pointLight;
	SpotLight spotLight;
};

// カメラの姿勢とレンズ。rotationはクォータニオン、focus／apertureは被写界深度用。
struct CameraState
{
	std::array<float, 3> position;
	std::array<float, 4> rotation;
	float fovDegrees;
	float focusDistance;
	float aperture;
};

// 仕上げの調整値の時間変化用。PostProcessSettingsへ渡す前の姿。
struct PostProcessState
{
	float exposureEv = 0.0f;
	float bloomThreshold = 1.0f;
	float bloomIntensity = 0.16f;
	float saturation = 1.0f;
	std::array<float, 3> colorTint{1.0f, 1.0f, 1.0f};
	float motionBlurStrength = 0.5f;
	float dofStrength = 40.0f;
	float vignette = 0.12f;
	float whiteBlend = 0.0f;
	float blackBlend = 0.0f;
};

// キー間の進み方。Linearは等速、Ease系は出入りを滑らかにする。
enum class InterpolationMode
{
	Linear,
	SmoothStep,
	EaseIn,
	EaseOut,
	EaseInOut
};

// amount（0〜1想定）でfromからtoへ寄せる。範囲外は外挿になる。
inline float Interpolate(float from, float to, float amount)
{

	return from + (to - from) * amount;
}

// 仕上げ値を項目ごとに補間する。場面の境目で絵が跳ばないため。
inline PostProcessState Interpolate(const PostProcessState& from, const PostProcessState& to, float amount)
{

	PostProcessState result;
	result.exposureEv = Interpolate(from.exposureEv, to.exposureEv, amount);
	result.bloomThreshold = Interpolate(from.bloomThreshold, to.bloomThreshold, amount);
	result.bloomIntensity = Interpolate(from.bloomIntensity, to.bloomIntensity, amount);
	result.saturation = Interpolate(from.saturation, to.saturation, amount);
	for (std::size_t channel = 0; channel < 3; ++channel)
		result.colorTint[channel] = Interpolate(from.colorTint[channel], to.colorTint[channel], amount);
	result.motionBlurStrength = Interpolate(from.motionBlurStrength, to.motionBlurStrength, amount);
	result.dofStrength = Interpolate(from.dofStrength, to.dofStrength, amount);
	result.vignette = Interpolate(from.vignette, to.vignette, amount);
	result.whiteBlend = Interpolate(from.whiteBlend, to.whiteBlend, amount);
	result.blackBlend = Interpolate(from.blackBlend, to.blackBlend, amount);
	return result;
}

template<typename T>
// 時刻と値と、次のキーまでの進み方の組。
struct KeyFrame
{
	float time;
	T value;
	InterpolationMode interpolation = InterpolationMode::Linear;
};

// 見た目の組を項目ごとに補間する。光の向きも成分ごとに寄せる。
inline SceneStyle Interpolate(const SceneStyle& from, const SceneStyle& to, float amount)
{

	SceneStyle result{};
	for (size_t channel = 0; channel < result.clearColor.size(); ++channel)
	{
		result.clearColor[channel] = Interpolate(from.clearColor[channel], to.clearColor[channel], amount);
		result.textureTint[channel] = Interpolate(from.textureTint[channel], to.textureTint[channel], amount);
	}
	for (std::size_t channel = 0; channel < result.lightDirection.size(); ++channel)
	{
		result.lightDirection[channel] = from.lightDirection[channel] +
			(to.lightDirection[channel] - from.lightDirection[channel]) * amount;
		result.lightColor[channel] = from.lightColor[channel] +
			(to.lightColor[channel] - from.lightColor[channel]) * amount;
	}
	result.lightIntensity = from.lightIntensity + (to.lightIntensity - from.lightIntensity) * amount;
	for (std::size_t axis = 0; axis < 3; ++axis)
	{
		result.pointLight.position[axis] = Interpolate(from.pointLight.position[axis], to.pointLight.position[axis], amount);
		result.pointLight.color[axis] = Interpolate(from.pointLight.color[axis], to.pointLight.color[axis], amount);
		result.spotLight.position[axis] = Interpolate(from.spotLight.position[axis], to.spotLight.position[axis], amount);
		result.spotLight.direction[axis] = Interpolate(from.spotLight.direction[axis], to.spotLight.direction[axis], amount);
		result.spotLight.color[axis] = Interpolate(from.spotLight.color[axis], to.spotLight.color[axis], amount);
	}
	result.pointLight.intensity = Interpolate(from.pointLight.intensity, to.pointLight.intensity, amount);
	result.pointLight.range = Interpolate(from.pointLight.range, to.pointLight.range, amount);
	result.spotLight.intensity = Interpolate(from.spotLight.intensity, to.spotLight.intensity, amount);
	result.spotLight.range = Interpolate(from.spotLight.range, to.spotLight.range, amount);
	result.spotLight.innerConeDegrees = Interpolate(from.spotLight.innerConeDegrees, to.spotLight.innerConeDegrees, amount);
	result.spotLight.outerConeDegrees = Interpolate(from.spotLight.outerConeDegrees, to.spotLight.outerConeDegrees, amount);
	return result;
}

template<typename T>
// キーフレーム列。値はこのクラスが所有する。時刻順に保つ。
class Track final
{
public:
	// キーを足して時刻順に並べ直す。初期化時に積む想定。
	void AddKey(KeyFrame<T> key)
	{

		m_keys.push_back(std::move(key));
		std::ranges::sort(m_keys, {}, &KeyFrame<T>::time);
	}

	// 時刻の値を返す。範囲外は端の値に張り付き、キーが無ければ既定値。
	// 進み方は手前のキーのInterpolationModeで決まる。
	T Evaluate(float time) const
	{
		if (m_keys.empty())
		{
			return T{};
		}
		if (time <= m_keys.front().time)
		{
			return m_keys.front().value;
		}
		if (time >= m_keys.back().time)
		{
			return m_keys.back().value;
		}

		const auto next = std::upper_bound(m_keys.begin(), m_keys.end(), time,
			[](float value, const KeyFrame<T>& key) { return value < key.time; });
		const KeyFrame<T>& to = *next;
		const KeyFrame<T>& from = *(next - 1);

		const float interval = to.time - from.time;
		float amount = (time - from.time) / interval;
		if (from.interpolation == InterpolationMode::SmoothStep)
		{
			amount = amount * amount * (3.0f - 2.0f * amount);
		}
		else if (from.interpolation == InterpolationMode::EaseIn) amount *= amount;
		else if (from.interpolation == InterpolationMode::EaseOut) amount = 1.0f - (1.0f - amount) * (1.0f - amount);
		else if (from.interpolation == InterpolationMode::EaseInOut)
		{

			const float remaining = -2.0f * amount + 2.0f;
			amount = amount < 0.5f ? 2.0f * amount * amount : 1.0f - std::pow(remaining, 2.0f) * 0.5f;
		}
		return Interpolate(from.value, to.value, amount);
	}

private:
	std::vector<KeyFrame<T>> m_keys;
};

// 時刻と、その時刻から始まる場面の組。
struct SequenceEvent
{
	float time;
	CinematicStage stage;
};

// 場面の切り替わり表。イベントはこのクラスが所有する。
class EventTrack final
{
public:
	// イベントを足して時刻順に並べ直す。
	void Add(SequenceEvent event)
	{

		m_events.push_back(event);
		std::ranges::sort(m_events, {}, &SequenceEvent::time);
	}

	// 時刻時点で有効な場面。最初のイベントより前はTitle。
	CinematicStage StageAt(float time) const
	{

		CinematicStage stage = CinematicStage::Title;
		for (const SequenceEvent& event : m_events)
		{
			if (event.time > time)
			{
				break;
			}
			stage = event.stage;
		}
		return stage;
	}

private:
	std::vector<SequenceEvent> m_events;
};

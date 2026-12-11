#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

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


struct PointLight
{
	std::array<float, 3> position{-2.2f, 0.25f, -2.0f};
	std::array<float, 3> color{1.0f, 0.45f, 0.18f};
	float intensity = 28.0f;
	float range = 6.0f;
};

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

struct CameraState
{
	std::array<float, 3> position;
	std::array<float, 4> rotation;
	float fovDegrees;
	float focusDistance;
	float aperture;
};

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

enum class InterpolationMode
{
	Linear,
	SmoothStep,
	EaseIn,
	EaseOut,
	EaseInOut
};

inline float Interpolate(float from, float to, float amount)
{

	return from + (to - from) * amount;
}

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
struct KeyFrame
{
	float time;
	T value;
	InterpolationMode interpolation = InterpolationMode::Linear;
};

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
class Track final
{
public:
	void AddKey(KeyFrame<T> key)
	{

		m_keys.push_back(std::move(key));
		std::ranges::sort(m_keys, {}, &KeyFrame<T>::time);
	}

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

struct SequenceEvent
{
	float time;
	CinematicStage stage;
};

class EventTrack final
{
public:
	void Add(SequenceEvent event)
	{

		m_events.push_back(event);
		std::ranges::sort(m_events, {}, &SequenceEvent::time);
	}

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

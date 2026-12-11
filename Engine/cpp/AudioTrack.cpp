#include "AudioTrack.h"

#include "AtmosphericWeather.h"
#include "CinematicScene.h"
#include "CinematicSequence.h"

#include <algorithm>
#include <cmath>

namespace
{

	float RiverGainAtCameraHeight(float height)
	{

		constexpr float referenceHeightMetres = 7.0f;
		const float relativeHeight = std::max(0.0f, height) / referenceHeightMetres;
		return 1.0f / std::sqrt(1.0f + relativeHeight * relativeHeight);
	}

	float SmoothGainTransition(float progress)
	{

		const float squaredProgress = progress * progress;
		return squaredProgress * (3.0f - 2.0f * progress);
	}


	float BlendAmbienceGain(float outgoingGain, float incomingGain, float progress)
	{

		const float outgoingPower = outgoingGain * outgoingGain;
		const float incomingPower = incomingGain * incomingGain;
		const float blendedPower = Interpolate(outgoingPower, incomingPower, progress);
		return std::sqrt(blendedPower);
	}
}


AudioMixState AudioTrack::Evaluate(const SequenceFrame& frame) const
{
	if (frame.stage == CinematicStage::Title || frame.stage == CinematicStage::End)
		return {};

	if (frame.forestOnly)
	{
		auto mix = Cues[1];
		mix.bgm *= BackgroundMusicGain;
		const float currentGain = RiverGainAtCameraHeight(frame.camera.position[1]);
		const auto endCamera = EvaluateForestCamera(CinematicSequence::SceneDuration);
		const float endGain = RiverGainAtCameraHeight(endCamera.position[1]);
		const float arrival = SmoothGainTransition(std::clamp(frame.stageTime / 0.7f, 0.0f, 1.0f));
		mix.river *= Interpolate(endGain, currentGain, arrival) * frame.forestAmbienceGain;
		mix.wind *= frame.forestAmbienceGain;
		return mix;
	}
	const float duration = CinematicSequence::SceneDuration;
	const int sceneIndex = static_cast<int>(frame.elapsed / duration);
	const int lastCueIndex = static_cast<int>(Cues.size()) - 1;
	const auto index = static_cast<std::size_t>(std::clamp(sceneIndex, 0, lastCueIndex));
	AudioMixState result = Cues[index];

	for (std::size_t boundary = 1; boundary < Cues.size(); ++boundary)
	{
		const float cut = static_cast<float>(boundary) * duration;
		constexpr float before = 0.6f;
		constexpr float after = 0.8f;
		if (frame.elapsed >= cut - before && frame.elapsed <= cut + after)
		{
			const float secondsIntoCrossfade = frame.elapsed - cut + before;
			const float crossfadeDuration = before + after;
			const float progress = secondsIntoCrossfade / crossfadeDuration;
			const float amount = SmoothGainTransition(progress);
			const auto& from = Cues[boundary - 1];
			const auto& to = Cues[boundary];
			result.bgm = Interpolate(from.bgm, to.bgm, amount);
			result.ice = BlendAmbienceGain(from.ice, to.ice, amount);
			result.wind = BlendAmbienceGain(from.wind, to.wind, amount);
			result.river = BlendAmbienceGain(from.river, to.river, amount);
			break;
		}
	}
	const float secondsRemaining = CinematicSequence::TotalDuration - frame.elapsed;
	const float fadeIn = SmoothGainTransition(std::clamp(frame.elapsed / 0.5f, 0.0f, 1.0f));
	const float fadeOut = SmoothGainTransition(std::clamp(secondsRemaining / 2.0f, 0.0f, 1.0f));
	const float envelope = fadeIn * fadeOut;

	const auto weather = AtmosphericWeather::Evaluate(frame.elapsed);
	result.bgm *= envelope * BackgroundMusicGain;
	result.ice *= envelope;
	const float stormWindGain = 0.06f * weather.storm;
	const float clearingWindReduction = 0.08f * weather.clearing;
	result.wind = (result.wind + stormWindGain - clearingWindReduction) * envelope;
	result.river *= envelope * RiverGainAtCameraHeight(frame.camera.position[1]);
	result.rain = 0.28f * weather.rain * envelope;
	return result;
}

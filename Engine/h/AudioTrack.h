#pragma once

#include <array>

struct AudioMixState
{
	float bgm = 0.0f;
	float ice = 0.0f;
	float wind = 0.0f;
	float river = 0.0f;
	float rain = 0.0f;
};

struct SequenceFrame;


class AudioTrack final
{
public:


	static constexpr float BackgroundMusicGain = 0.0f;
	AudioMixState Evaluate(const SequenceFrame& frame) const;

	static constexpr std::array<AudioMixState, 5> Cues{{


		{.72f, .55f, .004f, 0.0f, 0.0f},
		{.84f, 0.0f, .045f, .40f, 0.0f},
		{.76f, 0.0f, .18f, 0.0f, 0.0f},
		{.92f, 0.0f, .18f, 0.0f, 0.0f},
		{.68f, 0.0f, .18f, 0.0f, 0.0f}
	}};
};

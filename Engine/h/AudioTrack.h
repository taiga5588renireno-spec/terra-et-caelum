// ============================================================
// ファイル: AudioTrack.h
// 場面ごとに、どの音をどれくらいの大きさで混ぜるかを決める表と評価。
// 実際の再生はAudioSystem側。ここはミックスの意図だけを持つ。
// ============================================================
#pragma once

#include <array>

// 各音の音量の組。0が無音で、場面の境目では補間して切り替えを滑らかにする。
struct AudioMixState
{
	float bgm = 0.0f;
	float ice = 0.0f;
	float wind = 0.0f;
	float river = 0.0f;
	float rain = 0.0f;
};

struct SequenceFrame;


// ミックス表だけを持つ。再生資源は持たないので、寿命の制約はない。
class AudioTrack final
{
public:


	static constexpr float BackgroundMusicGain = 0.0f;
	// frameの場面と時刻から、今のミックスを返す。状態は持たない。
	AudioMixState Evaluate(const SequenceFrame& frame) const;

	// 場面ごとの基準ミックス（氷・森・雲・嵐・嵐の後）。並びは場面の順に対応する。
	// BackgroundMusicGainが0の間、BGMは鳴らさない意図。
	static constexpr std::array<AudioMixState, 5> Cues{{


		{.72f, .55f, .004f, 0.0f, 0.0f},
		{.84f, 0.0f, .045f, .40f, 0.0f},
		{.76f, 0.0f, .18f, 0.0f, 0.0f},
		{.92f, 0.0f, .18f, 0.0f, 0.0f},
		{.68f, 0.0f, .18f, 0.0f, 0.0f}
	}};
};

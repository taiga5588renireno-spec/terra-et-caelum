// ============================================================
// ファイル: AudioTrack.cpp
// 場面ごとの音量表を、時刻から今のミックスへ変える。再生はせず、数字だけ返す。
// 場面の切替で急に変わらないよう境目をなだらかにし、雨と風は天気から足す。
// ============================================================
#include "AudioTrack.h"

#include "AtmosphericWeather.h"
#include "CinematicScene.h"
#include "CinematicSequence.h"

#include <algorithm>
#include <cmath>

namespace
{

	// カメラの高さで川の音を弱める。基準の高さを超えるほど、なだらかに落ちる形。
	// heightが負なら水面の高さとして扱う。戻り値は倍率。
	float RiverGainAtCameraHeight(float height)
	{

		constexpr float referenceHeightMetres = 7.0f;
		const float relativeHeight = std::max(0.0f, height) / referenceHeightMetres;
		return 1.0f / std::sqrt(1.0f + relativeHeight * relativeHeight);
	}

	// 0〜1の進みを、両端で緩やかな曲線へ変える。音量の段差を消すため。
	float SmoothGainTransition(float progress)
	{

		const float squaredProgress = progress * progress;
		return squaredProgress * (3.0f - 2.0f * progress);
	}


	// 環境音の切替は音量ではなくパワーで混ぜる。音量のまま線形に混ぜると真ん中で凹んで聞こえるため。
	float BlendAmbienceGain(float outgoingGain, float incomingGain, float progress)
	{

		// 音の強さは振幅の二乗に比例する。強さを混ぜてから、再生に使う振幅に戻す。
		const float outgoingPower = outgoingGain * outgoingGain;
		const float incomingPower = incomingGain * incomingGain;
		const float blendedPower = Interpolate(outgoingPower, incomingPower, progress);
		return std::sqrt(blendedPower);
	}
}


// その時刻の各音量を返す。frameのstage・elapsed・カメラ高さが材料で、天気は時刻から引く。
// タイトルと終了では無音。forestOnlyでは森の音だけを、到着に合わせて川音を寄せながら返す。
// 状態を持たないので何度呼んでも同じ結果になる。シークしてもそのまま使える。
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
		// 森林を繰り返す境目で川の音が急に大きくならないよう、前の周の終わりからつなぐ。
		constexpr float riverBlendSeconds = 0.7f;
		const float riverProgress = std::clamp(frame.stageTime / riverBlendSeconds, 0.0f, 1.0f);
		const float arrival = SmoothGainTransition(riverProgress);
		mix.river *= Interpolate(endGain, currentGain, arrival) * frame.forestAmbienceGain;
		mix.wind *= frame.forestAmbienceGain;
		return mix;
	}
// ---- 場面の切替と全体の包絡 ----
	// 境目の前後でだけ前後の場面を混ぜ、それ以外は今の場面の表をそのまま使う。
	const float duration = CinematicSequence::SceneDuration;
	const int sceneIndex = static_cast<int>(frame.elapsed / duration);
	const int lastCueIndex = static_cast<int>(Cues.size()) - 1;
	const auto index = static_cast<std::size_t>(std::clamp(sceneIndex, 0, lastCueIndex));
	AudioMixState result = Cues[index];

	for (std::size_t boundary = 1; boundary < Cues.size(); ++boundary)
	{
		// 映像が切り替わる0.6秒前に次の音を入れ始め、切り替えの0.8秒後に前の音を消す。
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
	// 冒頭は経過時間、終わりは残り時間を使う。中盤では両方とも1なので元の音量になる。
	constexpr float fadeInSeconds = 0.5f;
	constexpr float fadeOutSeconds = 2.0f;
	const float introProgress = std::clamp(frame.elapsed / fadeInSeconds, 0.0f, 1.0f);
	const float outroRemaining = std::clamp(secondsRemaining / fadeOutSeconds, 0.0f, 1.0f);
	const float fadeIn = SmoothGainTransition(introProgress);
	const float fadeOut = SmoothGainTransition(outroRemaining);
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

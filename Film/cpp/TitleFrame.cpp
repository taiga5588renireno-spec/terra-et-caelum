// タイトルの時計から、いま映す景色、カメラ、明るさを決める。
#include "AppShared.h"
#include "CinematicScene.h"

#include <algorithm>
#include <cmath>

namespace App
{
	// 開始前は0、終了後は1を返す。end は begin より後の時刻を渡す。
	float EvaluateSmoothFade(double seconds, double begin, double end)
	{
		// 例えば2秒から6秒までの変化なら、4秒の時点で半分進んでいる。
		const double duration = end - begin;
		const double progress = (seconds - begin) / duration;
		const float amount = static_cast<float>(std::clamp(progress, 0.0, 1.0));
		// 最初と最後だけ変化を緩めると、切り替わる瞬間に明るさが跳ねない。
		return amount * amount * (3.0f - 2.0f * amount);
	}

	// 本編の状態をコピーして使う。ここで本編の時計を進めると、Enterを押す前に物語が進んでしまう。
	SequenceFrame EvaluateTitleFrame(double seconds)
	{
		SequenceFrame frame = g_sequence.CurrentFrame();

		// 48秒で一周する。例えば起動から88秒なら、二周目の40秒地点になる。
		const double loopSeconds = std::fmod(seconds, TitleLoopSeconds);
		constexpr double rainStart = TitleForestSeconds + TitleCloudSeconds;
		const bool rain = loopSeconds >= rainStart;
		const bool cloud = loopSeconds >= TitleForestSeconds && !rain;

		// カメラには各場面の先頭からの秒数を渡す。40秒地点は雲海に入って4秒。
		double shotTime = loopSeconds;
		double duration = TitleForestSeconds;
		if (rain)
		{
			shotTime -= rainStart;
			duration = TitleRainSeconds;
		}
		else if (cloud)
		{
			shotTime -= TitleForestSeconds;
			duration = TitleCloudSeconds;
		}

		const SceneStyle stormStyle{{.012f,.022f,.055f,1},{.48f,.62f,.92f,1},
			{-.45f,-.6f,-.55f},{.65f,.76f,1},.8f};
		// 嵐は短く挟む。長く見せるとタイトルで待つ気持ちが重くなる。
		if (rain)
		{
			frame.stage = CinematicStage::Storm;
			frame.forestOnly = false;
			frame.stageTime = static_cast<float>(shotTime) * .65f;
			frame.elapsed = 3.0f * CinematicSequence::SceneDuration + frame.stageTime;
			frame.camera = EvaluateStormCamera(frame.stageTime);
			frame.style = stormStyle;
		}
		// 雲海は本編の終わり寄りの画を使う。広がりを見せてから嵐へ落とすため。
		else if (cloud)
		{
			frame.stage = CinematicStage::Cloud;
			frame.forestOnly = false;

			// 終わりから逆算すると、再生速度を変えても雲海の最後で嵐に接続できる。
			constexpr float cloudPlaybackRate = .85f;
			const float remainingSeconds = static_cast<float>(TitleCloudSeconds - shotTime);
			frame.stageTime = CinematicSequence::SceneDuration - remainingSeconds * cloudPlaybackRate;
			frame.elapsed = 2.0f * CinematicSequence::SceneDuration + frame.stageTime;
			frame.camera = EvaluateCloudCamera(frame.stageTime);
			frame.style = stormStyle;
		}
		// 森林が主役。川辺の静けさを長く見せて、作品の空気を先に知ってもらう。
		else
		{
			frame.stage = CinematicStage::Forest;
			frame.stageTime = 7.5f;
			frame.forestAmbienceGain = 0.88f;
			frame.camera = EvaluateTitleForestCamera(static_cast<float>(shotTime / TitleForestSeconds));

			frame.elapsed = CinematicSequence::SceneDuration + frame.stageTime + static_cast<float>(seconds);
			frame.style.lightDirection = {-.36f, -.57f, -.74f};
			frame.style.lightColor = {1.0f, .91f, .75f};
			frame.style.lightIntensity = 2.85f;
		}
		// 境目は黒へ沈めてつなぐ。ただし雲海から嵐へは沈めない。空が荒れていく流れを切りたくないため。
		constexpr double fadeSeconds = .9;
		// 黒を重ねる量。入りは1から0へ、終わりは0から1へ動く。
		const float fadeIn = rain ? 0.0f : 1.0f - EvaluateSmoothFade(shotTime, 0.0, fadeSeconds);
		const float fadeOut = cloud ? 0.0f : EvaluateSmoothFade(shotTime, duration - fadeSeconds, duration);
		frame.postProcess.blackBlend = std::max(fadeIn, fadeOut);
		return frame;
	}

}

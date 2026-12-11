// ============================================================
// ファイル: TitleFrame.cpp
// タイトルで見せる場面の組み立て。森林→雲海→嵐→森林を約48秒で巡り、Enterで本編へ入る。
// 川辺の静けさから雲海の広がり、嵐の緊張感へ移って、また森林に戻る巡り。
// ============================================================

// タイトルで見せる場面の組み立て。本編の素材をそのまま巡らせて、作品の空気を知ってもらう。

#include "AppShared.h"
#include "CinematicScene.h"

#include <algorithm>
#include <cmath>

namespace App
{
	// ---- タイトルの巡り ----
	// 仕様: secondsがbegin〜endのどこかを、滑らかな0〜1の割合で返す。範囲外は端に丸める。
	// 前提: endはbeginより後。長さ0では呼ばない。
	// 場面の切り替えは急に切らず、黒へ沈めてつなぐ。
	float EvaluateSmoothFade(double seconds, double begin, double end)
	{

		const double duration = end - begin;
		const double progress = (seconds - begin) / duration;
		const float amount = static_cast<float>(std::clamp(progress, 0.0, 1.0));
		return amount * amount * (3.0f - 2.0f * amount);
	}

	// 仕様: secondsはタイトル開始からの経過時間。戻り値はその時刻に見せる場面・カメラ・色味一式。
	// 所有権: g_sequenceは読むだけ。タイトルの時刻はMainが持ち、ここでは再生を進めない。
	// 失敗時: 例外は出さない。時刻は巡りの長さで割った余りで扱うので、長く待っても同じ巡りに戻る。
	// タイトルの中身はここで組む。森林→雲海→嵐→森林と巡らせ、本編の素材をそのまま見せる。
	// 別に映像を用意するのではなく、実際の描画で作品の空気を知ってもらうため。
	SequenceFrame EvaluateTitleFrame(double seconds)
	{
		SequenceFrame frame = g_sequence.CurrentFrame();

		const double phase = std::fmod(seconds, TitleLoopSeconds);
		const double cloudStart = TitleForestSeconds;
		const double rainStart = cloudStart + TitleCloudSeconds;
		const bool rain = phase >= rainStart;
		const bool cloud = phase >= cloudStart;
		const double shotStart = rain ? rainStart : (cloud ? cloudStart : 0.0);
		const double shotTime = phase - shotStart;
		const double duration = rain ? TitleRainSeconds : cloud ? TitleCloudSeconds : TitleForestSeconds;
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

			frame.stageTime = CinematicSequence::SceneDuration -
				static_cast<float>(TitleCloudSeconds - shotTime) * .85f;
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
		const float fadeIn = rain ? 0.0f : 1.0f - EvaluateSmoothFade(shotTime, 0.0, .9);
		const float fadeOut = cloud && !rain ? 0.0f : EvaluateSmoothFade(shotTime, duration - .9, duration);
		frame.postProcess.blackBlend = std::max(fadeIn, fadeOut);
		return frame;
	}

}

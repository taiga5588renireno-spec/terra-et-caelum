// タイトルで見せる場面の組み立て。本編の素材をそのまま巡らせて、作品の空気を知ってもらう。

#include "AppShared.h"
#include "CinematicScene.h"

#include <algorithm>
#include <cmath>

namespace App
{
	// 場面の切り替えは急に切らず、黒へ沈めてつなぐ。
	float EvaluateSmoothFade(double seconds, double begin, double end)
	{

		const double duration = end - begin;
		const double progress = (seconds - begin) / duration;
		const float amount = static_cast<float>(std::clamp(progress, 0.0, 1.0));
		return amount * amount * (3.0f - 2.0f * amount);
	}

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
		if (rain)
		{
			frame.stage = CinematicStage::Storm;
			frame.forestOnly = false;
			frame.stageTime = static_cast<float>(shotTime) * .65f;
			frame.elapsed = 3.0f * CinematicSequence::SceneDuration + frame.stageTime;
			frame.camera = EvaluateStormCamera(frame.stageTime);
			frame.style = stormStyle;
		}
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
		const float fadeIn = rain ? 0.0f : 1.0f - EvaluateSmoothFade(shotTime, 0.0, .9);
		const float fadeOut = cloud && !rain ? 0.0f : EvaluateSmoothFade(shotTime, duration - .9, duration);
		frame.postProcess.blackBlend = std::max(fadeIn, fadeOut);
		return frame;
	}

}

#include "CinematicSequence.h"
#include "CinematicScene.h"
#include "LightningEvents.h"

#include <algorithm>
#include <cmath>

namespace
{

	constexpr SceneStyle IceStyle
	{{0.0003f, 0.0007f, 0.0016f, 1.0f}, {0.98f, 0.99f, 1.0f, 1.0f},
		{0.2f, -0.8f, 0.3f}, {0.90f, 0.96f, 1.0f}, 0.24f};

	constexpr SceneStyle ForestStyle
	{{0.11f, 0.25f, 0.46f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f},
		{-0.45f, -0.6f, -0.55f}, {1.0f, 0.93f, 0.82f}, 2.2f};

	constexpr SceneStyle CloudStyle{{0.19f, 0.36f, 0.58f, 1.0f}, {1, 1, 1, 1},
		{-0.45f, -0.6f, -0.55f}, {1.0f, 0.9f, 0.72f}, 3.5f};

	constexpr SceneStyle StormStyle{{0.012f, 0.022f, 0.055f, 1.0f}, {0.48f, 0.62f, 0.92f, 1.0f},
		{-0.45f, -0.6f, -0.55f}, {0.55f, 0.68f, 1.0f}, 3.0f};

	constexpr SceneStyle AfterStormStyle{{0.13f, 0.21f, 0.32f, 1.0f}, {1.0f, 0.72f, 0.38f, 1.0f},
		{-0.45f, -0.6f, -0.55f}, {1.0f, 0.89f, 0.74f}, 3.4f};

}

CinematicSequence::CinematicSequence()
{

	const std::array<std::pair<float, CinematicStage>, 6> sceneEvents =
	{{
		{0.0f, CinematicStage::Ice},
		{18.0f, CinematicStage::Forest},
		{36.0f, CinematicStage::Cloud},
		{54.0f, CinematicStage::Storm},
		{72.0f, CinematicStage::AfterStorm},
		{90.0f, CinematicStage::End}
	}};

	for (const auto& [time, stage] : sceneEvents)
	{
		m_eventTrack.Add({time, stage});
	}

	m_styleTrack.AddKey({0.0f, IceStyle, InterpolationMode::SmoothStep});
	m_styleTrack.AddKey({17.85f, IceStyle, InterpolationMode::SmoothStep});
	m_styleTrack.AddKey({18.15f, ForestStyle, InterpolationMode::SmoothStep});
	m_styleTrack.AddKey({34.0f, ForestStyle, InterpolationMode::SmoothStep});
	m_styleTrack.AddKey({36.0f, CloudStyle, InterpolationMode::SmoothStep});
	m_styleTrack.AddKey({50.0f, CloudStyle, InterpolationMode::SmoothStep});
	m_styleTrack.AddKey({54.0f, StormStyle, InterpolationMode::SmoothStep});
	m_styleTrack.AddKey({72.0f, StormStyle, InterpolationMode::SmoothStep});
	m_styleTrack.AddKey({86.0f, AfterStormStyle, InterpolationMode::SmoothStep});
	m_styleTrack.AddKey({90.0f, AfterStormStyle, InterpolationMode::Linear});

	const std::array<PostProcessState, 6> postKeys{{

		{0.0f, 1.0f, 0.14f, 0.90f, {0.93f, 0.98f, 1.04f}, 0.22f, 0.45f, 0.16f},
		{0.1f, 1.1f, 0.12f, 1.05f, {1.02f, 1.01f, 0.94f}, 0.4f, 32.0f, 0.10f},
		{-0.1f, 1.2f, 0.18f, 0.95f, {1.02f, 1.01f, 0.98f}, 0.3f, 24.0f, 0.08f},
		{0.1f, 0.8f, 0.22f, 0.78f, {0.92f, 0.96f, 1.05f}, 0.5f, 32.0f, 0.20f},
		{0.1f, 1.0f, 0.18f, 0.95f, {1.05f, 1.01f, 0.92f}, 0.3f, 24.0f, 0.08f},
		{0.1f, 1.0f, 0.18f, 0.95f, {1.05f, 1.01f, 0.92f}, 0.3f, 24.0f, 0.08f}
	}};
	for (std::size_t key = 0; key < postKeys.size(); ++key)
		if(key!=1)m_postProcessTrack.AddKey({static_cast<float>(key) * SceneDuration, postKeys[key], InterpolationMode::SmoothStep});
	auto forestPost=postKeys[1]; forestPost.dofStrength=3;
	m_postProcessTrack.AddKey({17.85f,postKeys[0],InterpolationMode::SmoothStep});
	m_postProcessTrack.AddKey({18.2f,forestPost,InterpolationMode::SmoothStep});
	m_postProcessTrack.AddKey({34.0f,forestPost,InterpolationMode::SmoothStep});
}

void CinematicSequence::SetForestOnly(bool enabled)
{

	if (m_forestOnly == enabled) return;
	m_forestOnly = enabled;
	ResetToTitle();
}

void CinematicSequence::Start()
{

	++m_historyRevision;
	m_elapsed = m_forestOnly ? SceneDuration : 0.0f;
	m_playing = true;
	m_stage = m_forestOnly ? CinematicStage::Forest : CinematicStage::Ice;
}

void CinematicSequence::Replay()
{

	Start();
}

void CinematicSequence::ResetToTitle()
{

	++m_historyRevision;
	m_elapsed = m_forestOnly ? SceneDuration : 0.0f;
	m_playing = false;
	m_stage = m_forestOnly ? CinematicStage::Forest : CinematicStage::Title;
}

void CinematicSequence::TogglePause()
{

	if (m_stage >= CinematicStage::Ice && m_stage < CinematicStage::End)
	{
		m_playing = !m_playing;
	}
}

void CinematicSequence::SeekBy(float seconds)
{
	if (!std::isfinite(seconds)) return;

	++m_historyRevision;
	if (m_stage == CinematicStage::Title)
	{
		Start();
	}
	const bool wasPlaying = m_playing;

	const float firstAllowedTime = m_forestOnly ? SceneDuration : 0.0f;
	const float forestEnd = 2.0f * SceneDuration;
	const float lastAllowedTime = m_forestOnly ? std::nextafter(forestEnd, SceneDuration) : TotalDuration;
	const double requestedTime = static_cast<double>(m_elapsed) + seconds;
	const double clampedTime = std::clamp(requestedTime,
		static_cast<double>(firstAllowedTime), static_cast<double>(lastAllowedTime));
	m_elapsed = static_cast<float>(clampedTime);
	UpdateStage();
	m_playing = wasPlaying && m_stage != CinematicStage::End;
}


void CinematicSequence::Update(float deltaSeconds)
{
	if (!m_playing || !std::isfinite(deltaSeconds) || deltaSeconds <= 0.0f)
	{
		return;
	}
	if (m_forestOnly)
	{

		const double nextForestTime = static_cast<double>(m_elapsed) - SceneDuration + deltaSeconds;
		if (nextForestTime >= SceneDuration) ++m_historyRevision;
		const float wrappedForestTime = static_cast<float>(std::fmod(nextForestTime, SceneDuration));
		const float lastForestInstant = std::nextafter(2.0f * SceneDuration, SceneDuration);
		m_elapsed = std::min(SceneDuration + wrappedForestTime, lastForestInstant);
		m_stage = CinematicStage::Forest;
		return;
	}
	m_elapsed = std::min(m_elapsed + deltaSeconds, TotalDuration);
	UpdateStage();
	if (m_stage == CinematicStage::End)
	{
		m_playing = false;
	}
}


SequenceFrame CinematicSequence::CurrentFrame() const
{

	const bool isFilmScene = m_stage >= CinematicStage::Ice && m_stage < CinematicStage::End;
	const int sceneIndex = static_cast<int>(m_stage) - static_cast<int>(CinematicStage::Ice);
	const float sceneStart = static_cast<float>(sceneIndex) * SceneDuration;
	const float stageTime = isFilmScene ? m_elapsed - sceneStart : 0.0f;
	CameraState camera{};
	switch (m_stage)
	{
	case CinematicStage::Title:
	case CinematicStage::Ice: camera = EvaluateIceCamera(stageTime); break;
	case CinematicStage::Forest: camera = EvaluateForestCamera(stageTime); break;
	case CinematicStage::Cloud: camera = EvaluateCloudCamera(stageTime); break;
	case CinematicStage::Storm: camera = EvaluateStormCamera(stageTime); break;
	case CinematicStage::AfterStorm: camera = EvaluateAfterStormCamera(stageTime); break;
	case CinematicStage::End: camera = EvaluateAfterStormCamera(SceneDuration); break;
	}

	const float postProcessTime = m_forestOnly ? SceneDuration + .2f : m_elapsed;
	PostProcessState post = m_postProcessTrack.Evaluate(postProcessTime);
	const auto smoothProgress = [](float progress)
	{
		progress = std::clamp(progress, 0.0f, 1.0f);
		return progress * progress * (3.0f - 2.0f * progress);
	};
	const float iceFlashIn = smoothProgress((m_elapsed - 16.95f) / .90f);
	const float iceFlashOut = smoothProgress((m_elapsed - 18.15f) / 1.15f);
	post.whiteBlend = m_forestOnly ? 0.0f : iceFlashIn * (1.0f - iceFlashOut);
	constexpr float EndingFadeSeconds = 3.0f;
	const float timeUntilEnd = TotalDuration - m_elapsed;
	const float endingProgress = 1.0f - timeUntilEnd / EndingFadeSeconds;
	post.blackBlend = m_forestOnly ? 0.0f : smoothProgress(endingProgress);
	if (!m_forestOnly)
	{

		const auto lightning = LightningEvents::Evaluate(m_elapsed);
		post.exposureEv -= .22f * lightning.flash;
		post.bloomIntensity += .20f * lightning.flash;
		post.bloomThreshold *= 1.0f - .25f * std::min(lightning.flash, 1.0f);
		post.whiteBlend = std::max(post.whiteBlend, lightning.whiteBlend);
	}
	return {m_stage, stageTime, m_elapsed, m_playing,
		m_forestOnly ? ForestStyle : m_styleTrack.Evaluate(m_elapsed), camera, post,
		m_historyRevision,m_forestOnly};
}

std::wstring_view CinematicSequence::StageName(CinematicStage stage)
{

	switch (stage)
	{
	case CinematicStage::Title: return L"TITLE";
	case CinematicStage::Ice: return L"ICE";
	case CinematicStage::Forest: return L"FOREST";
	case CinematicStage::Cloud: return L"CLOUD";
	case CinematicStage::Storm: return L"STORM";
	case CinematicStage::AfterStorm: return L"AFTER STORM";
	case CinematicStage::End: return L"END";
	default: return L"UNKNOWN";
	}
}

void CinematicSequence::UpdateStage()
{

	if (m_forestOnly)
	{
		m_stage = CinematicStage::Forest;
		return;
	}
	if (m_elapsed >= TotalDuration)
	{
		m_elapsed = TotalDuration;
		m_stage = CinematicStage::End;
		return;
	}
	m_stage = m_eventTrack.StageAt(m_elapsed);
}

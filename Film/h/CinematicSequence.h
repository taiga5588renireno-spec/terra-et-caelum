#pragma once

#include "Timeline.h"

#include <string_view>
#include <cstdint>

struct SequenceFrame
{
	CinematicStage stage;
	float stageTime;
	float elapsed;
	bool playing;

	SceneStyle style;
	CameraState camera;
	PostProcessState postProcess;

	std::uint64_t historyRevision;
	bool forestOnly = false;
	float forestAmbienceGain = 1.0f;
};

class CinematicSequence final
{
public:
	CinematicSequence();
	void SetForestOnly(bool enabled);
	bool ForestOnly() const { return m_forestOnly; }
	void Start();
	void Replay();
	void ResetToTitle();
	void TogglePause();
	void SeekBy(float seconds);
	void Update(float deltaSeconds);

	SequenceFrame CurrentFrame() const;
	static std::wstring_view StageName(CinematicStage stage);
	static constexpr float SceneDuration = 18.0f;
	static constexpr float TotalDuration = SceneDuration * 5.0f;

private:
	void UpdateStage();

	float m_elapsed = 0.0f;
	CinematicStage m_stage = CinematicStage::Title;
	bool m_playing = false;
	bool m_forestOnly = false;

	std::uint64_t m_historyRevision = 0;

	Track<SceneStyle> m_styleTrack;
	Track<PostProcessState> m_postProcessTrack;
	EventTrack m_eventTrack;
};

// ============================================================
// ファイル: CinematicSequence.h
// 本編の時間軸。時刻から場面・カメラ・色味を決めて、描画には1フレーム分だけ渡す。
// 再生位置を持つのはここだけにして、描画側に時刻の判断を持たせない。
// ============================================================
#pragma once

#include "Timeline.h"

#include <string_view>
#include <cstdint>

// 1フレーム分の答え。stageTimeは場面内の秒、elapsedは本編全体の秒。
// historyRevisionが変わったら過去が切り替わった合図で、音や履歴を持つ側は作り直す。
// forestOnlyは森林だけを繰り返す確認用。forestAmbienceGainは森の音の大きさの割合。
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

// Start / Replay / ResetToTitleで頭に戻し、Updateで進め、CurrentFrameで読む。
// 実体はMain.cppのg_sequenceで、プロセスの間ずっと生きる。
class CinematicSequence final
{
public:
	CinematicSequence();
	// 森林だけを繰り返す確認用への切り替え。切り替えると再生位置は森林の頭に戻る。
	void SetForestOnly(bool enabled);
	bool ForestOnly() const { return m_forestOnly; }
	void Start();
	void Replay();
	void ResetToTitle();
	void TogglePause();
	// SeekBy: 秒だけ前後に飛ぶ。範囲の外へは出ない。TogglePauseは再生と一時停止の切り替え。
	void SeekBy(float seconds);
	void Update(float deltaSeconds);

	SequenceFrame CurrentFrame() const;
	// StageName: 表示用の名前。SceneDurationは1場面18秒、TotalDurationは5場面で90秒。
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

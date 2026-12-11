// ============================================================
// ファイル: CinematicSequence.cpp
// 時刻から場面・色味・カメラ・ポストプロセスを決める担当。描画自体は持たない。
// タイトルは森林→雲海→嵐→森林を約48秒で巡ってEnterで本編へ入る構成で、その巡りと本編を1本の時間軸として扱う。
// ============================================================

#include "CinematicSequence.h"
// 担当範囲: 時刻から場面・色味・カメラ・ポストプロセスを決めるところまで。描画自体は持たない。
// タイトルは森林→雲海→嵐→森林を約48秒で巡ってEnterで本編へ入る構成で、
// その巡り方と本編の流れを、ここでは1本の時間軸として扱う。
#include "CinematicScene.h"
#include "LightningEvents.h"

#include <algorithm>
#include <cmath>

namespace
{

// ---- 場面ごとの色味 ----
// 場面ごとの色味は先に定数で決めておく。
// 時間で混ぜるのは補間側の仕事にして、場面の個性はここで読み取れるようにした。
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

// ---- 時間軸の組み立て ----
// 仕様: 切替時刻・色味・ポストプロセスのキーをここで全部登録する。
// 前提: 登録後は時刻を読むだけ。途中でキーを足し直す使い方はしない。
// 本編は場面を等間隔に並べた構成。切替時刻を表で持つことで、
// 順番や尺を変えたいときに、処理ではなく表だけ触れば済む。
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

// 色味は場面の境界で急に切り替えない。境界の少し前後で混ぜて、
// 場面が変わった瞬間に画面が跳ねないようにしている。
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

// ポストプロセスも場面ごとに持つ。露出やぼかしの狙いが場面で違うので、
// 全場面共通の1設定に寄せると、どこかで妥協が出る。
	const std::array<PostProcessState, 6> postKeys{{

		{0.0f, 1.0f, 0.14f, 0.90f, {0.93f, 0.98f, 1.04f}, 0.22f, 0.45f, 0.16f},
		{0.1f, 1.1f, 0.12f, 1.05f, {1.02f, 1.01f, 0.94f}, 0.4f, 32.0f, 0.10f},
		{-0.1f, 1.2f, 0.18f, 0.95f, {1.02f, 1.01f, 0.98f}, 0.3f, 24.0f, 0.08f},
		{0.1f, 0.8f, 0.22f, 0.78f, {0.92f, 0.96f, 1.05f}, 0.5f, 32.0f, 0.20f},
		{0.1f, 1.0f, 0.18f, 0.95f, {1.05f, 1.01f, 0.92f}, 0.3f, 24.0f, 0.08f},
		{0.1f, 1.0f, 0.18f, 0.95f, {1.05f, 1.01f, 0.92f}, 0.3f, 24.0f, 0.08f}
	}};
// 森林だけはタイトルでも使うので、切替の扱いを他と分けている。
// タイトルから入ったときに、見た目が本編側と食い違わないようにするため。
	for (std::size_t key = 0; key < postKeys.size(); ++key)
		if(key!=1)m_postProcessTrack.AddKey({static_cast<float>(key) * SceneDuration, postKeys[key], InterpolationMode::SmoothStep});
	auto forestPost=postKeys[1]; forestPost.dofStrength=3;
	m_postProcessTrack.AddKey({17.85f,postKeys[0],InterpolationMode::SmoothStep});
	m_postProcessTrack.AddKey({18.2f,forestPost,InterpolationMode::SmoothStep});
	m_postProcessTrack.AddKey({34.0f,forestPost,InterpolationMode::SmoothStep});
}

// 森林だけの表示に切り替えたら、必ずタイトルの状態に戻す。
// 途中の時刻を引きずると、入り方によって見え方が変わってしまう。
void CinematicSequence::SetForestOnly(bool enabled)
{

	if (m_forestOnly == enabled) return;
	m_forestOnly = enabled;
	ResetToTitle();
}

// 開始位置は表示モードで決める。森林のみなら森林の頭から、本編なら最初から。
// 仕様: 履歴の版数を進める。描画側の古い履歴を捨てる合図になる。
void CinematicSequence::Start()
{

	++m_historyRevision;
	m_elapsed = m_forestOnly ? SceneDuration : 0.0f;
	m_playing = true;
	m_stage = m_forestOnly ? CinematicStage::Forest : CinematicStage::Ice;
}

// 最初から再生し直す。開始位置は表示モードに従う（森林のみなら森林の頭）。
void CinematicSequence::Replay()
{

	Start();
}

// タイトルに戻すときは止めた状態にする。勝手に再生が進むと、
// Enterで本編へ入るまでの待ち時間が場面を進めてしまう。
void CinematicSequence::ResetToTitle()
{

	++m_historyRevision;
	m_elapsed = m_forestOnly ? SceneDuration : 0.0f;
	m_playing = false;
	m_stage = m_forestOnly ? CinematicStage::Forest : CinematicStage::Title;
}

// 一時停止は本編の再生中だけ。タイトルや終了後で状態を反転させると、
// 次に開始したときの動きが読みにくくなる。
void CinematicSequence::TogglePause()
{

	if (m_stage >= CinematicStage::Ice && m_stage < CinematicStage::End)
	{
		m_playing = !m_playing;
	}
}

// シークは許可された範囲に丸める。森林のみのときは森林の外へ出さない。
// 範囲外の時刻を許すと、場面判定とカメラが別々の前提で動いてしまう。
// 仕様: secondsは今の時刻からの差。負も可。有限でない値は無視する。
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
// 終端まで飛んだら再生状態は戻さない。終わったはずなのに進み続ける状態を作らない。
	m_playing = wasPlaying && m_stage != CinematicStage::End;
}


// 時間を進めるのはここだけ。場面の判定を各所に散らすと、
// 境界の扱いが場所ごとにずれるため。
// 仕様: deltaSecondsは前フレームからの経過時間。一時停止中や不正な値では進めない。
void CinematicSequence::Update(float deltaSeconds)
{
	if (!m_playing || !std::isfinite(deltaSeconds) || deltaSeconds <= 0.0f)
	{
		return;
	}
	if (m_forestOnly)
	{

// 森林のみは同じ区間を繰り返す。タイトルで待っている間、
// 場面が先へ進んでしまわないようにするための巻き戻し。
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


// ---- 今の画の決定 ----
// 仕様: 現在時刻の場面・カメラ・色味・ポストプロセスを値で返す。状態は変えない。
// 所有権: 戻り値は呼び側の物。描画側はこの値だけ見ればよく、時刻の解釈を持たない。
// 呼ぶ順番: UpdateやSeekByで時刻を決めてから呼ぶ。
// 今の時刻で何を見せるかを1つにまとめて返す。
// 描画側が時刻の解釈を持たずに済むよう、判断はここで終わらせる。
SequenceFrame CinematicSequence::CurrentFrame() const
{

	const bool isFilmScene = m_stage >= CinematicStage::Ice && m_stage < CinematicStage::End;
	const int sceneIndex = static_cast<int>(m_stage) - static_cast<int>(CinematicStage::Ice);
	const float sceneStart = static_cast<float>(sceneIndex) * SceneDuration;
	const float stageTime = isFilmScene ? m_elapsed - sceneStart : 0.0f;
	CameraState camera{};
// カメラは場面ごとに分ける。見せたい景色が場面で違うので、
// 1つの動きで全場面を賄おうとすると、どれも中途半端になる。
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
// 場面の切替は白への寄せでつなぐ。硬く切るより、
// 景色が変わったことを目が受け入れやすい。
	const float iceFlashIn = smoothProgress((m_elapsed - 16.95f) / .90f);
	const float iceFlashOut = smoothProgress((m_elapsed - 18.15f) / 1.15f);
	post.whiteBlend = m_forestOnly ? 0.0f : iceFlashIn * (1.0f - iceFlashOut);
// 終わりは黒へ落とす。最後の場面で急に止まると、映像が切れた感じになるため。
	constexpr float EndingFadeSeconds = 3.0f;
	const float timeUntilEnd = TotalDuration - m_elapsed;
	const float endingProgress = 1.0f - timeUntilEnd / EndingFadeSeconds;
	post.blackBlend = m_forestOnly ? 0.0f : smoothProgress(endingProgress);
	if (!m_forestOnly)
	{

// 雷の光は露出とブルームに足す。稲光だけ別に描くより、
// 画面全体が光った感じをポスト側で作る方が嵐らしくなる。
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

// 表示用の名前はここで一元化する。画面表示とデバッグで名前がずれると、
// どの場面の話か分からなくなる。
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

// 場面は時刻から引く。進んだ分だけ場面を進める方式にすると、
// シークや巻き戻しで状態が時刻と合わなくなる。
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

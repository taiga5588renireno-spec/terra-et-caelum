// ============================================================
// ファイル: DiagnosticReport.h
// 計測結果をCSV／JSONで残すための受け皿。後から数字を比べられる形にする。
// 描画中は止めたくないので、進捗書き込みは別スレッドへ逃がす。
// ============================================================
#pragma once

#include "GpuProfiler.h"
#include "QualitySettings.h"

#include <condition_variable>
#include <exception>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

struct AudioDiagnostics;
struct RenderProfileDevice;
struct RenderSceneStats;

namespace DiagnosticReport
{
	// 計測の条件。csvPathが書き出し先、warmupFramesは捨てる助走、measuredFramesが本計測。
	struct ProfileOptions
	{
		std::filesystem::path csvPath;
		float sequenceTime = 22.0f;
		unsigned warmupFrames = 60;
		unsigned measuredFrames = 300;
		bool vsync = false;
		bool livePlayback = false;
		bool fullFilm = false;
		bool hiddenFullFilm = false;
		bool includesTitle = false;
		bool playbackSchedulingActive = false;
		UINT displayRefreshHz = 0;
	};

	// 文字列をJSON用に引用符付きで逃がす。レポート生成の共通部品。
	std::string JsonString(const std::string& text);
	// 文字列をCSV用に逃がす。カンマや引用符を含む名前でも列がずれないため。
	std::string CsvString(const std::string& text);
	// プリセットの表示名。返る文字列は静的で、解放は不要。
	const char* QualityName(QualityPreset quality);
	// 進捗を別スレッドでファイルへ書く。描画スレッドをファイルI/Oで止めないため。
	// スレッドはこのクラスが所有し、破棄時に止めて合流する。
	class ProfileProgress final
	{
	public:
		enum class Phase { Warmup, Measuring };

		// optionsの書き出し先へ進捗を出す準備をする。
		explicit ProfileProgress(const ProfileOptions& options);
		~ProfileProgress();
		// phaseの進捗（completed／total）を知らせる。最新の1件だけ残し、古い更新は捨てる。
		// 描画側は待たされない。書き込み失敗は内部に保持する。
		void Publish(Phase phase, unsigned completed, unsigned total);
		// 計測完了を知らせ、最終状態を書く。以後Publishしない前提。
		void Complete(unsigned measuredFrames);

	private:
		struct Update
		{
			Phase phase;
			unsigned completed;
			unsigned total;
		};

		void Write(const char* phase, unsigned completed, unsigned total) const;
		void Run();
		void Stop();

		std::filesystem::path m_path;
		std::mutex m_mutex;
		std::condition_variable m_changed;
		std::optional<Update> m_pending;
		std::exception_ptr m_writeError;
		bool m_stopping = false;
		std::thread m_worker;
	};
	// 計測サンプルと条件をまとめてレポートへ書く。引数は全て参照で、呼び出し中だけ生きていればよい。
	// 切り替え条件も一緒に残すのは、後から数字の前提を再現できるようにするため。
	void WriteProfileReport(const ProfileOptions& options, QualityPreset quality,
		const RenderProfileDevice& device, const std::vector<GpuProfiler::Result>& samples,
		const AudioDiagnostics& audio,
		bool shadows, bool bloom, bool dof, bool motion, bool reflection, bool particles,
		bool fog, bool ibl, bool ao, bool water, bool refraction, bool iceTrail, bool transition,
		bool assetDemo, bool shadowDemo, bool postDemo, bool debugGBuffer, UINT waterView, UINT lightMask,
		bool treeLod, bool treeShadowLod, float waterClockOverride, float waterFlowSpeed,
		bool sceneCulling, bool frontToBack, bool farTreeLod, bool shadowReceiverCulling, const RenderSceneStats& sceneStats);
}

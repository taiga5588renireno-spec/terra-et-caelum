// ============================================================
// ファイル: DiagnosticReport.cpp
// 計測結果をCSVとJSONへ残す。測った条件も一緒に残さないと、数字を比べられない。
// 進捗は別スレッドで小さいファイルへ書く。描画側をファイル書き込みで待たせないため。
// ============================================================
#include "DiagnosticReport.h"

#include "AudioSystem.h"
#include "Renderer.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace DiagnosticReport
{
	// JSONの文字列として安全な形へ逃がして返す。所有は戻り値。
	std::string JsonString(const std::string& text)
	{

		std::ostringstream escaped;
		escaped << '"';
		for (const unsigned char character : text)
		{
			switch (character)
			{
			case '"': escaped << "\\\""; break;
			case '\\': escaped << "\\\\"; break;
			case '\n': escaped << "\\n"; break;
			case '\r': escaped << "\\r"; break;
			case '\t': escaped << "\\t"; break;
			default:
				if (character < 0x20)
					escaped << "\\u" << std::hex << std::setw(4) << std::setfill('0')
						<< static_cast<unsigned>(character) << std::dec;
				else escaped << character;
			}
		}
		escaped << '"';
		return escaped.str();
	}

	// CSVの1欄として引用符で包んで返す。中の引用符は重ねる。
	std::string CsvString(const std::string& text)
	{

		std::string escaped = "\"";
		for (const char character : text)
		{
			if (character == '"') escaped += '"';
			escaped += character;
		}
		return escaped + '"';
	}

	// 品質プリセットの記録用名前。未知の値はpreviewとして記録する。
	const char* QualityName(QualityPreset quality)
	{

		switch (quality)
		{
		case QualityPreset::High: return "high";
		case QualityPreset::Cinematic: return "cinematic";
		default: return "preview";
		}
	}

	// 進捗ファイル（csvPath + .progress.txt）に開始を書いてから、書き込み用スレッドを始める。
	// スレッドはthisを掴むので、Stopかデストラクタでjoinするまでこのオブジェクトを消さない。
	ProfileProgress::ProfileProgress(const ProfileOptions& options)
		: m_path(options.csvPath.wstring() + L".progress.txt")
	{

		Write("starting", 0, options.measuredFrames);
		m_worker = std::thread(&ProfileProgress::Run, this);
	}

	ProfileProgress::~ProfileProgress()
	{
		Stop();
	}

	// 最新の進捗を置くだけで、ファイル書き込みは待たない。描画側から毎フレーム呼んでよい。
	// 未処理分は最新1件だけ残る。途中経過が飛んでも構わない前提。
	void ProfileProgress::Publish(Phase phase, unsigned completed, unsigned total)
	{


		{
			std::lock_guard lock(m_mutex);
			m_pending = Update{phase, completed, total};
		}
		m_changed.notify_one();
	}

	// 書き込みスレッド本体。直接呼ばない。Writeの失敗はここで握って保持し、
	// Completeで呼び出し側へ投げ直す。スレッドの中で例外を外へ出さないため。
	void ProfileProgress::Run()
	{
		try
		{
			for (;;)
			{
				Update update{};
				{
					std::unique_lock lock(m_mutex);
					m_changed.wait(lock, [this] { return m_stopping || m_pending.has_value(); });
					if (m_stopping) return;
					update = *m_pending;
					m_pending.reset();
				}
				Write(update.phase == Phase::Warmup ? "warmup" : "measuring", update.completed, update.total);
			}
		}
		catch (...)
		{
			m_writeError = std::current_exception();
		}
	}

	// 停止を伝えてスレッドをjoinする。何度呼んでもよい。
	void ProfileProgress::Stop()
	{
		if (!m_worker.joinable()) return;
		{
			std::lock_guard lock(m_mutex);
			m_stopping = true;
		}
		m_changed.notify_one();
		m_worker.join();
	}

	// 計測が終わってから1回呼ぶ。先にスレッドを止め、書き込み失敗があれば例外、
	// 無ければ完了を書く。
	void ProfileProgress::Complete(unsigned measuredFrames)
	{

		Stop();
		if (m_writeError) std::rethrow_exception(m_writeError);
		Write("complete", measuredFrames, measuredFrames);
	}

	// 進捗ファイルを毎回開いて書いて閉じる。外の監視側がいつ読んでも途中状態を見ないため。
	// 開けない・書き切れない場合は例外。
	void ProfileProgress::Write(const char* phase, unsigned completed, unsigned total) const
	{

		std::ofstream progress(m_path);
		if (!progress) throw std::runtime_error("Could not write benchmark progress.");
		progress << phase << ' ' << completed;
		if (total != 0) progress << '/' << total;
		progress << '\n';
		progress.close();
		if (!progress) throw std::runtime_error("Could not finish writing benchmark progress.");
	}

// ---- 計測レポートの書き出し ----
	// CSVにフレームごとの数字、JSONに測った条件と集計を書く。
	// samplesとaudioは借り物で、関数が終わるまで生きている前提。bool群は条件の記録用で、
	// ここで描画の挙動は変えない。数値の小数点が地域設定で変わらないようlocaleを固定する。
	// 失敗時は例外。途中まで書かれたファイルは残ることがある。
	void WriteProfileReport(const ProfileOptions& options, QualityPreset quality,
		const RenderProfileDevice& device, const std::vector<GpuProfiler::Result>& samples,
		const AudioDiagnostics& audio,
		bool shadows, bool bloom, bool dof, bool motion, bool reflection, bool particles,
		bool fog, bool ibl, bool ao, bool water, bool refraction, bool iceTrail, bool transition,
		bool assetDemo, bool shadowDemo, bool postDemo, bool debugGBuffer, UINT waterView, UINT lightMask,
		bool treeLod, bool treeShadowLod, float waterClockOverride, float waterFlowSpeed,
		bool sceneCulling, bool frontToBack, bool farTreeLod, bool shadowReceiverCulling, const RenderSceneStats& sceneStats)
	{

		std::vector<std::string> passNames;
		for (const auto& sample : samples)
			for (const auto& pass : sample.passes)
				if (std::find(passNames.begin(), passNames.end(), pass.name) == passNames.end())
					passNames.push_back(pass.name);
		constexpr std::array drawColumns{
			std::pair{"main", &GpuProfiler::Metadata::mainDraw},
			std::pair{"reflection", &GpuProfiler::Metadata::reflectionDraw},
			std::pair{"shadow", &GpuProfiler::Metadata::shadowDraw}
		};
// ---- CSV（フレームごと） ----
		std::ofstream csv(options.csvPath);
		if (!csv) throw std::runtime_error("Could not create benchmark CSV.");
		csv.imbue(std::locale::classic());
		csv << std::setprecision(10);
		csv << "frame,sequence_time_s,stage,width,height,cpu_update_ms,cpu_record_ms,fence_wait_ms,"
			"present_ms,loop_interval_ms,gpu_available,gpu_frame_ms,gpu_unavailable_reason";
		for (const auto& name : passNames) csv << ',' << CsvString("gpu_pass_" + name + "_ms");
		for (const auto& column : drawColumns)
		{
			const auto* name = column.first;
			csv << ",cpu_pass_" << name << "_visibility_ms,cpu_pass_" << name << "_record_ms"
				<< ",draw_" << name << "_tested_ranges,draw_" << name << "_culled_ranges"
				<< ",draw_" << name << "_calls,draw_" << name << "_triangles";
		}
		csv << ",title_time_s,present_qpc,cpu_submit_ms,deadline_late_ms,"
			"previous_progress_publish_ms,previous_after_render_ms,window_messages_ms,present_queue_wait_ms";
		csv << '\n';
		for (const auto& sample : samples)
		{
			const auto& data = sample.metadata;
			csv << data.frameNumber << ',' << data.sequenceTime << ',' << CsvString(data.stage) << ','
				<< data.width << ',' << data.height << ',' << data.cpuUpdateMs << ',' << data.cpuRecordMs
				<< ',' << data.fenceWaitMs << ',' << data.presentMs << ',';
			if (data.loopIntervalMs > 0.0) csv << data.loopIntervalMs;
			csv << ',' << (sample.gpuAvailable ? 1 : 0) << ',';
			if (sample.gpuAvailable) csv << sample.gpuFrameMs;
			csv << ',' << CsvString(sample.unavailableReason);
			for (const auto& name : passNames)
			{
				csv << ',';
				if (!sample.gpuAvailable) continue;
				const auto found = std::find_if(sample.passes.begin(), sample.passes.end(),
					[&](const auto& pass) { return pass.name == name; });
				if (found != sample.passes.end()) csv << found->gpuMs;
			}
			for (const auto& column : drawColumns)
			{

				const auto& draw = data.*column.second;
				csv << ',';
				if (draw.visibilityCpuMs > 0.0) csv << draw.visibilityCpuMs;
				csv << ',';
				if (draw.recordingCpuMs > 0.0) csv << draw.recordingCpuMs;
				csv << ',' << draw.tested << ',' << draw.culled << ',' << draw.drawCalls << ',' << draw.triangles;
			}
			csv << ',';
			if (data.titleTime >= 0.0) csv << data.titleTime;
		csv << ',' << data.presentQpc << ',' << data.cpuSubmitMs
			<< ',' << data.loopWork.deadlineLatenessMs << ',' << data.loopWork.previousProgressPublishMs
			<< ',' << data.loopWork.previousAfterRenderMs << ',' << data.loopWork.windowMessagesMs
			<< ',' << data.loopWork.presentQueueWaitMs;
			csv << '\n';
		}
		csv.close();
		if (!csv) throw std::runtime_error("Could not finish benchmark CSV.");

// ---- JSON（条件と集計） ----
		std::ofstream metadata(std::filesystem::path(options.csvPath.wstring() + L".json"));
		if (!metadata) throw std::runtime_error("Could not create benchmark metadata.");
		metadata.imbue(std::locale::classic());
		std::ostringstream waterClockJson;
		waterClockJson.imbue(std::locale::classic());
		if (waterClockOverride >= 0.0f)
			waterClockJson << std::setprecision(10) << waterClockOverride;
		else
			waterClockJson << "null";
		const bool liveForest = options.livePlayback && !options.fullFilm;
		const char* timingNote = options.hiddenFullFilm
			? "Hidden wall-clock playback, software-paced to 60 Hz. This measures application cadence and GPU time."
			: options.livePlayback && options.displayRefreshHz
			? "Visible playback paced by the DXGI presentation queue. Loop timing describes application cadence."
			: options.livePlayback
			? "Visible wall-clock playback, software-paced to 60 Hz with vsync. Loop FPS measures application cadence, not physical display scanout."
			: "Hidden uncapped rendering throughput is not displayed FPS.";
		LARGE_INTEGER qpcFrequency{};
		QueryPerformanceFrequency(&qpcFrequency);
		metadata << std::setprecision(10) << "{\n  \"schema_version\": 1,\n"
			<< "  \"present_qpc_frequency_hz\": " << qpcFrequency.QuadPart << ",\n"
#if defined(_DEBUG)
			<< "  \"build_configuration\": \"Debug\",\n"
#else
			<< "  \"build_configuration\": \"Release\",\n"
#endif
			<< "  \"benchmark\": {\"hidden_window\": " << (options.livePlayback && !options.hiddenFullFilm ? "false" : "true")
			<< ", \"live_forest_playback\": " << (liveForest ? "true" : "false")
			<< ", \"live_full_film_playback\": " << (options.fullFilm ? "true" : "false")
			<< ", \"includes_title_loop\": " << (options.includesTitle ? "true" : "false")
			<< ", \"mmcss_playback_active\": " << (options.playbackSchedulingActive ? "true" : "false")
			<< ", \"display_pacing_refresh_hz\": " << options.displayRefreshHz
			<< ", \"pinned_sequence_time_s\": "
			<< (options.livePlayback?"null":std::to_string(options.sequenceTime))
			<< ", \"warmup_frames\": " << options.warmupFrames
			<< ", \"requested_frames\": " << (options.fullFilm ? "null" : std::to_string(options.measuredFrames))
			<< ", \"recorded_frames\": " << samples.size() << ", \"quality\": " << JsonString(QualityName(quality))
			<< ", \"presentation_sync\": " << JsonString(options.vsync ? "vsync" : "uncapped")
			<< ", \"width\": " << device.width << ", \"height\": " << device.height;
		if (options.fullFilm)
		{
			metadata << ", \"audio_available\": " << (audio.available ? "true" : "false")
				<< ", \"audio_muted\": " << (audio.muted ? "true" : "false");
		}
		metadata << "},\n"
			<< "  \"device\": {\"adapter_name\": " << JsonString(device.adapterName)
			<< ", \"adapter_luid\": " << JsonString(device.adapterLuid) << ", \"vendor_id\": " << device.vendorId
			<< ", \"device_id\": " << device.deviceId << ", \"software\": " << (device.software ? "true" : "false")
			<< ", \"timestamp_frequency_hz\": " << device.timestampFrequency
			<< ", \"gpu_timestamp_available\": " << (device.gpuTimestampAvailable ? "true" : "false")
			<< ", \"local_memory_budget_bytes\": " << device.localMemoryBudget
			<< ", \"local_memory_usage_bytes\": " << device.localMemoryUsage << "},\n";
		metadata << "  \"scene_draws\": {";
		const auto writeDrawStats = [&](const char* name, const RenderDrawStats& stats, bool last) {
			metadata << JsonString(name) << ": {\"tested_ranges\": " << stats.tested
				<< ", \"culled_ranges\": " << stats.culled << ", \"draw_calls\": " << stats.drawCalls
				<< ", \"submitted_triangles\": " << stats.triangles << ", \"far_lod_draw_calls\": " << stats.farLodDrawCalls
				<< ", \"impostor_draw_calls\": " << stats.impostorDrawCalls << ", \"reduced_draw_calls\": " << stats.reducedDrawCalls
				<< ", \"triangles_by_model\": {";
			bool firstModel = true;
			for (const auto& [model, triangles] : stats.trianglesByModel)
			{
				if (!firstModel) metadata << ',';
				metadata << JsonString(model) << ':' << triangles;
				firstModel = false;
			}
			metadata << "}" << (last ? "}" : "}, ");
		};
		writeDrawStats("main", sceneStats.main, false);
		writeDrawStats("reflection", sceneStats.reflection, false);
		writeDrawStats("shadow", sceneStats.shadow, true);
		metadata << "},\n"
			<< "  \"features\": {\"shadows\": " << (shadows ? "true" : "false")
			<< ", \"bloom\": " << (bloom ? "true" : "false") << ", \"dof\": " << (dof ? "true" : "false")
			<< ", \"motion_blur\": " << (motion ? "true" : "false") << ", \"reflection\": " << (reflection ? "true" : "false")
			<< ", \"particles\": " << (particles ? "true" : "false") << ", \"fog\": " << (fog ? "true" : "false")
			<< ", \"ibl\": " << (ibl ? "true" : "false") << ", \"contact_ao\": " << (ao ? "true" : "false")
			<< ", \"water\": " << (water ? "true" : "false") << ", \"refraction\": " << (refraction ? "true" : "false")
			<< ", \"ice_trail\": " << (iceTrail ? "true" : "false") << ", \"transitions\": " << (transition ? "true" : "false")
			<< ", \"asset_demo\": " << (assetDemo ? "true" : "false") << ", \"shadow_demo\": " << (shadowDemo ? "true" : "false")
			<< ", \"post_demo\": " << (postDemo ? "true" : "false") << ", \"debug_gbuffer\": " << (debugGBuffer ? "true" : "false")
			<< ", \"water_debug_view\": " << waterView << ", \"light_mask\": " << lightMask
			<< ", \"tree_lod\": " << (treeLod ? "true" : "false")
			<< ", \"tree_shadow_lod\": " << (treeShadowLod ? "true" : "false")
			<< ", \"scene_culling\": " << (sceneCulling ? "true" : "false")
			<< ", \"front_to_back\": " << (frontToBack ? "true" : "false")
			<< ", \"far_tree_lod\": " << (farTreeLod ? "true" : "false")
			<< ", \"shadow_receiver_culling\": " << (shadowReceiverCulling ? "true" : "false")
			<< ", \"water_clock_override_s\": " << waterClockJson.str()
			<< ", \"water_flow_speed_mps\": " << waterFlowSpeed << "},\n"
			<< "  \"notes\": [" << JsonString(timingNote) << ", "
			<< "\"CPU record includes renderer preparation and command recording; fence and Present waits are separate.\", "
			<< "\"The CSV records visibility, command recording and draw counts in each frame. scene_draws describes the last rendered frame.\", "
			<< "\"GPU pass ranges are not summed: parent scopes can contain nested scopes.\", "
			<< "\"A zero local memory budget means the query was unavailable.\"]\n}\n";
		metadata.close();
		if (!metadata) throw std::runtime_error("Could not finish benchmark metadata.");
	}
}

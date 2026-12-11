// ============================================================
// ファイル: ExportTools.cpp
// 撮影・書き出しと操作の自己テスト。確認用の入口を本編の再生から分けておく。
// 普段見せる再生を、確認の都合で変えないため。
// ============================================================

// 撮影・書き出しと操作の自己テスト。確認用の入口を本編の再生から分けておく。

#include "AppShared.h"
#include "AudioTrack.h"
#include "DiagnosticReport.h"

#include <Windows.h>

#include <cmath>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <string>

namespace App
{
	// ---- 素材と書き出し先 ----
	// 仕様: 音素材のフォルダを返す。見つからなければ例外。
	// 前提: 配布先でも実行ファイルの隣に素材が置かれていること。
	// 素材の場所は実行ファイル基準で探す。起動するフォルダに左右されると、配った先で音だけ消える。
	std::filesystem::path AudioFolder()
	{

		wchar_t executable[MAX_PATH]{};
		const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
		if (length == 0 || length >= MAX_PATH) throw std::runtime_error("Could not locate audio assets.");
		return std::filesystem::path(executable).parent_path() / L"Assets" / L"Audio";
	}

	// 撮影画像の保存先を返す。指定があればそれを、無ければ実行ファイル隣のcaptures配下を使う。
	// 仕様: 保存先フォルダはここで作る。画像ファイル自体を書くのはRenderer側。
	// 失敗時: 実行ファイルの場所が取れなければ例外。黙って別の場所へ書かない。
	std::wstring PortfolioCapturePath()
	{

		if (!g_capturePath.empty())
		{
			const std::filesystem::path path(g_capturePath);
			if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path());
			return g_capturePath;
		}
		wchar_t executablePath[MAX_PATH]{};
		const DWORD length = GetModuleFileNameW(nullptr, executablePath, MAX_PATH);
		if (length == 0 || length >= MAX_PATH)
		{
			throw std::runtime_error("Could not determine the application path for the portfolio capture.");
		}
		std::wstring path(executablePath, length);
		const size_t separator = path.find_last_of(L"\\/");
		if (separator == std::wstring::npos)
		{
			throw std::runtime_error("Could not locate the FRAGMENTS project directory.");
		}
		path.resize(separator);
		path += L"\\captures";
		std::filesystem::create_directories(path);
		path += L"\\frame.png";
		wchar_t absolutePath[MAX_PATH]{};
		const DWORD absoluteLength = GetFullPathNameW(path.c_str(), MAX_PATH, absolutePath, nullptr);
		if (absoluteLength == 0 || absoluteLength >= MAX_PATH)
		{
			throw std::runtime_error("Could not resolve the portfolio capture path.");
		}
		return std::wstring(absolutePath, absoluteLength);
	}

	// ---- 書き出し ----
	// 仕様: requestedFolderへframeCount枚のPNGと、時刻・音量の表、進捗、要約を書く。
	// 所有権: g_renderer/g_sequenceはApp共有の借り物。書き出しが終わるまでMain側が生きている前提。
	// ファイルはこの関数が開いて閉じる。失敗したら進捗にfailedを残して例外を投げ直す。
	// 前提: 出力先は新規か空のフォルダ。前の書き出しを上書きで潰さない。
	// 氷の場面を1コマずつ書き出す。実時間で再生せず、時刻を固定して進めるので、重くても欠けずに残せる。
	void RunIceExport(const std::filesystem::path& requestedFolder, unsigned frameCount,
		QualityPreset quality, bool transitionsEnabled)
	{
		constexpr unsigned fps = 60;
		const auto folder = std::filesystem::absolute(requestedFolder).lexically_normal();

		// 前の成果物が混ざると、どれが今回の絵か分からなくなる。空でなければ止める。
		if (std::filesystem::exists(folder) &&
			(!std::filesystem::is_directory(folder) || !std::filesystem::is_empty(folder)))
			throw std::runtime_error("ICE export requires a new or empty output folder.");
		std::filesystem::create_directories(folder);
		const auto writeProgress = [&](const char* phase, unsigned completed)
		{
			std::ofstream progress(folder / L"progress.txt");
			if (!progress) throw std::runtime_error("Could not write ICE export progress.");
			progress << phase << ' ' << completed << '/' << frameCount << '\n';
			progress.close();
			if (!progress) throw std::runtime_error("Could not finish ICE export progress.");
		};
		unsigned completed = 0;
		writeProgress("rendering", completed);
		try
		{
			std::ofstream timeline(folder / L"timeline.csv");
			if (!timeline) throw std::runtime_error("Could not create the ICE export timeline.");
			timeline.imbue(std::locale::classic());
			timeline << std::setprecision(10)
				<< "frame_index,target_time_s,actual_time_s,history_revision,stage,"
				"bgm_gain,ice_gain,wind_gain,river_gain,rain_gain\n";
			const AudioTrack audioTrack;
			g_sequence.Start();
			const auto revision = g_sequence.CurrentFrame().historyRevision;
			for (unsigned index = 0; index < frameCount; ++index)
			{
				MSG message{};
				while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
				{
					if (message.message == WM_QUIT)
						throw std::runtime_error("ICE export was cancelled before completion.");
					TranslateMessage(&message);
					DispatchMessageW(&message);
				}

				const float target = static_cast<float>(index) / static_cast<float>(fps);
				g_sequence.Update(target - g_sequence.CurrentFrame().elapsed);
				const auto frame = g_sequence.CurrentFrame();
				if (frame.stage != CinematicStage::Ice || frame.historyRevision != revision ||
					!frame.playing || std::abs(frame.elapsed - target) > 0.00001f)
					throw std::runtime_error("ICE export lost its continuous cinematic clock.");
				g_renderer->Render(frame);
				std::wostringstream name;
				name << L"frame-" << std::setw(6) << std::setfill(L'0') << index << L".png";
				const auto image = folder / name.str();
				if (std::filesystem::exists(image))
					throw std::runtime_error("An ICE export frame already exists; refusing to overwrite it.");
				g_renderer->CaptureFrameToPng(image.c_str());

				const auto mix = audioTrack.Evaluate(frame);
				timeline << index << ',' << target << ',' << frame.elapsed << ','
					<< frame.historyRevision << ",ICE," << mix.bgm << ',' << mix.ice << ','
					<< mix.wind << ',' << mix.river << ',' << mix.rain << '\n';
				if (!timeline) throw std::runtime_error("Could not write the ICE export timeline.");
				completed = index + 1;
				if (completed % 30 == 0 || completed == frameCount)
				{
					timeline.flush();
					if (!timeline) throw std::runtime_error("Could not flush the ICE export timeline.");
					writeProgress("rendering", completed);
				}
			}
			timeline.close();
			if (!timeline) throw std::runtime_error("Could not finish the ICE export timeline.");
			g_renderer->ValidateGpu();
			const auto device = g_renderer->ProfileDeviceInfo();
			writeProgress("complete", completed);
			std::ofstream metadata(folder / L"export.json");
			if (!metadata) throw std::runtime_error("Could not create ICE export metadata.");
			metadata.imbue(std::locale::classic());
			metadata << std::setprecision(10) << "{\n  \"schema_version\": 1,\n"
				<< "  \"status\": \"complete\",\n  \"scene\": \"ICE\",\n"
				<< "  \"fps\": " << fps << ",\n  \"frame_count\": " << completed
				<< ",\n  \"duration_seconds\": " << static_cast<double>(completed) / fps
				<< ",\n  \"first_time_s\": 0,\n  \"last_time_s\": " << g_sequence.CurrentFrame().elapsed
				<< ",\n  \"width\": " << device.width << ",\n  \"height\": " << device.height
				<< ",\n  \"quality\": " << DiagnosticReport::JsonString(DiagnosticReport::QualityName(quality))
				<< ",\n  \"history_revision\": " << revision
				<< ",\n  \"transitions_enabled\": " << (transitionsEnabled ? "true" : "false")
				<< ",\n  \"frame_pattern\": \"frame-%06d.png\",\n"
				<< "  \"timeline\": \"timeline.csv\",\n  \"hidden_window\": true,\n"
				<< "  \"presentation_sync\": false,\n  \"audio_output_muted\": true,\n"
				<< "  \"audio_source_master_gain\": " << AudioSystem::MasterGain << ",\n"
				<< "  \"notes\": [\"Lossless PNGs from the DirectX renderer; no desktop UI.\", "
				<< "\"The timeline contains authored source gains before the recorded master gain.\", "
				<< "\"Offline export duration does not imply real-time rendering at 60 FPS.\"]\n}\n";
			metadata.close();
			if (!metadata) throw std::runtime_error("Could not finish ICE export metadata.");
		}
		catch (...)
		{
			try { writeProgress("failed", completed); } catch (...) {}
			throw;
		}
	}

	// ---- 操作の自己テスト ----
	// 仕様: 実際にキーとマウスを送り、止める・見回す・戻す・再生し直す・閉じるまでを確認する。
	// 所有権: windowは借り物だが、最後のExit確認で窓が閉じる所まで含む。呼び側は閉じた前提で後片付けする。
	// 失敗時: 期待と違えば例外。証拠画像はevidenceFolderへ残す。
	// 操作が壊れていないか、実際にキーを送って確かめる。見た目だけ合っていても、止める・戻すが効かなければ作品にならない。
	void RunMenuSelfTest(HWND window, const std::filesystem::path& evidenceFolder)
	{

		if (!g_renderer->HasCinematicMenu()) throw std::runtime_error("The cinematic menu atlas is missing or invalid.");
		std::filesystem::create_directories(evidenceFolder);
		const auto capture = [&](const wchar_t* filename)
		{
			g_renderer->Render(g_sequence.CurrentFrame(), UpdateInspectionCamera(0.0f));
			g_renderer->ValidateGpu();
			g_renderer->CaptureFrameToPng((evidenceFolder / filename).c_str());
		};
		const auto mouse = [&](UINT message, float u, float v)
		{
			RECT client{};
			if (!GetClientRect(window, &client)) throw std::runtime_error("Could not read menu window size.");
			SendMessageW(window, message, message == WM_LBUTTONDOWN ? MK_LBUTTON : 0, MAKELPARAM(
				static_cast<int>(client.right * u), static_cast<int>(client.bottom * v)));
		};
		const auto click = [&](float u, float v)
		{
			mouse(WM_LBUTTONDOWN, u, v);
			mouse(WM_LBUTTONUP, u, v);
		};
		const auto key = [&](WPARAM code) { SendMessageW(window, WM_KEYDOWN, code, 0); };
		const auto first = g_sequence.CurrentFrame();
		if (first.stage != CinematicStage::Ice || !first.playing || first.elapsed != 0.0f)
			throw std::runtime_error("The film did not start on launch.");
		capture(L"autoplay.png");
		g_sequence.SeekBy(24.0f);
		g_audio->Update(g_sequence.CurrentFrame());
		key(VK_SPACE);
		const auto paused = g_sequence.CurrentFrame();
		g_audio->Update(paused);
		const auto pausedAudio = g_audio->Diagnostics();
		const auto* anchored = UpdateInspectionCamera(0.0f);
		if (paused.playing || !anchored || anchored->rotation != paused.camera.rotation ||
			anchored->position != paused.camera.position)
			throw std::runtime_error("Pause did not anchor the inspection camera.");
		capture(L"paused.png");
		mouse(WM_RBUTTONDOWN, .5f, .5f);
		mouse(WM_MOUSEMOVE, .58f, .48f);
		mouse(WM_RBUTTONUP, .58f, .48f);
		key('W');
		for (int index = 0; index < 10; ++index) UpdateInspectionCamera(0.05f);
		SendMessageW(window, WM_KEYUP, 'W', 0);
		const auto moved = *UpdateInspectionCamera(0.0f);
		g_sequence.Update(1.0f);
		g_audio->Update(g_sequence.CurrentFrame());
		const auto movedAudio = g_audio->Diagnostics();
		if (moved.position == paused.camera.position || moved.rotation == paused.camera.rotation ||
			g_sequence.CurrentFrame().elapsed != paused.elapsed)
			throw std::runtime_error("Inspection did not move independently of the frozen timeline.");
		if (movedAudio.available && (movedAudio.playing || movedAudio.sequenceSeconds != pausedAudio.sequenceSeconds))
			throw std::runtime_error("Audio advanced during camera inspection.");
		capture(L"free-camera.png");
		key('E');
		SendMessageW(window, WM_KILLFOCUS, 0, 0);
		if (UpdateInspectionCamera(0.05f)->position != moved.position)
			throw std::runtime_error("Focus loss left a movement key pressed.");
		key('E');
		key(VK_SHIFT);
		const float raised = UpdateInspectionCamera(0.05f)->position[1];
		SendMessageW(window, WM_SYSKEYUP, 'E', 0);
		SendMessageW(window, WM_KEYUP, VK_SHIFT, 0);
		if (std::abs(raised - moved.position[1] - 0.6f) > 0.0001f ||
			UpdateInspectionCamera(0.05f)->position[1] != raised)
			throw std::runtime_error("Vertical movement, acceleration or system key release failed.");
		key(VK_RIGHT);
		const auto sought = g_sequence.CurrentFrame();
		const auto* seekCamera = UpdateInspectionCamera(0.0f);
		if (sought.playing || sought.elapsed != paused.elapsed + 1.0f || !seekCamera ||
			seekCamera->position != sought.camera.position)
			throw std::runtime_error("Paused seek did not re-anchor the camera.");
		key(VK_SPACE);
		const auto resumed = g_sequence.CurrentFrame();
		if (!resumed.playing || UpdateInspectionCamera(0.0f) || resumed.elapsed != sought.elapsed ||
			resumed.camera.position != sought.camera.position)
			throw std::runtime_error("Resume did not restore the authored camera at the paused time.");
		g_sequence.SeekBy(87.0f - resumed.elapsed);
		capture(L"fade-87.png");
		g_sequence.SeekBy(1.5f);
		capture(L"fade-88p5.png");
		g_sequence.SeekBy(1.5f);
		capture(L"end.png");
		g_renderer->Resize(960, 720);
		capture(L"end-4x3.png");
		const float fittedButtonY = .5f + (456.0f / 720.0f - .5f) * .75f;
		mouse(WM_LBUTTONDOWN, .06f, .06f);
		mouse(WM_LBUTTONUP, 500.0f / 1280.0f, fittedButtonY);
		if (g_sequence.CurrentFrame().stage != CinematicStage::End)
			throw std::runtime_error("A drag from outside the menu started playback.");
		click(500.0f / 1280.0f, fittedButtonY);
		const auto replay = g_sequence.CurrentFrame();
		if (replay.stage != CinematicStage::Ice || !replay.playing || replay.elapsed != 0 || replay.postProcess.blackBlend != 0)
			throw std::runtime_error("Replay did not reset the cinematic clock and fade.");
		g_sequence.SeekBy(CinematicSequence::TotalDuration);
		SendMessageW(window, WM_KEYDOWN, VK_RETURN, 0);
		if (g_sequence.CurrentFrame().stage != CinematicStage::Ice || g_sequence.CurrentFrame().elapsed != 0)
			throw std::runtime_error("Enter did not replay the film from the start.");
		g_sequence.SeekBy(CinematicSequence::TotalDuration);
		click(780.0f / 1280.0f, fittedButtonY);
		if (IsWindow(window)) throw std::runtime_error("The visible Exit button did not close the window.");
	}

}

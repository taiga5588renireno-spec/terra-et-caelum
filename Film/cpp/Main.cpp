#include "Renderer.h"
#include "AudioSystem.h"
#include "AudioTrack.h"
#include "GpuCapture.h"
#include "DiagnosticReport.h"
#include "LightningEvents.h"
#include "CinematicMenu.h"
#include "FreeCamera.h"
#include "SceneSelfTests.h"
#include "SceneMapWindow.h"

#include <Windows.h>
#include <avrt.h>
#include <windowsx.h>

#include <exception>
#include <stdexcept>
#include <cmath>
#include <fstream>
#include <iostream>
#include <io.h>
#include <fcntl.h>
#include <iomanip>
#include <memory>
#include <optional>
#include <cwchar>
#include <sstream>
#include <string>
#include <chrono>
#include <algorithm>
#include <filesystem>
#include <locale>
#include <vector>
#include <array>
#include <utility>
// 起動からタイトル、本編再生までの入口。
// 描画や音そのものは持たず、どの画面をいつ出すかをここで決める。
// 計測・撮影・自己テストも同じ入口から分岐させる。

namespace
{
	constexpr wchar_t WindowClassName[] = L"FRAGMENTSWindowClass";
	constexpr wchar_t WindowTitle[] = L"\u6620\u50CF\u4F5C\u54C1";
	constexpr wchar_t LichtungTitle[] = L"";
	std::unique_ptr<Renderer> g_renderer;
	std::unique_ptr<AudioSystem> g_audio;
	CinematicSequence g_sequence;
	FreeCamera g_freeCamera;
	SceneLayout g_sceneLayout;
	SceneMapWindow g_sceneMap;
	bool g_freeCameraActive = false;
	bool g_resumePlayback = false;
	bool g_titleMode = false;
	bool g_editorMode = false;
	bool g_resumeAfterEditor = false;
	bool g_startFilmRequested = false;
	enum CameraKey { CameraLeft, CameraRight, CameraDown, CameraUp, CameraBack, CameraForward, CameraFast };
	std::array<bool, CameraFast + 1> g_cameraKeys{};
	bool g_cameraDragging = false;
	POINT g_cameraMouse{};
	CinematicMenu::Action g_pressedMenuAction = CinematicMenu::Action::None;
	std::wstring g_capturePath;
	bool g_unattended = false;
	bool g_fixedInternalSize = false;
	bool g_limitPreviewSize = false;
	bool g_borderlessOutput = false;
	WINDOWPLACEMENT g_windowedPlacement{sizeof(WINDOWPLACEMENT)};
	LONG_PTR g_windowedStyle = WS_OVERLAPPEDWINDOW;
	bool g_iceExportActive = false;
	bool g_profileCaptionEnabled = false;
	HWND g_performanceWindow = nullptr;
	std::vector<double> g_gpuHistory;
	std::uint64_t g_performanceFrame = 0;
	// タイトルは森林を長く見せて、雲海と嵐を短く挟む。
	// 川辺の静けさから広がり、緊張感へ移って、また森林に戻る約48秒の巡り。
	constexpr UINT PlaybackRate = 60;
	unsigned g_displayModeRevision = 0;
	constexpr double TitleForestSeconds = 36.0;
	constexpr double TitleCloudSeconds = 6.0;
	constexpr double TitleRainSeconds = 6.0;
	constexpr double TitleLoopSeconds = TitleForestSeconds + TitleCloudSeconds + TitleRainSeconds;
	constexpr double TitleExitSeconds = 0.65;

	constexpr double MeasuredTitleSeconds = TitleLoopSeconds + 2.0;

	// 重い場面を目で追えるよう、GPU時間を別窓に小さく出す。
	// 本編の画面には混ぜたくないので、計測表示はここに閉じ込める。
	LRESULT CALLBACK PerformanceWindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
	{
		switch (message)
		{
		case WM_CREATE:
			SetTimer(window, 1, 100, nullptr);
			return 0;
		case WM_TIMER:

			if (const auto* sample = g_renderer ? g_renderer->LatestProfile() : nullptr;
				sample && sample->gpuAvailable && sample->metadata.frameNumber != g_performanceFrame)
			{
				g_performanceFrame = sample->metadata.frameNumber;
				if (g_gpuHistory.size() == 120) g_gpuHistory.erase(g_gpuHistory.begin());
				g_gpuHistory.push_back(sample->gpuFrameMs);
				InvalidateRect(window, nullptr, FALSE);
			}
			return 0;
		case WM_PAINT:
		{
			PAINTSTRUCT ps{};
			const auto dc = BeginPaint(window, &ps);
			RECT bounds{};
			GetClientRect(window, &bounds);
			SetDCBrushColor(dc, RGB(19,25,34));
			FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
			SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
			SetBkMode(dc, TRANSPARENT);
			SetTextColor(dc, RGB(225,235,244));
			std::wostringstream label;
			label << std::fixed << std::setprecision(2);
			if (const auto* sample = g_renderer ? g_renderer->LatestProfile() : nullptr; sample && sample->gpuAvailable)
				label << L"GPU " << sample->gpuFrameMs << L" ms   CPU "
					<< sample->metadata.cpuRecordMs + sample->metadata.cpuUpdateMs << L" ms   Frame "
					<< sample->metadata.loopIntervalMs << L" ms";
			else label << L"Waiting for GPU timestamps";
			const auto text = label.str();
			TextOutW(dc, 16, 15, text.c_str(), static_cast<int>(text.size()));
			const double budget = 1000.0 / PlaybackRate;
			const double ceiling = g_gpuHistory.empty() ? budget*2 :
				std::max(budget*2, *std::max_element(g_gpuHistory.begin(), g_gpuHistory.end()));
			const LONG bottom = std::max(61L,bounds.bottom-24);
			const LONG width = std::max(1L,bounds.right-32);
			const auto y = [&](double milliseconds)
			{

				const double graphHeight = bottom - 60;
				const double graphPixels = graphHeight * milliseconds / ceiling;
				return bottom - std::lround(graphPixels);
			};
			SelectObject(dc, GetStockObject(DC_PEN));
			SetDCPenColor(dc, RGB(216,147,75));
			MoveToEx(dc, 16, y(budget), nullptr);
			LineTo(dc, 16+width, y(budget));
			constexpr wchar_t budgetLabel[] = L"16.67 ms / 60 FPS";
			TextOutW(dc, 16, y(budget)-18, budgetLabel, static_cast<int>(std::size(budgetLabel)-1));
			SetDCPenColor(dc, RGB(104,210,193));
			for (std::size_t i = 0; i < g_gpuHistory.size(); ++i)
			{
				const LONG x = 16 + static_cast<LONG>(i)*width/119;
				if (i == 0) MoveToEx(dc,x,y(g_gpuHistory[i]),nullptr);
				else LineTo(dc,x,y(g_gpuHistory[i]));
			}
			EndPaint(window, &ps);
			return 0;
		}
		case WM_KEYDOWN:
			if (wParam == VK_F3 || wParam == VK_ESCAPE) { DestroyWindow(window); return 0; }
			break;
		case WM_DESTROY:
			g_performanceWindow = nullptr;
			if (g_renderer) g_renderer->SetProfilerEnabled(g_profileCaptionEnabled);
			return 0;
		}
		return DefWindowProcW(window, message, wParam, lParam);
	}

	// 性能窓は必要なときだけ開く。閉じたら計測も止めて、通常再生に戻す。
	void TogglePerformanceWindow(HWND owner)
	{

		if (g_performanceWindow) { DestroyWindow(g_performanceWindow); return; }
		const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(owner, GWLP_HINSTANCE));
		constexpr wchar_t className[] = L"FragmentsPerformance";
		WNDCLASSW wc{};
		wc.lpfnWndProc = PerformanceWindowProcedure;
		wc.hInstance = instance;
		wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
		wc.lpszClassName = className;
		if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
		g_gpuHistory.clear();
		g_performanceFrame = 0;
		g_performanceWindow = CreateWindowExW(WS_EX_TOOLWINDOW, className, L"Performance / F3",
			WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT, 600, 310,
			owner, nullptr, instance, nullptr);
		if (g_performanceWindow) g_renderer->SetProfilerEnabled(true);
	}
	bool g_liveProfileActive = false;
	std::array<double, 60> g_profileLoopIntervals{};
	size_t g_profileLoopCount = 0;
	size_t g_profileLoopCursor = 0;
	std::uint64_t g_profileCaptionFirstFrame = 0;
	void ReportApplicationError(const std::exception& error);

	// プレビューだけ描画を抑える。窓の大きさと内部解像度を分けて、重さで見た目確認が止まらないようにする。
	std::pair<UINT, UINT> PlaybackRenderSize(UINT width, UINT height)
	{
		constexpr UINT previewWidth = 1920;
		constexpr UINT previewHeight = 1080;
		if (!g_limitPreviewSize || (width <= previewWidth && height <= previewHeight))
			return {width, height};

		const double widthScale = static_cast<double>(previewWidth) / width;
		const double heightScale = static_cast<double>(previewHeight) / height;
		const double scale = std::min(widthScale, heightScale);
		return {std::max(1u, static_cast<UINT>(width * scale)),
			std::max(1u, static_cast<UINT>(height * scale))};
	}

	// タイトルは枠なしで見せたい。ただし戻すときに元の窓へ帰れるよう、位置とスタイルを先に覚える。
	void SetBorderlessOutput(HWND window, bool enabled)
	{
		if (g_borderlessOutput == enabled) return;
		if (enabled)
		{
			MONITORINFO display{sizeof(MONITORINFO)};
			if (!GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &display) ||
				!GetWindowPlacement(window, &g_windowedPlacement)) return;
			g_windowedStyle = GetWindowLongPtrW(window, GWL_STYLE);
			if (g_windowedPlacement.showCmd == SW_HIDE) g_windowedPlacement.showCmd = SW_SHOWNORMAL;

			SetWindowLongPtrW(window, GWL_STYLE, (g_windowedStyle & ~WS_OVERLAPPEDWINDOW) | WS_POPUP);
			const RECT bounds = display.rcMonitor;
			if (!SetWindowPos(window, nullptr, bounds.left, bounds.top,
				bounds.right - bounds.left, bounds.bottom - bounds.top,
				SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOZORDER))
			{
				SetWindowLongPtrW(window, GWL_STYLE, g_windowedStyle);
				return;
			}
		}
		else
		{

			SetWindowLongPtrW(window, GWL_STYLE, g_windowedStyle | WS_VISIBLE);
			SetWindowPlacement(window, &g_windowedPlacement);
			SetWindowPos(window, nullptr, 0, 0, 0, 0,
				SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE | SWP_NOSIZE);
		}
		g_borderlessOutput = enabled;
		++g_displayModeRevision;
	}

	// 再生のリズムを守る担当。描画が速くても遅くても、映像の進み方がばらつかないようにする。
	class InteractiveFramePacer final
	{
	public:
		InteractiveFramePacer(bool enabled, HWND window, HANDLE presentReady)
			: m_window(window), m_presentReady(presentReady)
		{
			if (!enabled) return;

			m_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
				TIMER_MODIFY_STATE | SYNCHRONIZE);
			if (!m_timer) throw std::runtime_error("Could not create the playback frame timer.");

			DWORD playbackIndex = 0;
			m_playbackTask = AvSetMmThreadCharacteristicsW(L"Playback", &playbackIndex);
		}
		~InteractiveFramePacer()
		{
			if (m_playbackTask) AvRevertMmThreadCharacteristics(m_playbackTask);
			if (m_timer) CloseHandle(m_timer);
		}
		InteractiveFramePacer(const InteractiveFramePacer&) = delete;
		InteractiveFramePacer& operator=(const InteractiveFramePacer&) = delete;
		bool UsesPlaybackScheduling() const { return m_playbackTask != nullptr; }
		double DeadlineLatenessMs() const { return m_deadlineLatenessMs; }
		double TakePresentQueueWaitMs() { return std::exchange(m_presentQueueWaitMs, 0.0); }
		UINT PresentInterval() const { return m_presentInterval; }
		UINT DisplayRefreshHz() const { return m_usingDisplayPacing ? m_displayRefreshHz : 0; }


		bool Wait()
		{
			if (!m_timer) return true;
			const bool visible = IsWindowVisible(m_window) && !IsIconic(m_window);
			if (m_presentReady && visible && g_borderlessOutput && !g_sceneMap.IsOpen() && !g_performanceWindow)
			{
				UpdateDisplayMode();
				if (m_displayRefreshHz)
				{
					if (!WaitForPresentSlot()) return false;

					m_refreshRemainder += m_displayRefreshHz;
					m_presentInterval = m_refreshRemainder / PlaybackRate;
					m_refreshRemainder %= PlaybackRate;
					m_deadlineLatenessMs = 0.0;
					m_usingDisplayPacing = true;
					return true;
				}
			}
			if (m_usingDisplayPacing)
			{

				m_usingDisplayPacing = false;
				m_epoch = Clock::now();
				m_nextFrame = 0;
			}
			m_presentInterval = 1;
			constexpr double rate = static_cast<double>(PlaybackRate);
			for (;;)
			{
				const auto now = Clock::now();
				const auto frameOffset = std::chrono::duration<double>(static_cast<double>(m_nextFrame) / rate);
				const auto deadline = m_epoch + std::chrono::duration_cast<Clock::duration>(frameOffset);
				if (now >= deadline)
				{
					if (m_presentReady && visible && !WaitForPresentSlot()) return false;
					const auto readyTime = Clock::now();
					m_deadlineLatenessMs = std::chrono::duration<double, std::milli>(readyTime - deadline).count();

					const auto secondsLate = std::chrono::duration<double>(readyTime - deadline).count();
					if (secondsLate >= 1.0 / rate)
					{
						m_epoch = readyTime;
						m_nextFrame = 1;
					}
					else ++m_nextFrame;
					return true;
				}

				const auto remainingNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count();
				const auto timerTicks = (remainingNanoseconds + 99) / 100;
				LARGE_INTEGER due{};
				due.QuadPart = -std::max<std::int64_t>(1, timerTicks);
				if (!SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE))
					throw std::runtime_error("Could not schedule the playback frame timer.");
				const DWORD result = MsgWaitForMultipleObjectsEx(1, &m_timer, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
				if (result == WAIT_OBJECT_0 + 1) return false;
				if (result != WAIT_OBJECT_0) throw std::runtime_error("Could not wait for the playback frame timer.");
			}
		}

	private:
		bool WaitForPresentSlot()
		{

			const auto waitBegin = Clock::now();
			const DWORD result = MsgWaitForMultipleObjectsEx(1, &m_presentReady, INFINITE,
				QS_ALLINPUT, MWMO_INPUTAVAILABLE);
			m_presentQueueWaitMs += std::chrono::duration<double, std::milli>(Clock::now() - waitBegin).count();
			if (result == WAIT_OBJECT_0 + 1) return false;
			if (result != WAIT_OBJECT_0) throw std::runtime_error("Could not wait for the presentation queue.");
			return true;
		}

		void UpdateDisplayMode()
		{
			const HMONITOR monitor = MonitorFromWindow(m_window, MONITOR_DEFAULTTONEAREST);
			if (monitor == m_monitor && m_modeRevision == g_displayModeRevision) return;
			m_monitor = monitor;
			m_modeRevision = g_displayModeRevision;
			m_refreshRemainder = 0;
			m_displayRefreshHz = 0;
			MONITORINFOEXW info{};
			info.cbSize = sizeof(info);
			DEVMODEW mode{};
			mode.dmSize = sizeof(mode);
			if (GetMonitorInfoW(monitor, &info) && EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode))
			{

				const UINT refreshHz = std::max(PlaybackRate, static_cast<UINT>(mode.dmDisplayFrequency));
				if (mode.dmDisplayFrequency >= PlaybackRate - 1 && refreshHz <= 4 * PlaybackRate)
					m_displayRefreshHz = refreshHz;
			}
		}

		using Clock = std::chrono::steady_clock;
		HWND m_window;
		HANDLE m_presentReady;
		HANDLE m_timer = nullptr;
		HANDLE m_playbackTask = nullptr;
		HMONITOR m_monitor = nullptr;
		unsigned m_modeRevision = 0;
		UINT m_displayRefreshHz = 0;
		UINT m_refreshRemainder = 0;
		UINT m_presentInterval = 1;
		bool m_usingDisplayPacing = false;
		Clock::time_point m_epoch = Clock::now();
		std::uint64_t m_nextFrame = 0;
		double m_deadlineLatenessMs = 0.0;
		double m_presentQueueWaitMs = 0.0;
	};

	// 素材の場所は実行ファイル基準で探す。起動するフォルダに左右されると、配った先で音だけ消える。
	std::filesystem::path AudioFolder()
	{

		wchar_t executable[MAX_PATH]{};
		const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
		if (length == 0 || length >= MAX_PATH) throw std::runtime_error("Could not locate audio assets.");
		return std::filesystem::path(executable).parent_path() / L"Assets" / L"Audio";
	}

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

	// 氷の場面を1コマずつ書き出す。実時間で再生せず、時刻を固定して進めるので、重くても欠けずに残せる。
	void RunIceExport(const std::filesystem::path& requestedFolder, unsigned frameCount,
		QualityPreset quality, bool transitionsEnabled)
	{
		constexpr unsigned fps = 60;
		const auto folder = std::filesystem::absolute(requestedFolder).lexically_normal();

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

	// 窓の題名に状態を出す。画面を汚さずに、今どこを再生していて何が重いか分かるようにする。
	void UpdateWindowCaption(HWND window, const SequenceFrame& frame)
	{

		std::wostringstream caption;
		if (g_titleMode) return;
		caption << WindowTitle << L" | " << CinematicSequence::StageName(frame.stage);
		if (!g_unattended)
		{
			if (g_profileCaptionEnabled && g_renderer)
			{
				double intervalTotal = 0.0;
				for (size_t index = 0; index < g_profileLoopCount; ++index) intervalTotal += g_profileLoopIntervals[index];
				if (intervalTotal > 0.0)
					caption << L" | Loop FPS " << std::fixed << std::setprecision(1)
						<< 1000.0 * static_cast<double>(g_profileLoopCount) / intervalTotal;
				const auto* profile = g_renderer->LatestProfile();
				if (profile && profile->metadata.frameNumber >= g_profileCaptionFirstFrame)
				{
					const auto device = g_renderer->ProfileDeviceInfo();
					caption << L" | " << std::wstring(device.adapterName.begin(), device.adapterName.end())
						<< L" | " << device.width << L'x' << device.height;
					caption << L" | CPU " << std::fixed << std::setprecision(2)
						<< profile->metadata.cpuUpdateMs + profile->metadata.cpuRecordMs << L" ms";
					if (profile->gpuAvailable)
					{
						caption << L" | GPU " << profile->gpuFrameMs << L" ms";
						const GpuProfiler::PassTiming* heaviest = nullptr;
						for (const auto& pass : profile->passes)
						{

							if (pass.name == "Shadow" || pass.name == "Cloud") continue;
							if (!heaviest || pass.gpuMs > heaviest->gpuMs) heaviest = &pass;
						}
						if (heaviest && heaviest->gpuMs > 3.0)
							caption << L" | Heavy: " << std::wstring(heaviest->name.begin(), heaviest->name.end())
								<< L' ' << heaviest->gpuMs << L" ms";
						if (profile->gpuFrameMs > 1000.0 / 60.0) caption << L" | GPU over 60 FPS budget";
					}
					else caption << L" | GPU timing unavailable";
				}
				else caption << L" | GPU collecting";
			}
		}
		if (frame.stage >= CinematicStage::Ice && frame.stage < CinematicStage::End)
		{
			caption << L" | " << std::fixed << std::setprecision(1)
				<< (g_sequence.ForestOnly() ? frame.stageTime : frame.elapsed) << L" / "
				<< (g_sequence.ForestOnly() ? CinematicSequence::SceneDuration : CinematicSequence::TotalDuration) << L" s";
			if (g_sequence.ForestOnly()) caption << L" | Forest preview loop";
			caption << (frame.playing ? L" | Space: Pause | Left/Right: Seek"
				: L" | Paused | Right-drag: Look | WASD / Q E: Move | Space: Resume");
		}
		else if (frame.stage == CinematicStage::End)
		{
			caption << L" | Enter: Replay | Esc: Exit";
		}
		if (!g_unattended) caption << L" | P: Profiler | F2: Scene editor";
		SetWindowTextW(window, caption.str().c_str());
	}

	// 一時停止中だけ自由カメラで見回せる。再生に戻るときは元のカメラへ帰すので、映像の流れを壊さない。
	void ReleaseCameraInput(HWND window)
	{

		g_cameraKeys.fill(false);
		if (g_cameraDragging && GetCapture() == window) ReleaseCapture();
		g_cameraDragging = false;
	}

	void UpdateCameraMode(HWND window)
	{
		ReleaseCameraInput(window);
		const auto frame = g_sequence.CurrentFrame();

		const bool insideFilm = frame.stage >= CinematicStage::Ice && frame.stage < CinematicStage::End;
		g_freeCameraActive = !frame.playing && insideFilm;
		if (g_freeCameraActive) g_freeCamera.Anchor(frame.camera);
	}

	bool SetCameraKey(WPARAM key, bool pressed)
	{

		constexpr std::array<WPARAM, CameraFast + 1> keys{'A', 'D', 'Q', 'E', 'S', 'W', VK_SHIFT};
		const auto found = std::find(keys.begin(), keys.end(), key);
		if (found == keys.end()) return false;
		g_cameraKeys[found - keys.begin()] = pressed;
		return true;
	}

	const CameraState* UpdateInspectionCamera(float seconds)
	{
		if (!g_freeCameraActive) return nullptr;
		const auto axis = [](CameraKey positive, CameraKey negative)
		{
			return static_cast<float>(g_cameraKeys[positive]) - static_cast<float>(g_cameraKeys[negative]);
		};

		const float strafe = axis(CameraRight, CameraLeft);
		const float rise = axis(CameraUp, CameraDown);
		const float advance = axis(CameraForward, CameraBack);
		g_freeCamera.Move(strafe, rise, advance, seconds, g_cameraKeys[CameraFast]);
		return &g_freeCamera.State();
	}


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

	// 終わったあとの再生は、時刻もカメラも最初へ戻してから始める。
	void ReplayFilm(HWND window)
	{

		g_sequence.Replay();
		UpdateCameraMode(window);
		g_resumePlayback = true;
	}

	CinematicMenu::Action MenuActionAt(HWND window, int x, int y)
	{
		RECT client{};
		if (g_liveProfileActive || !g_renderer || !g_renderer->HasCinematicMenu() || !GetClientRect(window, &client) ||
			client.right <= 0 || client.bottom <= 0) return CinematicMenu::Action::None;

		const float u = static_cast<float>(x) / client.right;
		const float v = static_cast<float>(y) / client.bottom;
		const auto page = CinematicMenu::PageFor(g_sequence.CurrentFrame().stage);
		return CinematicMenu::Hit(page, u, v, g_renderer->RenderAspect());
	}


	// 編集に入るときはタイトルを抜けて本編側へ寄せる。見ていた森林の続きから触れるようにする。
	void OpenSceneEditor(HWND window)
	{
		if (g_sceneMap.IsOpen()) return;
		if (g_titleMode)
		{
			try { g_sceneLayout.Load(SceneLayout::StoragePath()); }
			catch (const std::exception& error)
			{
				MessageBoxA(window, error.what(), "Could not read the scene layout", MB_OK | MB_ICONWARNING);
			}
		}
		if (g_titleMode || g_sequence.ForestOnly())
		{
			const auto stage = g_sequence.CurrentFrame().stage;
			g_titleMode = false;
			g_startFilmRequested = false;
			g_renderer->SetTitlePresentation(false);
			g_sequence.SetForestOnly(false);
			g_sequence.Start();
			if (stage == CinematicStage::Forest)
				g_sequence.SeekBy(CinematicSequence::SceneDuration + 7.5f);
		}

		g_resumeAfterEditor = g_sequence.CurrentFrame().playing;
		g_renderer->SetSceneLayout(g_sceneLayout);
		g_sceneMap.Toggle(window, *g_renderer, g_sequence, g_sceneLayout);
		g_editorMode = g_sceneMap.IsOpen();
		if (!g_editorMode) g_resumeAfterEditor = false;
		UpdateCameraMode(window);
	}

	// 入力の受け口。タイトル中はEnterで本編へ、それ以外は再生操作と確認用キーに分ける。
	LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
	{
		switch (message)
		{
		case SceneMapWindow::ClosedMessage:

			if (!g_sceneMap.IsOpen() && g_editorMode)
			{
				g_editorMode = false;
				const auto frame = g_sequence.CurrentFrame();
				if (g_resumeAfterEditor && !frame.playing && frame.stage != CinematicStage::End)
				{
					g_sequence.TogglePause();
					g_resumePlayback = true;
				}
				g_resumeAfterEditor = false;
			}
			UpdateCameraMode(window);
			return 0;
		case SceneMapWindow::StageChangedMessage:
			UpdateCameraMode(window);
			return 0;
		case WM_DISPLAYCHANGE:
			++g_displayModeRevision;
			break;
		case WM_SIZE:
			if (g_renderer && !g_fixedInternalSize && wParam != SIZE_MINIMIZED)
			{
				const UINT width = LOWORD(lParam);
				const UINT height = HIWORD(lParam);
				if (width > 0 && height > 0)
				{
					const auto [renderWidth, renderHeight] = PlaybackRenderSize(width, height);
					g_renderer->Resize(renderWidth, renderHeight);
				}
			}
			return 0;
		case WM_SETCURSOR:
			if (LOWORD(lParam) == HTCLIENT)
			{
				POINT cursor{};
				if (GetCursorPos(&cursor) && ScreenToClient(window, &cursor) &&
					MenuActionAt(window, cursor.x, cursor.y) != CinematicMenu::Action::None)
				{
					SetCursor(LoadCursorW(nullptr, IDC_HAND));
					return TRUE;
				}
			}
			break;
		case WM_LBUTTONDOWN:
			g_pressedMenuAction = MenuActionAt(window, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
			if (g_pressedMenuAction == CinematicMenu::Action::None) break;
			SetCapture(window);
			return 0;
		case WM_CAPTURECHANGED:
			g_pressedMenuAction = CinematicMenu::Action::None;
			g_cameraDragging = false;
			break;
		case WM_KILLFOCUS:
		case WM_CANCELMODE:
			ReleaseCameraInput(window);
			break;
		case WM_RBUTTONDOWN:
			if (!g_freeCameraActive || (g_sceneMap.IsOpen() && !g_editorMode)) break;
			g_cameraMouse = {GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
			g_cameraDragging = true;
			SetCapture(window);
			return 0;
		case WM_MOUSEMOVE:
			if (!g_cameraDragging) break;
			{
				const POINT mouse{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
				g_freeCamera.Look(static_cast<float>(mouse.x - g_cameraMouse.x),
					static_cast<float>(mouse.y - g_cameraMouse.y));
				g_cameraMouse = mouse;
			}
			return 0;
		case WM_RBUTTONUP:
			if (!g_cameraDragging) break;
			g_cameraDragging = false;
			if (GetCapture() == window) ReleaseCapture();
			return 0;
		case WM_LBUTTONUP:
		{
			if (g_titleMode) return 0;
			const auto pressed = g_pressedMenuAction;
			if (pressed == CinematicMenu::Action::None) break;
			g_pressedMenuAction = CinematicMenu::Action::None;
			if (GetCapture() == window) ReleaseCapture();
			if (pressed != MenuActionAt(window, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam))) break;
			switch (pressed)
			{
			case CinematicMenu::Action::Replay: ReplayFilm(window); return 0;
			case CinematicMenu::Action::Exit: DestroyWindow(window); return 0;
			case CinematicMenu::Action::None: break;
			}
			break;
		}
		case WM_KEYUP:
			if (g_freeCameraActive && SetCameraKey(wParam, false)) return 0;
			break;
		case WM_SYSKEYUP:
			if (g_freeCameraActive) SetCameraKey(wParam, false);
			break;
		case WM_KEYDOWN:

			if (wParam == VK_F11 && g_renderer && !g_unattended && !g_liveProfileActive)
			{
				if (!(lParam & (1LL << 30))) SetBorderlessOutput(window, !g_borderlessOutput);
				return 0;
			}
			if (wParam == VK_F3 && g_renderer && !g_unattended && !g_liveProfileActive)
			{
				if (!(lParam & (1LL << 30))) TogglePerformanceWindow(window);
				return 0;
			}
			if (wParam == VK_F2 && g_renderer && !g_unattended && !g_liveProfileActive)
			{
				if (!(lParam & (1LL << 30))) OpenSceneEditor(window);
				return 0;
			}
			if (g_titleMode && wParam != VK_ESCAPE)
			{
				if (wParam == VK_RETURN && !(lParam & (1LL << 30)))
				{
					g_startFilmRequested = true;
				}
				return 0;
			}
			if (g_iceExportActive) return 0;

			if ((lParam & (1LL << 30)) && (wParam == VK_RETURN || wParam == VK_SPACE || wParam == 'R' || wParam == 'P')) return 0;
			if (wParam == 'P' && g_renderer && !g_unattended)
			{
				g_profileCaptionEnabled = !g_profileCaptionEnabled;
				g_profileLoopCount = g_profileLoopCursor = 0;
				const auto* previous = g_renderer->LatestProfile();
				g_profileCaptionFirstFrame = previous ? previous->metadata.frameNumber + 1 : 0;
				if(!g_liveProfileActive)g_renderer->SetProfilerEnabled(g_performanceWindow || g_profileCaptionEnabled);
				return 0;
			}

			if (g_liveProfileActive && wParam != VK_ESCAPE) return 0;
			if (wParam == VK_BACK && g_renderer && !g_unattended)
			{
				if (lParam & (1LL << 30)) return 0;
				g_sceneMap.Toggle(window, *g_renderer, g_sequence, g_sceneLayout);
				UpdateCameraMode(window);
				return 0;
			}
			if (g_sceneMap.IsOpen() && (wParam == VK_SPACE || wParam == VK_LEFT ||
				wParam == VK_RIGHT || wParam == 'R' || wParam == VK_RETURN)) return 0;
			if (g_freeCameraActive && (!g_sceneMap.IsOpen() || g_editorMode) && SetCameraKey(wParam, true)) return 0;
			if (wParam == VK_RETURN)
			{
				if (g_sequence.CurrentFrame().stage == CinematicStage::End) ReplayFilm(window);
				return 0;
			}
			if (wParam == VK_SPACE)
			{
				g_sequence.TogglePause();
				UpdateCameraMode(window);
				g_resumePlayback = g_sequence.CurrentFrame().playing;
				return 0;
			}
			if (wParam == VK_LEFT || wParam == VK_RIGHT)
			{
				g_sequence.SeekBy(wParam == VK_LEFT ? -1.0f : 1.0f);
				UpdateCameraMode(window);
				return 0;
			}
			if (wParam == 'R')
			{
				ReplayFilm(window);
				return 0;
			}
			if (wParam >= '1' && wParam <= '3' && g_renderer)
			{
				g_renderer->SetQuality(static_cast<QualityPreset>(wParam - '1'));
				return 0;
			}
			if (wParam == VK_ESCAPE)
			{
				DestroyWindow(window);
				return 0;
			}
			if (wParam == VK_F12 && g_renderer)
			{
				try
				{
					const std::wstring capturePath = PortfolioCapturePath();
					g_renderer->CaptureFrameToPng(capturePath.c_str());
				}
				catch (const std::exception& error)
				{
					ReportApplicationError(error);
				}
				return 0;
			}
			break;
		case WM_DESTROY:
			if (g_performanceWindow) DestroyWindow(g_performanceWindow);
			g_sceneMap.Close();
			PostQuitMessage(0);
			return 0;
		default:
			return DefWindowProcW(window, message, wParam, lParam);
		}
		return DefWindowProcW(window, message, wParam, lParam);
	}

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

	// 起動で落ちたら理由を残す。何も出ずに閉じるのが一番直しにくい。
	void ReportApplicationError(const std::exception& error)
	{

		std::ofstream log("startup-error.txt", std::ios::out | std::ios::trunc);
		log << error.what();
		log.close();
		if (!g_unattended) MessageBoxA(nullptr, error.what(), "FRAGMENTS could not start", MB_OK | MB_ICONERROR);
	}
}

// 引数で起動の仕方を選ぶ。何も付けなければタイトル、付けた場合は撮影や計測など確認用に回す。
int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int showCommand)
{

	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	const bool captureOnce = commandLine && wcscmp(commandLine, L"--capture-once") == 0;
	const bool capturePbr = commandLine && wcscmp(commandLine, L"--capture-pbr") == 0;
	const bool captureGBuffer = commandLine && wcscmp(commandLine, L"--capture-gbuffer") == 0;
	const bool renderSelfTest = commandLine && wcscmp(commandLine, L"--render-self-test") == 0;
	bool cloudSelfTest = false;
	bool iceSelfTest = false, iceCaptureSequence = false;
	std::filesystem::path iceEvidenceFolder;
	std::filesystem::path iceExportFolder;
	bool exportSubmission = false;
	unsigned iceExportFrames = 1080;
	bool iceExportFramesSeen = false;
	bool forestOnly = false, forestPreviewSelfTest = false;
	bool explicitTitle = false, explicitCinematic = false;
	bool windowed = false;
	bool waterFlowSelfTest = false, waterClockSeen = false;
	float waterClockOverride=-1.0f, waterFlowSpeed=WaterMaterial::FlowSpeed;
	std::filesystem::path waterFlowEvidence;
	bool legacyTestOrCaptureSeen = false;
	bool cloudCaptureSequence = false;
	std::filesystem::path cloudEvidenceFolder;
	std::filesystem::path menuEvidenceFolder;
	std::filesystem::path mapEvidenceFolder;
	bool captureCustom = false;
	bool captureStateCheck = false;
	bool gpuCapture = false;
	std::filesystem::path gpuCaptureTemplate;
	bool debugGBuffer = captureGBuffer;
	float captureTime = 20.0f;
	UINT lightMask = 7;
	QualityPreset quality = QualityPreset::Preview;
	bool shadowsEnabled = true;
	bool shadowDemo = false;
	bool bloomEnabled = true;
	bool dofEnabled = true;
	bool motionEnabled = true;
	bool postDemo = false;
	bool assetDemo = false;
	bool iblEnabled = true;
	bool contactAoEnabled = true;
	bool waterEnabled=true,waterRefractionEnabled=true;
	bool treeLodEnabled = true, treeShadowLodEnabled = true;
	bool sceneCullingEnabled = true, frontToBackEnabled = true;
	bool farTreeLodEnabled = true;
	bool shadowReceiverCullingEnabled = true;
	UINT waterView=0;
	UINT renderWidth=1280,renderHeight=720;
	bool explicitRenderSize = false;
	bool profileOptionSeen = false;
	bool profileFileProgress = true;
	DiagnosticReport::ProfileOptions profile;
	bool reflectionEnabled = true;
	bool particlesEnabled = true;
	bool iceTrailEnabled = true;
	bool fogEnabled = true;
	bool transitionEnabled = true;
	bool mute = false;
	std::filesystem::path bgmPath;
	std::wistringstream arguments(commandLine ? commandLine : L"");
	std::wstring option;
	// 確認用の指定をここで全部読む。本編の再生条件と混ざらないよう、入口で振り分ける。
	while (arguments >> option)
	{
		if (option == L"--export-submission") exportSubmission = true;
		else if (option == L"--export-ice")
		{
			std::wstring value;
			if (!iceExportFolder.empty() || !(arguments >> std::quoted(value,L'"',L'\x01')) || value.empty()) return 2;
			iceExportFolder = value;
		}
		else if (option == L"--export-frames")
		{
			std::wstring value;
			if (iceExportFramesSeen || !(arguments >> value) || value.empty() || value.size() > 4 ||
				value.find_first_not_of(L"0123456789") != std::wstring::npos) return 2;
			iceExportFrames = static_cast<unsigned>(std::stoul(value));
			if (iceExportFrames < 1 || iceExportFrames > 1080) return 2;
			iceExportFramesSeen = true;
		}
		else if (option == L"--ice-self-test") iceSelfTest = true;
		else if (option == L"--menu-self-test")
		{
			std::wstring value;
			if (!menuEvidenceFolder.empty() || !(arguments >> std::quoted(value, L'"', L'\x01')) || value.empty()) return 2;
			menuEvidenceFolder = std::filesystem::absolute(value);
		}
		else if (option == L"--scene-map-self-test")
		{
			std::wstring value;
			if (!mapEvidenceFolder.empty() || !(arguments >> std::quoted(value, L'"', L'\x01')) || value.empty()) return 2;
			mapEvidenceFolder = std::filesystem::absolute(value);
		}
		else if (option == L"--ice-frame-sequence") iceCaptureSequence = true;
		else if (option == L"--ice-evidence")
		{
			std::wstring value;
			if (!(arguments >> std::quoted(value,L'"',L'\x01')) || value.empty()) return 2;
			iceEvidenceFolder=std::filesystem::absolute(value);
		}
		else if(option==L"--water-flow-self-test")waterFlowSelfTest=true;
		else if(option==L"--water-flow-evidence")
		{
			std::wstring value;if(!(arguments>>std::quoted(value,L'"',L'\x01')) || value.empty())return 2;
			waterFlowEvidence=std::filesystem::absolute(value);
		}
		else if(option==L"--water-clock")
		{
			if(!(arguments>>waterClockOverride) || !std::isfinite(waterClockOverride) || waterClockOverride<0 || waterClockOverride>90)return 2;
			waterClockSeen=true;
		}
		else if(option==L"--water-flow-speed")
		{
			if(!(arguments>>waterFlowSpeed) || !std::isfinite(waterFlowSpeed) || waterFlowSpeed<0 || waterFlowSpeed>2)return 2;
		}
		else if (option == L"--cinematic") explicitCinematic = true;
		else if (option == L"--editor") g_editorMode = true;
		else if (option == L"--lichtung") explicitTitle = true;
		else if (option == L"--windowed") windowed = true;
		else if (option == L"--forest-only") forestOnly = true;
		else if (option == L"--hidden-full-film") profile.hiddenFullFilm = true;
		else if (option == L"--no-profile-progress") profileFileProgress = false;
		else if (option == L"--forest-preview-self-test") forestPreviewSelfTest = true;
		else if (option == L"--forest-live-profile" || option == L"--full-film-live-profile" ||
			option == L"--presentation-live-profile")
		{
			std::wstring value;
			if(!profile.csvPath.empty()||!(arguments>>std::quoted(value,L'"',L'\x01'))||value.empty())return 2;
			profile.csvPath = value;
			profile.livePlayback = true;
			profile.vsync = true;
			profile.fullFilm = option != L"--forest-live-profile";
			profile.includesTitle = option == L"--presentation-live-profile";
			profile.warmupFrames = 60;
			profile.measuredFrames = profile.fullFilm ? 0 : 3600;
			forestOnly = forestOnly || !profile.fullFilm;
		}
		else if (option == L"--cloud-self-test") cloudSelfTest = true;
		else if (option == L"--cloud-frame-sequence") cloudCaptureSequence = true;
		else if (option == L"--cloud-evidence")
		{
			std::wstring value;
			if (!(arguments >> std::quoted(value, L'"', L'\x01')) || value.empty()) return 2;
			cloudEvidenceFolder = std::filesystem::absolute(value);
		}
		else if (option == L"--profile")
		{
			std::wstring value;
			if (!profile.csvPath.empty() || !(arguments >> std::quoted(value, L'"', L'\x01')) || value.empty()) return 2;
			profile.csvPath = value;
		}
		else if (option == L"--profile-time")
		{
			profileOptionSeen = true;
			if (!(arguments >> profile.sequenceTime) || !std::isfinite(profile.sequenceTime) ||
				profile.sequenceTime < 0.0f || profile.sequenceTime > CinematicSequence::TotalDuration) return 2;
		}
		else if (option == L"--profile-warmup")
		{
			profileOptionSeen = true;
			if (!(arguments >> profile.warmupFrames) || profile.warmupFrames > 10000) return 2;
		}
		else if (option == L"--profile-frames")
		{
			profileOptionSeen = true;
			if (!(arguments >> profile.measuredFrames) || profile.measuredFrames < 1 || profile.measuredFrames > 100000) return 2;
		}
		else if (option == L"--profile-sync")
		{
			profileOptionSeen = true;
			std::wstring value;
			if (!(arguments >> value)) return 2;
			if (value == L"uncapped") profile.vsync = false;
			else if (value == L"vsync") profile.vsync = true;
			else return 2;
		}
		else if (option == L"--gpu-capture")
		{
			std::wstring path;
			if (!(arguments >> captureTime >> std::quoted(path,L'"',L'\x01')) || !std::isfinite(captureTime) || path.empty()) return 2;
			gpuCapture = captureCustom = true;
			gpuCaptureTemplate = path;
			g_capturePath = path+L".png";
		}
		else if (option == L"--capture")
		{
			if (!(arguments >> captureTime >> std::quoted(g_capturePath, L'"', L'\x01')) ||
				!std::isfinite(captureTime) || g_capturePath.empty()) return 2;
			captureCustom = true;
		}
		else if (option == L"--debug-gbuffer") debugGBuffer = true;
		else if (option == L"--capture-state-check") captureStateCheck = true;
		else if (option == L"--lights") { if (!(arguments >> lightMask) || lightMask > 7) return 2; }
		else if (option == L"--quality")
		{
			std::wstring value;
			arguments >> value;
			if (value == L"preview") quality = QualityPreset::Preview;
			else if (value == L"high") quality = QualityPreset::High;
			else if (value == L"cinematic") quality = QualityPreset::Cinematic;
			else return 2;
		}
		else if (option == L"--no-shadows") shadowsEnabled = false;
		else if (option == L"--shadow-demo") shadowDemo = true;
		else if (option == L"--no-bloom") bloomEnabled = false;
		else if (option == L"--no-dof") dofEnabled = false;
		else if (option == L"--no-motion") motionEnabled = false;
		else if (option == L"--post-demo") postDemo = true;
		else if (option == L"--asset-demo") assetDemo = true;
		else if (option == L"--no-ibl") iblEnabled = false;
		else if (option == L"--no-ao") contactAoEnabled = false;
		else if (option == L"--no-water") waterEnabled=false;
		else if (option == L"--no-refraction") waterRefractionEnabled=false;
		else if (option == L"--no-tree-lod") treeLodEnabled = treeShadowLodEnabled = false;
		else if (option == L"--no-tree-shadow-lod") treeShadowLodEnabled = false;
		else if (option == L"--no-scene-culling") sceneCullingEnabled = false;
		else if (option == L"--no-front-to-back") frontToBackEnabled = false;
		else if (option == L"--no-far-tree-lod") farTreeLodEnabled = false;
		else if (option == L"--no-shadow-receiver-culling") shadowReceiverCullingEnabled = false;
		else if (option == L"--water-view")
		{
			std::wstring name;if(!(arguments>>name))return 2;
			if(name==L"reflection")waterView=1;
			else if(name==L"refraction")waterView=2;
			else if(name==L"depth")waterView=3;
			else if(name==L"normal")waterView=4;
			else return 2;
		}
		else if (option == L"--size")
		{
			if(!(arguments>>renderWidth>>renderHeight)||renderWidth<320||renderWidth>7680||renderHeight<180||renderHeight>4320)return 2;
			explicitRenderSize = true;
		}
		else if (option == L"--no-reflection") reflectionEnabled = false;
		else if (option == L"--no-particles") particlesEnabled = false;
		else if (option == L"--no-trail") iceTrailEnabled = false;
		else if (option == L"--no-fog") fogEnabled = false;
		else if (option == L"--no-transition") transitionEnabled = false;
		else if (option == L"--mute") mute = true;
		else if (option == L"--bgm")
		{
			std::wstring value;
			if (!(arguments >> std::quoted(value, L'"', L'\x01')) || value.empty()) return 2;
			bgmPath = value;
		}
		else if (option==L"--capture-once" || option==L"--capture-pbr" || option==L"--capture-gbuffer" ||
			option==L"--render-self-test" || option==L"--sequence-self-test" || option==L"--audio-self-test" ||
			option==L"--asset-self-test") legacyTestOrCaptureSeen = true;
	}
	const bool capture = captureOnce || capturePbr || captureGBuffer || captureCustom;
	const bool profileEnabled = !profile.csvPath.empty();
	const bool noArguments = !commandLine ||
		std::wstring_view(commandLine).find_first_not_of(L" \t") == std::wstring_view::npos;
	// 無指定起動はタイトルから。最初に見せたいのは設定画面ではなく、森林の空気。
	g_titleMode = explicitTitle || noArguments || profile.includesTitle || exportSubmission;
	if (explicitTitle && (explicitCinematic || forestOnly || profile.livePlayback ||
		legacyTestOrCaptureSeen || captureStateCheck || forestPreviewSelfTest ||
		iceSelfTest || cloudSelfTest || waterFlowSelfTest || iceExportFramesSeen ||
		!iceExportFolder.empty() || !menuEvidenceFolder.empty() || !mapEvidenceFolder.empty())) return 2;
	double titleSeconds = captureCustom ? std::max(0.0f, captureTime) :
		profileEnabled && !profile.livePlayback ? std::max(0.0f, profile.sequenceTime) : 0.0;
	if (!profileEnabled && !profileFileProgress) return 2;

	const bool iceExport = !iceExportFolder.empty();
	const bool menuSelfTest = !menuEvidenceFolder.empty();
	const bool mapSelfTest = !mapEvidenceFolder.empty();
	forestOnly = forestOnly || forestPreviewSelfTest;
	if (mapSelfTest && (menuSelfTest || capture || renderSelfTest || profileEnabled || forestOnly ||
		iceExport || iceSelfTest || cloudSelfTest || waterFlowSelfTest || shadowDemo || postDemo ||
		assetDemo || legacyTestOrCaptureSeen || std::filesystem::exists(mapEvidenceFolder))) return 2;
	if (menuSelfTest && (capture || renderSelfTest || profileEnabled || forestOnly || iceExport || iceSelfTest ||
		cloudSelfTest || waterFlowSelfTest || gpuCapture || debugGBuffer || shadowDemo || postDemo || assetDemo ||
		waterView != 0 || legacyTestOrCaptureSeen || !transitionEnabled || renderWidth != 1280 || renderHeight != 720)) return 2;
	if ((iceExportFramesSeen && !iceExport) ||
		(iceExport && (capture || captureStateCheck || renderSelfTest || profileEnabled || profileOptionSeen ||
			iceSelfTest || iceCaptureSequence || !iceEvidenceFolder.empty() || cloudSelfTest || cloudCaptureSequence ||
			!cloudEvidenceFolder.empty() || forestOnly || waterFlowSelfTest || !waterFlowEvidence.empty() || waterClockSeen ||
			legacyTestOrCaptureSeen || debugGBuffer || shadowDemo || postDemo || assetDemo || waterView != 0 || !bgmPath.empty()))) return 2;
	if ((!iceEvidenceFolder.empty() && !iceSelfTest) ||
		(iceCaptureSequence && (!iceSelfTest || iceEvidenceFolder.empty())) ||
		(iceSelfTest && (capture || renderSelfTest || cloudSelfTest || profileEnabled || profileOptionSeen || legacyTestOrCaptureSeen ||
			forestOnly || waterFlowSelfTest || waterClockSeen || debugGBuffer || shadowDemo || postDemo || assetDemo ||
			!particlesEnabled || !iceTrailEnabled))) return 2;
	if(waterClockSeen && !capture && !profileEnabled)return 2;
	if(!waterFlowEvidence.empty() && !waterFlowSelfTest)return 2;
	if(waterFlowSelfTest && (capture || captureStateCheck || profileEnabled || profileOptionSeen || forestOnly ||
		cloudSelfTest || renderSelfTest || legacyTestOrCaptureSeen || debugGBuffer || shadowDemo || postDemo || assetDemo ||
		!waterEnabled || waterClockSeen || waterFlowSpeed<=0))return 2;
	if (profile.livePlayback&&(profileOptionSeen||forestPreviewSelfTest||gpuCapture))return 2;
	if (profile.hiddenFullFilm && !profile.fullFilm) return 2;
	if (profile.fullFilm && (forestOnly || legacyTestOrCaptureSeen || debugGBuffer || shadowDemo ||
		postDemo || assetDemo || waterView != 0 || waterClockSeen)) return 2;
	if (forestOnly && (capture || captureStateCheck || (profileEnabled&&!profile.livePlayback) || profileOptionSeen || renderSelfTest ||
		cloudSelfTest || debugGBuffer || shadowDemo || postDemo || assetDemo || legacyTestOrCaptureSeen)) return 2;
	if ((profileOptionSeen && !profileEnabled) || (profileEnabled && (capture || renderSelfTest || cloudSelfTest))) return 2;
	if ((!cloudEvidenceFolder.empty() && !cloudSelfTest) ||
		(cloudCaptureSequence && (!cloudSelfTest || cloudEvidenceFolder.empty())) ||
		(cloudSelfTest && (capture || renderSelfTest || debugGBuffer || shadowDemo || postDemo || assetDemo))) return 2;
	if (profileEnabled && !explicitRenderSize)
	{

		switch (quality)
		{
		case QualityPreset::High: renderWidth = 2560; renderHeight = 1440; break;
		case QualityPreset::Cinematic: renderWidth = 3840; renderHeight = 2160; break;
		default: renderWidth = 1920; renderHeight = 1080; break;
		}
	}
	if (captureStateCheck && (!captureCustom || gpuCapture)) return 2;
	// 人が触らない起動かどうかを先に決める。撮影や計測で窓や音が勝手に出ないようにするため。
	const bool runVisualSelfTest = renderSelfTest || cloudSelfTest || iceSelfTest ||
		forestPreviewSelfTest || waterFlowSelfTest;
	const bool runInputSelfTest = menuSelfTest || mapSelfTest;
	const bool renderWithoutInteraction = capture || runVisualSelfTest || iceExport || exportSubmission || runInputSelfTest;
	const bool profileWithoutInteraction = profileEnabled && !profile.livePlayback;
	g_unattended = renderWithoutInteraction || profileWithoutInteraction || profile.hiddenFullFilm;


	g_fixedInternalSize = capture || cloudSelfTest || iceSelfTest || forestPreviewSelfTest || waterFlowSelfTest ||
		profileEnabled || explicitRenderSize || iceExport || menuSelfTest;
	g_limitPreviewSize = !g_unattended && !explicitRenderSize && !profileEnabled && quality == QualityPreset::Preview;
	g_liveProfileActive=profile.livePlayback;
	g_iceExportActive = iceExport;
	if (commandLine && wcscmp(commandLine, L"--sequence-self-test") == 0)
	{
		return RunSequenceSelfTest();
	}
	if (commandLine && wcscmp(commandLine, L"--audio-self-test") == 0)
	{
		try { return AudioSystem::RunSelfTest(AudioFolder()); }
		catch (const std::exception& error) { g_unattended = true; ReportApplicationError(error); return 1; }
	}
	if (commandLine && wcscmp(commandLine, L"--asset-self-test") == 0)
	{
		try {return RunProductionAssetSelfTest();}
		catch(const std::exception& error) {g_unattended=true;ReportApplicationError(error);return 1;}
	}

	// 窓を作る。タイトルでは題名も消して、絵だけが残る形にする。
	WNDCLASSEXW windowClass{};
	windowClass.cbSize = sizeof(windowClass);
	windowClass.style = CS_HREDRAW | CS_VREDRAW;
	windowClass.lpfnWndProc = WindowProcedure;
	windowClass.hInstance = instance;
	windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	windowClass.lpszClassName = WindowClassName;
	if (!RegisterClassExW(&windowClass))
	{
		MessageBoxW(nullptr, L"Could not register the application window class.", WindowTitle, MB_OK | MB_ICONERROR);
		return 1;
	}

	RECT bounds{ 0, 0, static_cast<LONG>(renderWidth), static_cast<LONG>(renderHeight) };
	const DWORD style = WS_OVERLAPPEDWINDOW;
	AdjustWindowRect(&bounds, style, FALSE);
	HWND window = CreateWindowExW(
		0,
		WindowClassName,
		g_titleMode ? LichtungTitle : WindowTitle,
		style,
		CW_USEDEFAULT,
		CW_USEDEFAULT,
		bounds.right - bounds.left,
		bounds.bottom - bounds.top,
		nullptr,
		nullptr,
		instance,
		nullptr);
	if (!window)
	{
		MessageBoxW(nullptr, L"Could not create the application window.", WindowTitle, MB_OK | MB_ICONERROR);
		return 1;
	}

	try
	{
		std::optional<DiagnosticReport::ProfileProgress> profileProgress;
		if (profileEnabled)
		{
			profile.csvPath = std::filesystem::absolute(profile.csvPath);
			if (profile.csvPath.has_parent_path()) std::filesystem::create_directories(profile.csvPath.parent_path());
			profileProgress.emplace(profile);
		}
		if (g_titleMode && !g_unattended && !windowed) SetBorderlessOutput(window, true);
		RECT client{};
		GetClientRect(window, &client);
		// 描画と音をここで立ち上げる。メニューや計測は、通常再生のときだけ付ける。
		const bool showCinematicMenu = menuSelfTest || (!g_titleMode && !g_unattended && !forestOnly && !gpuCapture &&
			!debugGBuffer && !shadowDemo && !postDemo && !assetDemo && waterView == 0);
		const auto [clientWidth, clientHeight] = PlaybackRenderSize(
			static_cast<UINT>(client.right - client.left), static_cast<UINT>(client.bottom - client.top));
		const bool displayPacing = !g_unattended && !gpuCapture && (!profileEnabled || profile.vsync);
		g_renderer = std::make_unique<Renderer>(window,
			g_fixedInternalSize ? renderWidth : clientWidth,
			g_fixedInternalSize ? renderHeight : clientHeight, showCinematicMenu, g_titleMode, displayPacing);
		if (!g_titleMode && !g_unattended && !profileEnabled)
		{
			try { g_sceneLayout.Load(SceneLayout::StoragePath()); }
			catch (const std::exception& error)
			{
				MessageBoxA(window, error.what(), "Could not read the scene layout", MB_OK | MB_ICONWARNING);
			}
			g_renderer->SetSceneLayout(g_sceneLayout);
		}
		const bool muteForProfiling = profileEnabled && !profile.fullFilm;
		const bool mutePlaybackAudio = mute || renderWithoutInteraction || muteForProfiling;
		g_audio = std::make_unique<AudioSystem>(AudioFolder(), bgmPath, mutePlaybackAudio);
		for (const auto& event : LightningEvents::Events)
			g_audio->ScheduleThunder(event.id, event.time, LightningEvents::DistanceMetres(event), event.thunderVolume);
		g_renderer->SetPresentationSync(!cloudSelfTest && !iceSelfTest && !forestPreviewSelfTest && !waterFlowSelfTest && !iceExport && !exportSubmission && (!profileEnabled || profile.vsync));
		g_profileCaptionEnabled = forestOnly && !g_unattended;
		const bool measureInteractiveCaption = g_profileCaptionEnabled && !profileEnabled;
		const bool measureFromFirstFrame = profileEnabled && profile.warmupFrames == 0;
		g_renderer->SetProfilerEnabled(measureInteractiveCaption || runVisualSelfTest || measureFromFirstFrame);
		g_renderer->SetLightMask(lightMask);
		g_renderer->SetQuality(quality);
		g_renderer->SetShadowsEnabled(shadowsEnabled);
		g_renderer->SetShadowDemo(shadowDemo);
		g_renderer->SetBloomEnabled(bloomEnabled);
		g_renderer->SetDofEnabled(dofEnabled);
		g_renderer->SetMotionBlurEnabled(motionEnabled);
		g_renderer->SetPostDemo(postDemo);
		g_renderer->SetAssetDemo(assetDemo);
		g_renderer->SetIblEnabled(iblEnabled);
		g_renderer->SetContactAoEnabled(contactAoEnabled);
		g_renderer->SetWaterEnabled(waterEnabled);
		g_renderer->SetWaterRefractionEnabled(waterRefractionEnabled);
		g_renderer->SetWaterDebugView(waterView);
		g_renderer->SetTreeLodEnabled(treeLodEnabled);
		g_renderer->SetTreeShadowLodEnabled(treeShadowLodEnabled);
		g_renderer->SetSceneCullingEnabled(sceneCullingEnabled);
		g_renderer->SetFrontToBackEnabled(frontToBackEnabled);
		g_renderer->SetFarTreeLodEnabled(farTreeLodEnabled);
		g_renderer->SetShadowReceiverCullingEnabled(shadowReceiverCullingEnabled);
		g_renderer->SetReflectionEnabled(reflectionEnabled);
		g_renderer->SetParticlesEnabled(particlesEnabled);
		g_renderer->SetIceTrailEnabled(iceTrailEnabled);
		g_renderer->SetFogEnabled(fogEnabled);
		g_renderer->SetTransitionEnabled(transitionEnabled);
		if (mapSelfTest)
		{
			g_sequence.Start();
			g_renderer->SetSceneLayout(g_sceneLayout);
			g_sceneMap.Toggle(window, *g_renderer, g_sequence, g_sceneLayout, false);
			g_sceneMap.VerifyEdits(mapEvidenceFolder);
			g_sceneMap.Close();
			g_audio.reset();
			g_renderer.reset();
			DestroyWindow(window);
			UnregisterClassW(WindowClassName, instance);
			return 0;
		}
		if (g_titleMode)
		{
			g_sequence.SetForestOnly(true);
			g_sequence.Start();
		}
		else if (menuSelfTest || (!g_unattended && !profile.fullFilm && !forestOnly)) g_sequence.Start();
		if (menuSelfTest)
		{
			RunMenuSelfTest(window, menuEvidenceFolder);
			g_audio.reset();
			g_renderer.reset();
			UnregisterClassW(WindowClassName, instance);
			return 0;
		}

		// 提出用にタイトルから本編まで通して書き出す。普段の再生と同じ絵を、決まった時刻で残す。
		if (exportSubmission)
		{

			if (_setmode(_fileno(stdout), _O_BINARY) == -1)
				throw std::runtime_error("Could not set binary output for video export.");
			constexpr unsigned FramesPerSecond = 60;
			constexpr unsigned FrameTotal = 90 * FramesPerSecond;
			constexpr unsigned FilmFirstFrame = static_cast<unsigned>((TitleLoopSeconds + TitleExitSeconds) * FramesPerSecond + 0.5);
			g_sequence.Start();
			for (unsigned index = 0; index < FrameTotal; ++index)
			{
				const double seconds = static_cast<double>(index) / FramesPerSecond;
				SequenceFrame frame;
				if (index < FilmFirstFrame)
				{
					frame = EvaluateTitleFrame(seconds);
					frame.postProcess.blackBlend = std::max(frame.postProcess.blackBlend,
						EvaluateSmoothFade(seconds, TitleLoopSeconds, TitleLoopSeconds + TitleExitSeconds));
				}
				else
				{
					if (index == FilmFirstFrame)
					{
						g_renderer->SetTitlePresentation(false);
						g_sequence.SetForestOnly(false);
						g_sequence.Start();
					}
					const float target = static_cast<float>(index - FilmFirstFrame) / FramesPerSecond;
					g_sequence.Update(target - g_sequence.CurrentFrame().elapsed);
					frame = g_sequence.CurrentFrame();
					frame.postProcess.blackBlend = std::max({frame.postProcess.blackBlend,
						1.0f - EvaluateSmoothFade(target, 0.0, 0.75), EvaluateSmoothFade(seconds, 89.0, 90.0)});
				}
				g_renderer->Render(frame);
				g_renderer->CaptureFrameToRgba(std::cout);
			}
			std::cout.flush();
			g_renderer->ValidateGpu();
			g_audio.reset();
			g_renderer.reset();
			DestroyWindow(window);
			UnregisterClassW(WindowClassName, instance);
			return 0;
		}
		// 自己テストはここで終わらせて帰る。通常の再生ループへ混ぜない。
		if (iceExport)
		{
			RunIceExport(iceExportFolder, iceExportFrames, quality, transitionEnabled);
			g_audio.reset(); g_renderer.reset();
			DestroyWindow(window); UnregisterClassW(WindowClassName,instance);
			return 0;
		}
		if (iceSelfTest)
		{
			RunIceSelfTest(*g_renderer, g_sequence, iceEvidenceFolder, iceCaptureSequence,
				motionEnabled, transitionEnabled);
			g_audio.reset(); g_renderer.reset();
			DestroyWindow(window); UnregisterClassW(WindowClassName,instance);
			return 0;
		}
		g_renderer->SetWaterClockOverride(waterClockOverride);
		g_renderer->SetWaterFlowSpeed(waterFlowSpeed);
		if(waterFlowSelfTest)
		{
			if (waterFlowEvidence.empty())
				waterFlowEvidence = std::filesystem::path(PortfolioCapturePath()).parent_path() / L"water-flow";
			RunWaterFlowSelfTest(*g_renderer, g_sequence, waterFlowEvidence, waterFlowSpeed);
			g_audio.reset();g_renderer.reset();DestroyWindow(window);UnregisterClassW(WindowClassName,instance);
			return 0;
		}
		if (forestOnly)
		{
			g_sequence.SetForestOnly(true);
			g_sequence.Start();
		}
		if (forestPreviewSelfTest)
		{
			RunForestPreviewSelfTest(*g_renderer, g_sequence,
				std::filesystem::path(PortfolioCapturePath()).parent_path());
			g_audio.reset(); g_renderer.reset();
			DestroyWindow(window); UnregisterClassW(WindowClassName,instance);
			return 0;
		}
		if (cloudSelfTest)
		{
			RunCloudSelfTest(*g_renderer, g_sequence, cloudEvidenceFolder, cloudCaptureSequence);
			g_audio.reset();
			g_renderer.reset();
			DestroyWindow(window);
			UnregisterClassW(WindowClassName, instance);
			return 0;
		}
		if (profileEnabled&&!profile.livePlayback)
		{
			g_sequence.Start();
			if (!g_titleMode)
			{
				g_sequence.SeekBy(profile.sequenceTime);
				if (g_sequence.CurrentFrame().playing) g_sequence.TogglePause();
			}
			g_renderer->SetDebugView(debugGBuffer);
		}
		if (capture || renderSelfTest)
		{
			g_sequence.Start();
			if (capture && g_titleMode)
			{
				const double previousTime = std::max(0.0, titleSeconds - 1.0 / 60.0);
				g_renderer->Render(EvaluateTitleFrame(previousTime));
			}
			else if (capture)
			{

				const float previousTime = std::max(0.0f, captureTime - 1.0f / 60.0f);
				g_sequence.SeekBy(previousTime);
				g_renderer->Render(g_sequence.CurrentFrame());
				g_sequence.Update(std::max(0.0f, captureTime - previousTime));
				g_sequence.TogglePause();
			}
			g_renderer->SetDebugView(debugGBuffer);
		}
		if (captureStateCheck)
		{


			const auto saveState = [&](const std::wstring& suffix)
			{
				g_renderer->Render(g_sequence.CurrentFrame());
				g_renderer->ValidateGpu();
				g_renderer->CaptureFrameToPng((g_capturePath + suffix).c_str());
			};
			g_renderer->Render(g_sequence.CurrentFrame());
			saveState(L".baseline.png");
			g_sequence.Update(5.0f);  
			saveState(L".pause.png");
			g_sequence.SeekBy(3.0f);
			g_renderer->Render(g_sequence.CurrentFrame());
			g_sequence.Replay();
			g_sequence.SeekBy(captureTime);
			g_sequence.TogglePause();
			saveState(L".replay.png");
			g_audio.reset();
			g_renderer.reset();
			DestroyWindow(window);
			UnregisterClassW(WindowClassName, instance);
			return 0;
		}
		// ここから通常再生。タイトルで待つか、本編を進めるかを毎フレーム決める。
		ShowWindow(window, g_unattended ? SW_HIDE : profile.fullFilm ? SW_SHOWNORMAL : showCommand);
		if (profile.fullFilm && !profile.hiddenFullFilm)
		{

			ShowWindow(window, SW_RESTORE);
		}
		UpdateWindow(window);
		const bool returnToTitle = g_titleMode && !g_unattended && !profileEnabled;
		const bool useTitleFades = returnToTitle || profile.includesTitle;
		if (g_editorMode) OpenSceneEditor(window);

		MSG message{};
		InteractiveFramePacer framePacer((!g_unattended && !gpuCapture) || profile.hiddenFullFilm,
			window, g_renderer->PresentReadyEvent());
		profile.playbackSchedulingActive = framePacer.UsesPlaybackScheduling();
		double titleExitSeconds = 0.0;
		auto previousFrameTime = std::chrono::steady_clock::now();
		auto previousCaptionTime = previousFrameTime - std::chrono::seconds(1);
		unsigned testFrame = 0;
		unsigned completedTestRuns = 0;
		unsigned warmupCompleted = 0;
		unsigned measuredCompleted = 0;
		bool profilingActive = profileEnabled && profile.warmupFrames == 0;
		bool profileComplete = false;
		std::vector<GpuProfiler::Result> profileSamples;
		const double measuredDuration = CinematicSequence::TotalDuration +
			(profile.includesTitle ? MeasuredTitleSeconds + TitleExitSeconds : 0.0);
		if (profileEnabled) profileSamples.reserve(profile.fullFilm
			? static_cast<unsigned>(measuredDuration * PlaybackRate) + 1 : profile.measuredFrames);
		bool firstLoopFrame = true;
		using LoopClock = std::chrono::steady_clock;
		using Milliseconds = std::chrono::duration<double, std::milli>;
		GpuProfiler::LoopWork loopWork;
		const bool measureLoopWork = profile.livePlayback;
		using ProgressPhase = DiagnosticReport::ProfileProgress::Phase;
		const auto publishProgress = [&](ProgressPhase phase, unsigned completed, unsigned total)
		{
			const auto begin = LoopClock::now();
			profileProgress->Publish(phase, completed, total);
			loopWork.previousProgressPublishMs += Milliseconds(LoopClock::now() - begin).count();
		};
		// メインループ。入力を捌くか、1フレーム進めて描くか、どちらかだけやる。
		while (message.message != WM_QUIT)
		{
			if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
			{
				const auto dispatchBegin = measureLoopWork ? LoopClock::now() : LoopClock::time_point{};
				TranslateMessage(&message);
				DispatchMessageW(&message);
				if (measureLoopWork) loopWork.windowMessagesMs += Milliseconds(LoopClock::now() - dispatchBegin).count();
			}
			else if (g_renderer)
			{
				if (!framePacer.Wait()) continue;
				g_renderer->SetPresentInterval(framePacer.PresentInterval());
				if (profile.fullFilm && !profile.hiddenFullFilm && !IsWindowVisible(window))
					throw std::runtime_error("The full-film benchmark window was hidden.");
				if (profile.fullFilm && !profile.hiddenFullFilm && IsIconic(window))
					throw std::runtime_error("The full-film benchmark window was minimized.");
				const auto now = std::chrono::steady_clock::now();
				const double loopIntervalMs = std::chrono::duration<double, std::milli>(now - previousFrameTime).count();
				const float deltaSeconds = std::chrono::duration<float>(now - previousFrameTime).count();
				previousFrameTime = now;
				const bool firstMeasuredFrame = profile.fullFilm && profilingActive && measuredCompleted == 0;
				// タイトル中は巡りを進め、Enterが来たら黒へ落としてから本編を始める。急に切り替えない。
				if (g_titleMode)
				{
					const bool measureMovingTitle = profile.includesTitle && profilingActive && !firstMeasuredFrame;
					if (!firstLoopFrame && !capture && (!profileEnabled || measureMovingTitle)) titleSeconds += deltaSeconds;
					const bool startFilmForBenchmark = profile.includesTitle && titleSeconds >= MeasuredTitleSeconds;
					if ((returnToTitle && g_startFilmRequested) || startFilmForBenchmark)
					{
						titleExitSeconds += deltaSeconds;
						if (titleExitSeconds >= TitleExitSeconds)
						{
							g_titleMode = false;
							g_startFilmRequested = false;
							g_renderer->SetTitlePresentation(false);
							g_sequence.SetForestOnly(false);
							g_sequence.Start();
						}
					}
				}
				else if (firstMeasuredFrame) g_sequence.Start();
				else if (g_resumePlayback || (firstLoopFrame && !g_unattended && !profileEnabled)) g_resumePlayback = false;
				else
				{

					const bool fixedBenchmarkTime = profileEnabled && !profile.livePlayback;
					const float timelineStep = renderSelfTest ? 0.5f : deltaSeconds;
					g_sequence.Update(fixedBenchmarkTime ? 0.0f : timelineStep);
				}
				SequenceFrame frame = g_titleMode ? EvaluateTitleFrame(titleSeconds) : g_sequence.CurrentFrame();
				// 本編が終わったらタイトルへ戻す。見終わったあとも、もう一度森林から入れるようにする。
				if (returnToTitle && !g_editorMode && frame.stage == CinematicStage::End)
				{

					g_titleMode = true;
					g_startFilmRequested = false;
					titleSeconds = titleExitSeconds = 0.0;
					g_renderer->SetTitlePresentation(true);
					g_sequence.SetForestOnly(true);
					g_sequence.Start();
					SetWindowTextW(window, LichtungTitle);
					frame = EvaluateTitleFrame(0.0);
				}
				if (useTitleFades && !g_editorMode)
				{
					const float fade = g_titleMode ? EvaluateSmoothFade(titleExitSeconds, 0.0, TitleExitSeconds) :
						1.0f - EvaluateSmoothFade(frame.elapsed, 0.0, 0.75);
					frame.postProcess.blackBlend = std::max(frame.postProcess.blackBlend, fade);
				}
				// 音と絵には同じ時刻の状態を渡す。ずれたまま進むと、場面と音が合わなくなる。
				g_audio->Update(frame);
				const double cpuUpdateMs = std::chrono::duration<double, std::milli>(
					std::chrono::steady_clock::now() - now).count();
				loopWork.deadlineLatenessMs = framePacer.DeadlineLatenessMs();
				loopWork.presentQueueWaitMs = framePacer.TakePresentQueueWaitMs();
				g_renderer->SetProfileLoopTiming(cpuUpdateMs, firstLoopFrame || firstMeasuredFrame ? 0.0 : loopIntervalMs,
					g_titleMode ? titleSeconds : -1.0, loopWork);
				loopWork = {};
				if (g_profileCaptionEnabled && !firstLoopFrame && loopIntervalMs > 0.0)
				{
					g_profileLoopIntervals[g_profileLoopCursor] = loopIntervalMs;
					g_profileLoopCursor = (g_profileLoopCursor + 1) % g_profileLoopIntervals.size();
					g_profileLoopCount = std::min(g_profileLoopCount + 1, g_profileLoopIntervals.size());
				}
				firstLoopFrame = false;
				if (gpuCapture) BeginGpuCapture(window,gpuCaptureTemplate);
				if (g_titleMode)
					g_renderer->Render(frame);
				else if (g_sceneMap.IsOpen())
				{
					frame.postProcess.whiteBlend = 0.0f;
					frame.postProcess.blackBlend = 0.0f;
					g_renderer->Render(frame, g_editorMode ? UpdateInspectionCamera(deltaSeconds) : nullptr);
				}
				else g_renderer->Render(frame, UpdateInspectionCamera(deltaSeconds));
				if (gpuCapture) EndGpuCapture(window);
				const auto afterRender = measureLoopWork ? LoopClock::now() : LoopClock::time_point{};
				// 計測中は結果を集め切ってから終える。途中で切ると、重い場面ほど記録から漏れる。
				if (profileEnabled)
				{
					if (profilingActive)
					{
						++measuredCompleted;
						auto ready = g_renderer->CollectProfileResults();
						for (auto& result : ready) profileSamples.push_back(std::move(result));
						const bool finished = profile.fullFilm ? frame.stage == CinematicStage::End
							: measuredCompleted == profile.measuredFrames;
						if (finished)
						{
							auto remaining = g_renderer->CollectProfileResults(true);
							for (auto& result : remaining) profileSamples.push_back(std::move(result));
							g_renderer->ValidateGpu();
							if (profileSamples.size() != measuredCompleted)
								throw std::runtime_error("The profiler did not return every measured frame.");
							std::sort(profileSamples.begin(), profileSamples.end(), [](const auto& first, const auto& second)
								{ return first.metadata.frameNumber < second.metadata.frameNumber; });
							profile.displayRefreshHz = framePacer.DisplayRefreshHz();
							DiagnosticReport::WriteProfileReport(profile, quality, g_renderer->ProfileDeviceInfo(), profileSamples,
								profile.fullFilm ? g_audio->Diagnostics() : AudioDiagnostics{},
								shadowsEnabled, bloomEnabled, dofEnabled, motionEnabled, reflectionEnabled, particlesEnabled,
								fogEnabled, iblEnabled, contactAoEnabled, waterEnabled, waterRefractionEnabled,
								iceTrailEnabled, transitionEnabled, assetDemo, shadowDemo, postDemo, debugGBuffer, waterView, lightMask,
								treeLodEnabled, treeShadowLodEnabled, waterClockOverride, waterFlowSpeed,
								sceneCullingEnabled, frontToBackEnabled, farTreeLodEnabled, shadowReceiverCullingEnabled,
								g_renderer->SceneStatistics());
							profileProgress->Complete(measuredCompleted);
							profileComplete = true;
							PostQuitMessage(0);
						}
						else if (profileFileProgress && (measuredCompleted == 1 || measuredCompleted % 30 == 0))
							publishProgress(ProgressPhase::Measuring, measuredCompleted, profile.measuredFrames);
					}
					else
					{
						++warmupCompleted;
						if (warmupCompleted >= profile.warmupFrames)
						{
							g_renderer->SetProfilerEnabled(true);
							profilingActive = true;
							publishProgress(ProgressPhase::Measuring, 0, profile.measuredFrames);
						}
						else if (warmupCompleted == 1 || warmupCompleted % 30 == 0)
							publishProgress(ProgressPhase::Warmup, warmupCompleted, profile.warmupFrames);
					}
				}
				else
				{

					g_renderer->CollectProfileResults();
				}
				if (now - previousCaptionTime >= std::chrono::milliseconds(250))
				{
					UpdateWindowCaption(window, frame);
					previousCaptionTime = now;
				}
				if (measureLoopWork) loopWork.previousAfterRenderMs = Milliseconds(LoopClock::now() - afterRender).count();
				// 描画の切り替えを順に試す。設定を変えた直後に壊れないかを見るため。
				if (renderSelfTest)
				{
					g_renderer->ValidateGpu();
					++testFrame;
					if (testFrame == 20) g_renderer->Resize(960, 540);
					if (testFrame == 40) g_renderer->Resize(1280, 720);
					if (testFrame == 25) g_renderer->SetQuality(QualityPreset::High);
					if (testFrame == 30) g_renderer->SetQuality(QualityPreset::Preview);
					if (testFrame == 35) { g_renderer->SetDofEnabled(false); g_renderer->SetMotionBlurEnabled(false); }
					if (testFrame == 36) { g_renderer->SetDofEnabled(true); g_renderer->SetMotionBlurEnabled(true); }
					if (testFrame == 45) g_renderer->SetBloomEnabled(false);
					if (testFrame == 46) g_renderer->SetBloomEnabled(true);
					if (testFrame == 12) g_renderer->SetReflectionEnabled(false);
					if (testFrame == 13) g_renderer->SetReflectionEnabled(true);
					if (testFrame == 24) g_renderer->SetParticlesEnabled(false);
					if (testFrame == 25) g_renderer->SetParticlesEnabled(true);
					if (testFrame == 50) g_renderer->Resize(1000, 560);
					if (testFrame == 54) g_renderer->Resize(1280, 720);
					if (testFrame == 56) g_renderer->SetFogEnabled(false);
					if (testFrame == 58) g_renderer->SetFogEnabled(true);
					if (testFrame == 60) { g_renderer->SetQuality(QualityPreset::High); g_renderer->SetParticlesEnabled(false); }
					if (testFrame == 61) g_renderer->SetParticlesEnabled(true);
					if (testFrame == 64) g_renderer->SetQuality(QualityPreset::Preview);
					if(testFrame==44)g_renderer->SetWaterEnabled(false);
					if(testFrame==46)g_renderer->SetWaterEnabled(true);
					if(testFrame==48)g_renderer->SetWaterRefractionEnabled(false);
					if(testFrame==49)g_renderer->SetWaterRefractionEnabled(true);
					if (testFrame == 38 || testFrame == 218)
					{
						g_renderer->SetTreeLodEnabled(false);
						g_renderer->SetTreeShadowLodEnabled(false);
					}
					if (testFrame == 40 || testFrame == 220)
					{
						g_renderer->SetTreeLodEnabled(true);
						g_renderer->SetTreeShadowLodEnabled(true);
					}
					if (testFrame == 59) g_renderer->SetTreeShadowLodEnabled(false);
					if (testFrame == 61) g_renderer->SetTreeShadowLodEnabled(true);
					if (frame.stage == CinematicStage::End)
					{
						if (++completedTestRuns < 2) g_sequence.Replay();
						else PostQuitMessage(0);
					}
				}
				if (capture)
				{
				// 撮影は1枚撮って終わる。確認用の起動を通常再生に残さない。
					const std::wstring capturePath = PortfolioCapturePath();
					g_renderer->CaptureFrameToPng(capturePath.c_str());
					PostQuitMessage(0);
				}
			}
		}
		g_audio.reset();
		g_renderer.reset();
		UnregisterClassW(WindowClassName, instance);
		if (profile.fullFilm && !profileComplete) return 1;
		return static_cast<int>(message.wParam);
	}
	catch (const std::exception& error)
	{
		g_audio.reset();
		g_renderer.reset();
		if (profile.fullFilm) g_unattended = true;
		ReportApplicationError(error);
		DestroyWindow(window);
		UnregisterClassW(WindowClassName, instance);
		return 1;
	}
}

// ============================================================
// ファイル: AppWindow.cpp
// 窓の見せ方と入力の受け口。タイトルは枠なしで絵だけ見せ、本編は操作できる窓にする。
// Enterで本編へ入る入口もここ。描画と音の実体は持たない。
// ============================================================

// 窓の見せ方と入力の受け口。タイトルは枠なし、本編は操作できる窓として切り替える。

#include "AppShared.h"

#include <Windows.h>
#include <windowsx.h>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <iomanip>
#include <sstream>
#include <utility>

namespace App
{
	// ---- 窓の大きさと見せ方 ----
	// 仕様: width/heightは窓のクライアント寸法。戻り値は実際に描く内部解像度。
	// 前提: どちらも0でないこと。プレビュー制限が無効ならそのまま返す。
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

	// 仕様: enabledで枠なし表示へ／通常の窓へ切り替える。同じ状態なら何もしない。
	// 所有権: windowはMainが作った本窓の借り物。ここでは閉じない。
	// 失敗時: モニタ情報や元の配置が取れなければ、見た目を変えずに帰る。
	// 順番: 枠なしにする前に元の位置とスタイルを覚える。戻すときに要る。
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

	// 仕様: frameは今見せている場面の状態。題名へ場面・時刻・操作を出す。
	// 所有権: g_rendererはApp共有の実体への借り物。計測値はその場で読むだけで保持しない。
	// 前提: タイトル中は何もしない。絵の上に文字を増やしたくないため。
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

	namespace
	{
		// 終わったあとの再生は、時刻もカメラも最初へ戻してから始める。
		void ReplayFilm(HWND window)
		{

			g_sequence.Replay();
			UpdateCameraMode(window);
			g_resumePlayback = true;
		}

		// 押した位置にあるメニュー項目を返す。無ければNone。
		// 仕様: x/yはクライアント座標。計測中やメニュー無効時は常にNone。
		// 所有権: windowとg_rendererは借り物。判定だけして状態は変えない。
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
	}

	// ---- シーン編集への入口 ----
	// 仕様: 編集窓を開き、再生は止めておく。既に開いていれば何もしない。
	// 所有権: g_renderer/g_sequence/g_sceneLayout/g_sceneMapはApp共有の実体。
	// ここは参照を渡すだけなので、編集窓が開いている間はMain側が生きている前提。
	// 失敗時: 保存済み配置が読めなくても警告を出して編集自体は開く。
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

	// ---- 入力の受け口 ----
	// 仕様: 本窓のメッセージ処理。タイトル中はEnter（本編開始）とEsc以外を捨てる。
	// 所有権: windowはMain所有。WM_DESTROYでは性能窓と編集窓を先に閉じてから終了を通知する。
	// Rendererと音の後片付けはMain側。ここで実体を消さない。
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
		// キーの振り分け。長押しの繰り返しで開始・一時停止が二重に走らないよう見る。
		// 順番: 確認用キー（枠なし・性能窓・編集）を先に処理し、次にタイトル判定、最後に再生操作。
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
		// 子の窓を先に閉じる。本窓だけ消えて計測窓や編集窓が残る形にしない。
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

}

// ============================================================
// ファイル: AppShared.h
// 分割した担当同士で同じ状態を見るための置き場。実体はMain.cppに1つだけ置く。
// 画面・入力・書き出しで見ている状態が食い違わないようにしたい。
// ============================================================
#pragma once

// 分割した各ファイルで共有する状態と定数。実体はMain.cppに置く。
// 画面や入力の担当が分かれても、見ている状態は1つにしておきたいため。

#include "Renderer.h"
#include "AudioSystem.h"
#include "CinematicMenu.h"
#include "FreeCamera.h"
#include "SceneMapWindow.h"

#include <Windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace App
{
	constexpr wchar_t WindowClassName[] = L"FRAGMENTSWindowClass";
	constexpr wchar_t WindowTitle[] = L"\u6620\u50CF\u4F5C\u54C1";
	constexpr wchar_t LichtungTitle[] = L"";
	// 自由カメラのキー状態の並び。g_cameraKeysの添字と対応するので順番を変えない。
	enum CameraKey { CameraLeft, CameraRight, CameraDown, CameraUp, CameraBack, CameraForward, CameraFast };
	// タイトルは森林を長く見せて、雲海と嵐を短く挟む。
	// 川辺の静けさから広がり、緊張感へ移って、また森林に戻る約48秒の巡り。
	constexpr UINT PlaybackRate = 60;
	constexpr double TitleForestSeconds = 36.0;
	constexpr double TitleCloudSeconds = 6.0;
	constexpr double TitleRainSeconds = 6.0;
	constexpr double TitleLoopSeconds = TitleForestSeconds + TitleCloudSeconds + TitleRainSeconds;
	constexpr double TitleExitSeconds = 0.65;

	constexpr double MeasuredTitleSeconds = TitleLoopSeconds + 2.0;

	// 実体はMain.cppのグローバルで、プロセスが終わるまで生きる。ここは宣言だけ。
	// g_renderer / g_audioはunique_ptrが持ち主で、終了処理では先にresetされる。
	// 触る前に生成済みか（nullptrでないか）を見ること。HWNDは作った側が持ち、ここは参照用。
	extern std::unique_ptr<Renderer> g_renderer;
	extern std::unique_ptr<AudioSystem> g_audio;
	extern CinematicSequence g_sequence;
	extern FreeCamera g_freeCamera;
	extern SceneLayout g_sceneLayout;
	extern SceneMapWindow g_sceneMap;
	extern bool g_freeCameraActive;
	extern bool g_resumePlayback;
	extern bool g_titleMode;
	extern bool g_editorMode;
	extern bool g_resumeAfterEditor;
	extern bool g_startFilmRequested;
	extern std::array<bool, CameraFast + 1> g_cameraKeys;
	extern bool g_cameraDragging;
	extern POINT g_cameraMouse;
	extern CinematicMenu::Action g_pressedMenuAction;
	extern std::wstring g_capturePath;
	extern bool g_unattended;
	extern bool g_fixedInternalSize;
	extern bool g_limitPreviewSize;
	extern bool g_borderlessOutput;
	extern WINDOWPLACEMENT g_windowedPlacement;
	extern LONG_PTR g_windowedStyle;
	extern bool g_iceExportActive;
	extern bool g_profileCaptionEnabled;
	extern HWND g_performanceWindow;
	extern std::vector<double> g_gpuHistory;
	extern std::uint64_t g_performanceFrame;
	extern unsigned g_displayModeRevision;
	extern bool g_liveProfileActive;
	extern std::array<double, 60> g_profileLoopIntervals;
	extern size_t g_profileLoopCount;
	extern size_t g_profileLoopCursor;
	extern std::uint64_t g_profileCaptionFirstFrame;

	// 担当をまたぐ入口だけをここに並べる。呼ぶ順番の約束は各.cpp側に書く。
	// 性能窓（PerformanceWindow.cpp）
	void TogglePerformanceWindow(HWND owner);

	// 窓と入力の受け口（AppWindow.cpp）
	std::pair<UINT, UINT> PlaybackRenderSize(UINT width, UINT height);
	void SetBorderlessOutput(HWND window, bool enabled);
	void UpdateWindowCaption(HWND window, const SequenceFrame& frame);
	void OpenSceneEditor(HWND window);
	LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam);

	// 一時停止中の自由カメラ（CameraInput.cpp）
	void ReleaseCameraInput(HWND window);
	void UpdateCameraMode(HWND window);
	bool SetCameraKey(WPARAM key, bool pressed);
	const CameraState* UpdateInspectionCamera(float seconds);

	// タイトルの組み立て（TitleFrame.cpp）
	float EvaluateSmoothFade(double seconds, double begin, double end);
	SequenceFrame EvaluateTitleFrame(double seconds);

	// 書き出しと確認用（ExportTools.cpp）
	std::filesystem::path AudioFolder();
	std::wstring PortfolioCapturePath();
	void RunIceExport(const std::filesystem::path& requestedFolder, unsigned frameCount,
		QualityPreset quality, bool transitionsEnabled);
	void RunMenuSelfTest(HWND window, const std::filesystem::path& evidenceFolder);

	// 起動で落ちた理由を残す（Main.cpp）
	void ReportApplicationError(const std::exception& error);
}

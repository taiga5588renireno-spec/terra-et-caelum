// ============================================================
// ファイル: Main.cpp
// 起動からタイトル、本編再生までの入口。描画や音そのものは持たず、どの画面をいつ出すかをここで決める。
// 計測・撮影・自己テストも同じ入口から分岐させる。無指定起動はタイトルで、森林→雲海→嵐→森林を約48秒巡り、Enterで本編へ入る。
// ============================================================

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
#include "AppShared.h"
#include "LoadingScreen.h"
#include "PlaybackScheduler.h"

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

// ---- 共有状態の実体 ----
// 所有権: Rendererと音はここがunique_ptrで持ち、終了時や例外時にここで手放す。
// 他のファイルはAppShared.h経由で借りるだけ。実体を二重に作らない。
// 順番: 窓を作る→描画と音を立ち上げる→再生ループ。後片付けは音→描画→窓の順。
namespace App
{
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
	unsigned g_displayModeRevision = 0;
	bool g_liveProfileActive = false;
	std::array<double, 60> g_profileLoopIntervals{};
	size_t g_profileLoopCount = 0;
	size_t g_profileLoopCursor = 0;
	std::uint64_t g_profileCaptionFirstFrame = 0;

	// 仕様: 理由をファイルへ残し、人が触る起動なら画面にも出す。
	// 前提: 無人起動（撮影・計測）では画面を出さない。止まって待つ形にしないため。
	// 起動で落ちたら理由を残す。何も出ずに閉じるのが一番直しにくい。
	void ReportApplicationError(const std::exception& error)
	{

		std::ofstream log("startup-error.txt", std::ios::out | std::ios::trunc);
		log << error.what();
		log.close();
		if (!g_unattended) MessageBoxA(nullptr, error.what(), "FRAGMENTS could not start", MB_OK | MB_ICONERROR);
	}
}

// wWinMainの中は今まで通り短く書く。共有状態はAppに置いたまま、ここだけ名前を省く。
using namespace App;

// ---- 入口 ----
// 仕様: 引数無しはタイトル。確認用の引数があれば撮影・計測・自己テストへ分岐する。
// 失敗時: 引数の組み合わせが合わなければ何も開かずに終わる。半端な状態で再生しない。
// 所有権: 本窓はここで作り、ここで閉じる。Rendererは本窓が生きている間だけ使う。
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
	// ---- 起動引数の読み取り ----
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
	// ---- 起動の仕方の確定 ----
	// ここから先は組み合わせの検査。合わない指定は窓を作る前に止める。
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
	// EXEを直接開いたときはフルHDで再生する。モニターの広さで描画負荷が変わらないようにする。
	if (noArguments)
	{
		quality = QualityPreset::High;
		renderWidth = 1920;
		renderHeight = 1080;
		explicitRenderSize = true;
	}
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

	// ---- 窓と描画・音の立ち上げ ----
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
		// DirectXの準備中も応答できるよう、ロード画面に専用のスレッドを使う。
		// 関数を途中で抜けても jthread が停止と終了待ちを引き受ける。
		std::jthread loading;
		if (!g_unattended && !profileEnabled && !gpuCapture && showCommand != SW_HIDE)
			loading = std::jthread(LoadingScreen::Show, instance);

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
		// 所有権: g_renderer/g_audioへ入れた時点で実体はApp共有が持つ。
		// 編集窓や性能窓へ渡すのは参照だけなので、閉じる順番は子窓→音→描画→本窓を守る。
		// 描画と音をここで立ち上げる。メニューや計測は、通常再生のときだけ付ける。
		const bool showCinematicMenu = menuSelfTest || (!g_titleMode && !g_unattended && !forestOnly && !gpuCapture &&
			!debugGBuffer && !shadowDemo && !postDemo && !assetDemo && waterView == 0);
		const auto [clientWidth, clientHeight] = PlaybackRenderSize(
			static_cast<UINT>(client.right - client.left), static_cast<UINT>(client.bottom - client.top));
		const bool displayPacing = !g_unattended && !gpuCapture && (!profileEnabled || profile.vsync);
		g_renderer = std::make_unique<Renderer>(window,
			g_fixedInternalSize ? renderWidth : clientWidth,
			g_fixedInternalSize ? renderHeight : clientHeight, showCinematicMenu, g_titleMode, displayPacing, quality);
		if (!g_titleMode && !g_unattended && !profileEnabled)
		{
			try { g_sceneLayout.Load(SceneLayout::StoragePath()); }
			catch (const std::exception& error)
			{
				MessageBoxA(window, error.what(), "Could not read the scene layout", MB_OK | MB_ICONWARNING);
			}
			g_renderer->SetSceneLayout(g_sceneLayout);
		}
		if (LoadingScreen::Cancelled())
		{
			g_audio.reset();
			g_renderer.reset();
			DestroyWindow(window);
			return 0;
		}
		LoadingScreen::SetStage(LoadingScreen::Stage::Audio);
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

		// ---- 確認用の分岐 ----
		// 仕様: 決まった時刻で1コマずつ描いて標準出力へ流す。実時間では進めない。
		// 前提: 受け取る側が読み続けること。ここではファイルへ直接書かない。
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
		// ---- 通常再生 ----
		// ここから通常再生。タイトルで待つか、本編を進めるかを毎フレーム決める。
		if (LoadingScreen::Cancelled())
		{
			g_audio.reset();
			g_renderer.reset();
			DestroyWindow(window);
			return 0;
		}
		LoadingScreen::SetStage(LoadingScreen::Stage::FirstFrame);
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
		if (noArguments && loading.joinable())
		{
			// 最初の描画で発生するドライバーの準備は、再生時計を動かす前に済ませる。
			auto opening = EvaluateTitleFrame(0.0);
			opening.postProcess.blackBlend = 1.f;
			// スワップチェーンとシェーダーが落ち着くまで同じ時刻を描く。
			constexpr unsigned warmupFrames = 8;
			for (unsigned i = 0; i < warmupFrames && !LoadingScreen::Cancelled(); )
			{
				if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
				{
					if (message.message == WM_QUIT) break;
					TranslateMessage(&message);
					DispatchMessageW(&message);
					continue;
				}
				if (!framePacer.Wait()) continue;
				g_renderer->SetPresentInterval(framePacer.PresentInterval());
				g_renderer->Render(opening);
				++i;
			}
			if (LoadingScreen::Cancelled()) PostMessageW(window, WM_CLOSE, 0, 0);
			framePacer.TakePresentQueueWaitMs();
		}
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
		// 仕様: 入力を捌くか、1フレーム進めて描くか、どちらかだけやる。
		// 順番: 時刻を決める→音と絵へ同じ状態を渡す→描く→計測を集める。
		// 前提: g_renderer/g_audioが生きていること。終了通知が来たらループを抜けて後片付けへ。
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
					// 最初の一枚は必ず開始位置から描く。撮影中に時計を進めると、指定した瞬間がずれる。
					const bool advanceTitle = !firstLoopFrame && !capture && (!profileEnabled || measureMovingTitle);
					if (advanceTitle) titleSeconds += deltaSeconds;
					const bool startFilmForBenchmark = profile.includesTitle && titleSeconds >= MeasuredTitleSeconds;
					if ((returnToTitle && g_startFilmRequested) || startFilmForBenchmark)
					{
						// 暗くなるまでタイトルを描き続け、真っ黒になった時点で本編の時計を始める。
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
				// ここでタイトルと本編が合流する。どちらも同じ形式で、カメラや光を描画側へ渡す。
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
				// 初回の画像を表示側へ渡してからロード画面を閉じる。
				if (firstLoopFrame && loading.joinable())
				{
					loading.request_stop();
					if (LoadingScreen::Cancelled()) PostMessageW(window, WM_CLOSE, 0, 0);
				}
				firstLoopFrame = false;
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

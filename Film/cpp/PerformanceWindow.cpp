// ============================================================
// ファイル: PerformanceWindow.cpp
// GPU時間を別窓に出す担当。本編の画面を汚さずに、重い場面を目で追えるようにする。
// 森林で反射や樹木が重なって伸びる場面を見つけるための窓。
// ============================================================

// GPU時間を別窓に出す担当。本編の画面を汚さずに、重い場面を目で追えるようにする。

#include "AppShared.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iterator>
#include <sstream>

namespace App
{
	namespace
	{
		// ---- 計測窓 ----
		// 仕様: 本窓とは別の小さな窓のメッセージ処理。タイマーで最新の計測値を拾って描き直す。
		// 所有権: windowはOSが持つ実体へのハンドル。g_rendererはApp共有の借り物で、
		// 計測値は値だけ履歴へ写す。ポインタは保持しないので、描画側の更新と競合しない。
		// 重い場面を目で追えるよう、GPU時間を別窓に小さく出す。
		// 本編の画面には混ぜたくないので、計測表示はここに閉じ込める。
		LRESULT CALLBACK PerformanceWindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
		{
			switch (message)
			{
			case WM_CREATE:
				SetTimer(window, 1, 100, nullptr);
				return 0;
			// 新しいフレームの計測が来たときだけ履歴へ足す。同じ値を何度も積まない。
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
			// 閉じたらハンドルを空に戻す。計測は題名表示側で必要なら残し、不要なら止める。
			case WM_DESTROY:
				g_performanceWindow = nullptr;
				if (g_renderer) g_renderer->SetProfilerEnabled(g_profileCaptionEnabled);
				return 0;
			}
			return DefWindowProcW(window, message, wParam, lParam);
		}
	}

	// 仕様: 開いていれば閉じ、閉じていればownerの子として開く。
	// 所有権: ownerは本窓の借り物で、ここでは閉じない。性能窓のハンドルはApp共有に置き、
	// 本窓が閉じるときはAppWindow側が先にこの窓を閉じる前提。
	// 失敗時: 窓が作れなければ計測を有効にせず、そのまま帰る。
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

}

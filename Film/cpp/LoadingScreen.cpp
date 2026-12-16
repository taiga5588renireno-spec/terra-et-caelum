#include "LoadingScreen.h"
#include <atomic>
#include <cmath>

namespace LoadingScreen
{
    // 描画側とロード画面の両方から使うので、途中の値を読まないようにする。
    static std::atomic<Stage> startupStage{Stage::Graphics};
    static std::atomic_bool cancelStartup{false};

    void SetStage(Stage stage) { startupStage = stage; }
    bool Cancelled() { return cancelStartup.load(); }

    // 表示用の絵はメモリ上で仕上げ、一度に転送して文字のちらつきを防ぐ。
    static LRESULT CALLBACK LoadingProcedure(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        if (msg == WM_CLOSE || (msg == WM_KEYDOWN && wp == VK_ESCAPE))
        {
            cancelStartup = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (msg != WM_PAINT) return DefWindowProcW(hwnd, msg, wp, lp);

        PAINTSTRUCT paint{};
        HDC target = BeginPaint(hwnd, &paint);
        HDC dc = CreateCompatibleDC(target);
        HBITMAP bitmap = CreateCompatibleBitmap(target, 560, 240);
        auto oldBitmap = SelectObject(dc, bitmap);
        auto fill = [&](RECT rect, COLORREF color) {
            SetDCBrushColor(dc, color);
            FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        };
        fill({0,0,560,240}, RGB(15,29,32));
        SetBkMode(dc, TRANSPARENT);
        auto label = [&](const wchar_t* text, int y, int size, COLORREF color) {
            HFONT font = CreateFontW(-size,0,0,0,FW_NORMAL,0,0,0,DEFAULT_CHARSET,
                0,0,ANTIALIASED_QUALITY,0,L"Yu Gothic UI");
            auto oldFont = SelectObject(dc, font);
            SetTextColor(dc, color);
            RECT line{0,y,560,y+size+18};
            DrawTextW(dc,text,-1,&line,DT_SINGLELINE | DT_CENTER | DT_VCENTER);
            SelectObject(dc,oldFont);
            DeleteObject(font);
        };
        label(L"T E R R A   E T   C A E L U M",54,26,RGB(234,231,213));
        const auto stage = startupStage.load();
        label(stage == Stage::Graphics ? L"景色を読み込んでいます" :
            stage == Stage::Audio ? L"音を準備しています" : L"最初の画面を描いています",
            115,18,RGB(175,203,195));
        fill({100,179,460,181}, RGB(50,72,74));
        // 残り時間は予測できないので、線を往復させて処理中であることを伝える。
        const int x = 100 + static_cast<int>(144 * (1 - std::cos(GetTickCount64() * 0.003)));
        fill({x,179,x+72,181}, RGB(202,214,193));
        BitBlt(target,0,0,560,240,dc,0,0,SRCCOPY);
        SelectObject(dc,oldBitmap);
        DeleteObject(bitmap);
        DeleteDC(dc);
        EndPaint(hwnd,&paint);
        return 0;
    }

    // GPUの初期化中も、ロード画面の描画と入力を独立して処理する。
    void Show(std::stop_token stop, HINSTANCE instance)
    {
        WNDCLASSW wc{};
        wc.hInstance = instance;
        wc.lpfnWndProc = LoadingProcedure;
        wc.lpszClassName = L"TerraStartup";
        wc.hCursor = LoadCursorW(nullptr,IDC_ARROW);
        if (!RegisterClassW(&wc)) return;
        HWND panel = CreateWindowExW(WS_EX_APPWINDOW,wc.lpszClassName,L"TERRA ET CAELUM | LOADING",
            WS_POPUP | WS_VISIBLE,(GetSystemMetrics(SM_CXSCREEN)-560)/2,
            (GetSystemMetrics(SM_CYSCREEN)-240)/2,560,240,nullptr,nullptr,instance,nullptr);
        while (!stop.stop_requested() && IsWindow(panel))
        {
            MSG msg{};
            while (PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) DispatchMessageW(&msg);
            if (!IsWindow(panel)) break;
            RedrawWindow(panel,nullptr,nullptr,RDW_INVALIDATE | RDW_UPDATENOW);
            MsgWaitForMultipleObjects(0,nullptr,FALSE,33,QS_ALLINPUT);
        }
        if (IsWindow(panel)) DestroyWindow(panel);
        UnregisterClassW(wc.lpszClassName,instance);
    }
}

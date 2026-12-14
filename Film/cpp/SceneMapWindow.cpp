// ============================================================
// ファイル: SceneMapWindow.cpp
// 配置を上から見て直す編集窓。川辺の木や氷の壁など、置いた物の位置を目で見て動かすため。
// 本編の画面とは分けて、直す作業で映像の見え方を汚さない。
// ============================================================

#include "SceneMapWindow.h"

#include "Renderer.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <exception>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string_view>

// ---- 地図の見た目と部品 ----
namespace
{
    constexpr wchar_t MapClass[] = L"FragmentsSceneMap";
    constexpr int StageControl = 1;
    constexpr int SaveControl = 2;
    constexpr int ResetControl = 3;
    constexpr int FitControl = 4;
    constexpr int VisibilityControl = 5;
    constexpr int StrikeControl = 6;
    constexpr std::array<const wchar_t*, 5> StageNames{L"ICE", L"FOREST", L"CLOUD", L"STORM", L"AFTER STORM"};
    constexpr COLORREF Background = RGB(19, 25, 34);
    constexpr COLORREF Grid = RGB(46, 59, 73);
    constexpr COLORREF Text = RGB(225, 235, 244);
    constexpr COLORREF Marker = RGB(104, 177, 190);
    constexpr COLORREF Selected = RGB(255, 190, 103);

    // 地図を描く範囲。上の操作部品と下の状態表示を避ける。
    RECT MapRect(const RECT& client)
    {

        return {18, 86, std::max(19L, client.right - 18), std::max(87L, client.bottom - 60)};
    }

    // 地図の縮尺。縦横で小さい方に合わせ、形を潰さない。
    // 前提: width/depthは0でないこと。
    float MapScale(const RECT& rect, float width, float depth)
    {

        const float pixelsPerMetreX = static_cast<float>(rect.right - rect.left) / width;
        const float pixelsPerMetreZ = static_cast<float>(rect.bottom - rect.top) / depth;
        return std::min(pixelsPerMetreX, pixelsPerMetreZ);
    }

    // 操作部品を1つ足す。所有権は親窓に付き、親が閉じれば一緒に消える。
    // 仕様: idはボタンや選択欄を見分ける番号。戻り値は借り物のハンドル。
    HWND AddControl(HWND parent, const wchar_t* kind, const wchar_t* text, DWORD style,
        int x, int id, int width, int height, int y = 16)
    {

        const HWND control = CreateWindowExW(0, kind, text, WS_CHILD | WS_VISIBLE | style,
            x, y, width, height, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        return control;
    }
}

// ---- 編集窓の開閉 ----
// 開いていれば閉じ、閉じていれば開く。
// 仕様: ownerは本窓。renderer/sequence/layoutは参照で受け取り、ポインタとして借りるだけ。
// 所有権: 借りた実体はMain側が持つ。編集窓が開いている間は生きている前提で、ここでは消さない。
// 失敗時: 窓が作れなければ開かないまま帰る。呼び側はIsOpenで確かめる。
void SceneMapWindow::Toggle(HWND owner, Renderer& renderer, CinematicSequence& sequence, SceneLayout& layout, bool visible)
{

    if (IsOpen()) { Close(); return; }
    const auto instance = reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(owner, GWLP_HINSTANCE));
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = WindowProcedure;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = MapClass;
    if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
        return;

    m_renderer = &renderer;
    m_sequence = &sequence;
    m_layout = &layout;
    m_owner = owner;

    const HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, MapClass, L"\u30b7\u30fc\u30f3\u30de\u30c3\u30d7",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 700, 560,
        owner, nullptr, instance, this);
    if (window && visible)
    {
        ShowWindow(window, SW_SHOWNORMAL);
        SetFocus(window);
    }
}

// 編集窓を閉じる。開いていなければ何もしない。
// 順番: 閉じた通知は窓が消える途中で本窓へ届く。再生を戻す判断は本窓側がする。
void SceneMapWindow::Close()
{

    if (m_window) DestroyWindow(m_window);
}

// 窓の生成時にこの実体を結び付け、以後のメッセージをOnMessageへ渡す。
// 所有権: 結び付けは借り物。実体はMain側にあり、窓より長く生きる前提。
// 失敗時: 結び付けが無い窓では既定処理へ回す。
LRESULT CALLBACK SceneMapWindow::WindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{

    if (message == WM_NCCREATE)
    {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        auto* map = static_cast<SceneMapWindow*>(create->lpCreateParams);
        map->m_window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(map));
    }
    auto* map = reinterpret_cast<SceneMapWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!map) return DefWindowProcW(window, message, wParam, lParam);
    if (message == WM_NCDESTROY)
    {
        map->m_window = nullptr;
        PostMessageW(map->m_owner, ClosedMessage, 0, 0);
        return DefWindowProcW(window, message, wParam, lParam);
    }
    return map->OnMessage(message, wParam, lParam);
}

// ---- 編集窓の操作 ----
// 仕様: 場面の切替、保存、選択、ドラッグ、拡大縮小、キーでの微調整を受け持つ。
// 前提: 開いた時点で再生は止める。動く画の上で位置を直すと、どこを直したか分からなくなるため。
// 所有権: 描画用の裏画面はこの処理の中で作って消す。外へ持ち出さない。
LRESULT SceneMapWindow::OnMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
    case WM_CREATE:
    {

        if (m_sequence->CurrentFrame().stage == CinematicStage::End)
            m_sequence->SeekBy(-0.5f * CinematicSequence::SceneDuration);
        if (m_sequence->CurrentFrame().playing) m_sequence->TogglePause();
        m_scenes = AddControl(m_window, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, 18, StageControl, 200, 210);
        for (const auto* name : StageNames)
            SendMessageW(m_scenes, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name));
        const int current = std::clamp(static_cast<int>(m_sequence->CurrentFrame().stage) -
            static_cast<int>(CinematicStage::Ice), 0, 4);
        SendMessageW(m_scenes, CB_SETCURSEL, current, 0);
        EnableWindow(m_scenes, !m_sequence->ForestOnly());
        AddControl(m_window, L"BUTTON", L"\u4fdd\u5b58", BS_PUSHBUTTON, 234, SaveControl, 72, 30);
        AddControl(m_window, L"BUTTON", L"\u9078\u629e\u3092\u5143\u306b\u623b\u3059", BS_PUSHBUTTON, 318, ResetControl, 135, 30);
        AddControl(m_window, L"BUTTON", L"\u5168\u4f53\u3092\u8868\u793a", BS_PUSHBUTTON, 465, FitControl, 110, 30);
        AddControl(m_window, L"BUTTON", L"\u8868\u793a\u5207\u66ff", BS_PUSHBUTTON, 585, VisibilityControl, 85, 30);
        AddControl(m_window, L"BUTTON", L"\u96f7\u3092\u8ffd\u52a0", BS_PUSHBUTTON, 575, StrikeControl, 95, 28, 48);
        m_objects = m_renderer->MapObjects(m_sequence->CurrentFrame());
        m_selected.reset();
        Refit();
        return 0;
    }
    case WM_GETMINMAXINFO:
    {
        auto& info = *reinterpret_cast<MINMAXINFO*>(lParam);
        info.ptMinTrackSize = {700, 370};
        return 0;
    }
    case WM_COMMAND:

        if (LOWORD(wParam) == StageControl)
        {
            if (HIWORD(wParam) != CBN_SELCHANGE) return 0;
            SetStage(static_cast<int>(SendMessageW(m_scenes, CB_GETCURSEL, 0, 0)));
        }
        else if (HIWORD(wParam) != BN_CLICKED) return 0;
        if (LOWORD(wParam) == SaveControl) Save();
        if (LOWORD(wParam) == ResetControl && m_selected)
        {
            const auto stage = m_sequence->CurrentFrame().stage;
            const auto index = *m_selected;
            if (m_layout->Reset(stage, m_objects[index].id))
            {
                m_dirty = true;
                m_objects = m_renderer->MapObjects(m_sequence->CurrentFrame());
            }
        }
        if (LOWORD(wParam) == FitControl) Refit();
        if (LOWORD(wParam) == VisibilityControl && m_selected)
            m_layout->ToggleVisibility(m_sequence->CurrentFrame().stage, m_objects[*m_selected].id);
        if (LOWORD(wParam) == StrikeControl)
        {
            const auto frame = m_sequence->CurrentFrame();
            m_layout->AddDebugStrike(frame.stage, frame.stageTime);
        }
        SetFocus(m_window);
        InvalidateRect(m_window, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN:
        SetFocus(m_window);
        Select({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        return 0;
    case WM_MOUSEMOVE:
        if (m_dragging) Drag({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        return 0;
    case WM_LBUTTONUP:
        if (m_dragging)
        {
            Drag({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            ReleaseCapture();
        }
        return 0;
    case WM_CAPTURECHANGED:
        m_dragging = false;
        return 0;
    case WM_MOUSEWHEEL:
    {
        POINT mouse{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(m_window, &mouse);
        RECT client{};
        GetClientRect(m_window, &client);
        const auto rect = MapRect(client);
        if (m_dragging || !PtInRect(&rect, mouse)) return 0;

        const float before = MapScale(rect, m_mapWidth, m_mapDepth);
        const float multiplier = GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? 0.8f : 1.25f;
        m_mapWidth = std::clamp(m_mapWidth * multiplier, 2.0f, 4000.0f);
        m_mapDepth = std::clamp(m_mapDepth * multiplier, 2.0f, 4000.0f);
        const float after = MapScale(rect, m_mapWidth, m_mapDepth);
        const float centrePixelX = (rect.left + rect.right) * 0.5f;
        const float centrePixelY = (rect.top + rect.bottom) * 0.5f;
        // 拡大しても、マウスの下にある木が同じ位置に見えるよう地図の中心をずらす。
        const float oldMetresPerPixel = 1.0f / before;
        const float newMetresPerPixel = 1.0f / after;
        const float metresPerPixelChange = oldMetresPerPixel - newMetresPerPixel;
        m_centerX += (mouse.x - centrePixelX) * metresPerPixelChange;
        m_centerZ -= (mouse.y - centrePixelY) * metresPerPixelChange;
        InvalidateRect(m_window, nullptr, FALSE);
        return 0;
    }
    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE || wParam == VK_BACK) { Close(); return 0; }
        if (wParam == 'S' && (GetKeyState(VK_CONTROL) & 0x8000)) { Save(); return 0; }
        if (m_selected)
        {
            const float step = (GetKeyState(VK_SHIFT) & 0x8000) ? 2.0f : 0.25f;
            switch (wParam)
            {
            case VK_LEFT: Nudge(-step, 0, 0); return 0;
            case VK_RIGHT: Nudge(step, 0, 0); return 0;
            case VK_UP: Nudge(0, 0, step); return 0;
            case VK_DOWN: Nudge(0, 0, -step); return 0;
            case VK_PRIOR: Nudge(0, step, 0); return 0;
            case VK_NEXT: Nudge(0, -step, 0); return 0;
            }
        }
        break;
    case WM_SIZE:
        InvalidateRect(m_window, nullptr, FALSE);
        return 0;
    case WM_PAINT:
    {
        PAINTSTRUCT paint{};
        HDC dc = BeginPaint(m_window, &paint);
        RECT bounds{};
        GetClientRect(m_window, &bounds);

        HDC buffer = CreateCompatibleDC(dc);
        HBITMAP bitmap = CreateCompatibleBitmap(dc, bounds.right, bounds.bottom);
        if (buffer && bitmap)
        {
            const auto previous = SelectObject(buffer, bitmap);
            Draw(buffer, bounds);
            BitBlt(dc, 0, 0, bounds.right, bounds.bottom, buffer, 0, 0, SRCCOPY);
            SelectObject(buffer, previous);
        }
        else Draw(dc, bounds);
        if (bitmap) DeleteObject(bitmap);
        if (buffer) DeleteDC(buffer);
        EndPaint(m_window, &paint);
        return 0;
    }
    }
    return DefWindowProcW(m_window, message, wParam, lParam);
}

// 編集する場面を切り替え、その場面の見やすい時刻で止める。
// 仕様: 森林のみ表示中や範囲外の番号では何もしない。
// 順番: 時刻を移す→止める→物の一覧を取り直す→本窓へ知らせる。自由カメラの判定を合わせるため。
void SceneMapWindow::SetStage(int index)
{
    if (index < 0 || index >= static_cast<int>(StageNames.size()) || m_sequence->ForestOnly()) return;

    constexpr float PreviewSeconds[]{8.0f, 7.5f, 8.0f, 8.0f, 8.0f};
    const float sceneStart = index * CinematicSequence::SceneDuration;
    const float target = sceneStart + PreviewSeconds[index];
    m_sequence->SeekBy(target - m_sequence->CurrentFrame().elapsed);
    if (m_sequence->CurrentFrame().playing) m_sequence->TogglePause();
    m_objects = m_renderer->MapObjects(m_sequence->CurrentFrame());
    m_selected.reset();
    Refit();
    SendMessageW(m_owner, StageChangedMessage, 0, 0);
}

// 物とカメラが全部入るよう地図の中心と広さを決め直す。
// 前提: 物の一覧が今の場面のものであること。場面を変えたら取り直してから呼ぶ。
void SceneMapWindow::Refit()
{
    const auto stage = m_sequence->CurrentFrame().stage;
    const auto camera = m_sequence->CurrentFrame().camera.position;
    const float minimumSize = stage == CinematicStage::Ice ? 24.0f : 45.0f;

    float minX = camera[0], maxX = camera[0], minZ = camera[2], maxZ = camera[2];
    for (const auto& object : m_objects)
    {
        minX = std::min(minX, object.position.x);
        maxX = std::max(maxX, object.position.x);
        minZ = std::min(minZ, object.position.z);
        maxZ = std::max(maxZ, object.position.z);
    }
    m_centerX = (maxX + minX) * 0.5f;
    m_centerZ = (maxZ + minZ) * 0.5f;
    m_mapWidth = std::max(minimumSize, (maxX - minX) * 1.18f);
    m_mapDepth = std::max(minimumSize, (maxZ - minZ) * 1.18f);
}

// 地図を描く。格子、カメラの軌道、物の点、選択中の名前と位置。
// 仕様: dcは呼び側が用意した描画先の借り物。ここでは閉じない。状態も変えない。
// 意図: カメラがどこを通るか見えないと、直した位置が画に入るか判断できない。
void SceneMapWindow::Draw(HDC dc, const RECT& client) const
{
    SetDCBrushColor(dc, Background);
    FillRect(dc, &client, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    const int state = SaveDC(dc);
    SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, Text);
    const auto label = [&](int x, int y, std::wstring_view text)
    {
        TextOutW(dc, x, y, text.data(), static_cast<int>(text.size()));
    };
    label(18, 59, L"\u30c9\u30e9\u30c3\u30b0 XZ  |  \u30db\u30a4\u30fc\u30eb \u62e1\u5927\u30fb\u7e2e\u5c0f  |  PgUp / PgDn Y  |  Ctrl+S \u4fdd\u5b58");
    const RECT rect = MapRect(client);
    const float scale = MapScale(rect, m_mapWidth, m_mapDepth);
    const float cx = (rect.left + rect.right) * 0.5f;
    const float cy = (rect.top + rect.bottom) * 0.5f;
    const auto screen = [&](float x, float z)
    {

        const float pixelX = cx + (x - m_centerX) * scale;
        const float pixelY = cy - (z - m_centerZ) * scale;
        return POINT{std::lround(pixelX), std::lround(pixelY)};
    };
    IntersectClipRect(dc, rect.left, rect.top, rect.right, rect.bottom);
    SelectObject(dc, GetStockObject(DC_PEN));
    SetDCPenColor(dc, Grid);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    Rectangle(dc, rect.left, rect.top, rect.right, rect.bottom);
    const float gridStep = scale >= 7.0f ? 5.0f : scale >= 2.0f ? 10.0f : 50.0f;
    const int pixels = std::max(12, static_cast<int>(std::lround(gridStep * scale)));

    const auto origin = screen(0, 0);
    const int firstGridX = rect.left + ((origin.x - rect.left) % pixels + pixels) % pixels;
    const int firstGridY = rect.top + ((origin.y - rect.top) % pixels + pixels) % pixels;
    for (int x = firstGridX; x < rect.right; x += pixels)
    {
        MoveToEx(dc, x, rect.top, nullptr);
        LineTo(dc, x, rect.bottom);
    }
    for (int y = firstGridY; y < rect.bottom; y += pixels)
    {
        MoveToEx(dc, rect.left, y, nullptr);
        LineTo(dc, rect.right, y);
    }
    const auto frame = m_sequence->CurrentFrame();

    using CameraAtTime = CameraState (*)(float);
    constexpr std::array<CameraAtTime, 5> paths{
        [](float time) { return EvaluateIceCamera(time); },
        EvaluateForestCamera, EvaluateCloudCamera, EvaluateStormCamera, EvaluateAfterStormCamera};
    const auto pathIndex = static_cast<int>(frame.stage) - static_cast<int>(CinematicStage::Ice);
    if (pathIndex >= 0 && pathIndex < static_cast<int>(paths.size()))
    {
        SetDCPenColor(dc, RGB(116, 127, 155));
        for (int sample = 0; sample <= 90; ++sample)
        {
            const auto camera = paths[pathIndex](sample * 0.2f);
            const auto point = screen(camera.position[0], camera.position[2]);
            if (sample == 0) MoveToEx(dc, point.x, point.y, nullptr);
            else LineTo(dc, point.x, point.y);
        }
    }
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(NULL_PEN));
    for (std::size_t index = 0; index < m_objects.size(); ++index)
    {
        const auto& object = m_objects[index];
        const auto point = screen(object.position.x, object.position.z);
        const int radius = m_selected == index ? 7 : 4;
        SetDCBrushColor(dc, m_selected == index ? Selected : Marker);
        Ellipse(dc, point.x - radius, point.y - radius, point.x + radius + 1, point.y + radius + 1);
    }
    const auto camera = frame.camera.position;
    const auto cameraPoint = screen(camera[0], camera[2]);
    SetTextColor(dc, Text);
    label(cameraPoint.x + 6, cameraPoint.y - 6, L"\u30ab\u30e1\u30e9");
    label(rect.left + 8, rect.top + 8, L"+Z \u2191   +X \u2192");
    RestoreDC(dc, state);

    SelectObject(dc, GetStockObject(DEFAULT_GUI_FONT));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, Text);
    std::wostringstream status;
    status << m_objects.size() << L" \u500b";
    if (m_selected)
    {
        const auto& model = m_objects[*m_selected];
        status << L"  |  " << model.name << L" #" << model.id << std::fixed << std::setprecision(2)
            << L"   X " << model.position.x << L"   Y " << model.position.y << L"   Z " << model.position.z;
    }
    if (m_dirty) status << L"   |   \u672a\u4fdd\u5b58";
    label(18, client.bottom - 40, status.str());
}

// 押した位置に一番近い物を選ぶ。遠ければ選択を外す。
// 仕様: 選べたらドラッグ開始として掴む。掴んだら離すまでマウスをこの窓が受け取る。
// 前提: mouseはクライアント座標。
void SceneMapWindow::Select(POINT mouse)
{
    RECT client{};
    GetClientRect(m_window, &client);
    const RECT rect = MapRect(client);
    if (!PtInRect(&rect, mouse)) return;
    m_selected.reset();
    const float scale = MapScale(rect, m_mapWidth, m_mapDepth);
    // 画面の中心から何ピクセル離れたかを、地図上のメートルに直す。
    const float centrePixelX = (rect.left + rect.right) * 0.5f;
    const float centrePixelY = (rect.top + rect.bottom) * 0.5f;
    const float x = m_centerX + (mouse.x - centrePixelX) / scale;
    // 画面では下がプラス、地図では上が奥（Zのプラス）なので引く。
    const float z = m_centerZ - (mouse.y - centrePixelY) / scale;

    constexpr float hitRadiusPixels = 12.0f;
    // 拡大率が変わっても、画面上では半径12ピクセルの範囲で選べるようにする。
    const float squaredPixelsPerMetre = scale * scale;
    float nearestSquaredMetres = hitRadiusPixels * hitRadiusPixels / squaredPixelsPerMetre;
    for (std::size_t index = 0; index < m_objects.size(); ++index)
    {
        const auto& position = m_objects[index].position;
        const float dx = x - position.x, dz = z - position.z;
        // 近い順は二乗しても同じ。候補ごとに平方根を計算せずに済む。
        const float squaredMetres = dx * dx + dz * dz;
        if (squaredMetres > nearestSquaredMetres) continue;
        nearestSquaredMetres = squaredMetres;
        m_selected = index;
    }
    if (m_selected)
    {
        m_dragStart = mouse;
        m_dragInitialOffset = m_layout->Offset(m_sequence->CurrentFrame().stage, m_objects[*m_selected].id);
        m_dragging = true;
        SetCapture(m_window);
    }
    InvalidateRect(m_window, nullptr, FALSE);
}

// ドラッグ量を地図の縮尺で世界の量へ直し、ずらしへ足す。
// マウスを押した位置からの移動量を毎回計算する。同じ移動を二度足さないため。
void SceneMapWindow::Drag(POINT mouse)
{
    RECT bounds{};
    GetClientRect(m_window, &bounds);
    const float scale = MapScale(MapRect(bounds), m_mapWidth, m_mapDepth);
    const auto stage = m_sequence->CurrentFrame().stage;

    const float dragXMetres = (mouse.x - m_dragStart.x) / scale;
    const float dragZMetres = (mouse.y - m_dragStart.y) / scale;
    const float requestedX = m_dragInitialOffset.x + dragXMetres;
    const float requestedZ = m_dragInitialOffset.z - dragZMetres;
    const auto current = m_layout->Offset(stage, m_objects[*m_selected].id);
    // Nudge は目標位置ではなく、今いる場所から動く量を受け取る。高さは変えない。
    const float remainingX = requestedX - current.x;
    const float remainingZ = requestedZ - current.z;
    Nudge(remainingX, 0.0f, remainingZ);
}

// 選択中の物を少し動かす。空の場面は広いので、許す量も大きくする。
// 仕様: 動かせたら未保存として印を付ける。範囲外へは出さない。
// 前提: 選択中の物があること。
void SceneMapWindow::Nudge(float dx, float dy, float dz)
{
    auto& model = m_objects[*m_selected];
    const auto stage = m_sequence->CurrentFrame().stage;
    const auto old = m_layout->Offset(stage, model.id);

    const bool editAtmosphericScene = stage >= CinematicStage::Cloud;
    const float horizontal = editAtmosphericScene ? 160.0f : 120.0f;
    const float vertical = editAtmosphericScene ? 35.0f : 25.0f;
    const DirectX::XMFLOAT3 next{
        std::clamp(old.x + dx, -horizontal, horizontal),
        std::clamp(old.y + dy, -vertical, vertical),
        std::clamp(old.z + dz, -horizontal, horizontal)};
    if (!m_layout->SetOffset(stage, model.id, next)) return;

    // 地図の端では指定した量を全部動かせない。実際に保存できた差だけ表示に反映する。
    model.position.x += next.x - old.x;
    model.position.y += next.y - old.y;
    model.position.z += next.z - old.z;
    m_dirty = true;
    InvalidateRect(m_window, nullptr, FALSE);
}

// 今のずらしを保存する。
// 失敗時: 画面に理由を出し、未保存の印は残す。保存できたつもりにしない。
void SceneMapWindow::Save()
{
    try
    {

        m_layout->Save(SceneLayout::StoragePath());
        m_dirty = false;
    }
    catch (const std::exception& error)
    {
        MessageBoxA(m_window, error.what(), "Could not save the scene layout", MB_OK | MB_ICONERROR);
    }
    InvalidateRect(m_window, nullptr, FALSE);
}

// ---- 自己テスト ----
// 全場面で、選ぶ・ドラッグする・高さを変える・保存して読み直すまでを実際に操作して確かめる。
// 仕様: evidenceへ保存ファイルの証拠を残す。期待と違えば例外。
// 所有権: renderer/sequence/layoutは借り物。終わった後の窓の後片付けは呼び側。
void SceneMapWindow::VerifyEdits(const std::filesystem::path& evidence)
{

    if (!IsOpen() || m_sequence->CurrentFrame().playing)
        throw std::runtime_error("The map failed to pause playback.");
    std::filesystem::create_directories(evidence);
    for (int index = 0; index < static_cast<int>(StageNames.size()); ++index)
    {
        SendMessageW(m_scenes, CB_SETCURSEL, index, 0);
        SendMessageW(m_window, WM_COMMAND, MAKEWPARAM(StageControl, CBN_SELCHANGE), reinterpret_cast<LPARAM>(m_scenes));
        const auto frame = m_sequence->CurrentFrame();
        if (frame.playing || frame.stage != static_cast<CinematicStage>(static_cast<int>(CinematicStage::Ice) + index) ||
            m_objects.empty())
            throw std::runtime_error("The map did not load the selected scene and its handles.");

        RECT client{};
        GetClientRect(m_window, &client);
        const auto rect = MapRect(client);
        const float scale = MapScale(rect, m_mapWidth, m_mapDepth);
        const auto start = m_objects.front().position;
        // テスト用のクリック位置を、実際のモデルの座標から求める。
        const float centreX = (rect.left + rect.right) * 0.5f;
        const float centreY = (rect.top + rect.bottom) * 0.5f;
        const auto x = std::lround(centreX + (start.x - m_centerX) * scale);
        const auto y = std::lround(centreY - (start.z - m_centerZ) * scale);
        SendMessageW(m_window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
        if (!m_selected) throw std::runtime_error("The map did not select a model.");
        const auto id = m_objects[*m_selected].id;
        // 右下へドラッグしてからPage Upで持ち上げる。Xと高さは増え、奥行きは減るはず。
        SendMessageW(m_window, WM_LBUTTONUP, 0, MAKELPARAM(x + 32, y + 12));
        SendMessageW(m_window, WM_KEYDOWN, VK_PRIOR, 0);

        const auto offset = m_layout->Offset(frame.stage, id);
        if (offset.x <= 0 || offset.y <= 0 || offset.z >= 0)
            throw std::runtime_error("Map input did not update all three placement coordinates.");
        m_renderer->Render(frame);
        m_renderer->ValidateGpu();
    }
    const auto layoutPath = evidence / L"SceneLayout.txt";
    m_layout->Save(layoutPath);
    SceneLayout restored;
    if (!restored.Load(layoutPath)) throw std::runtime_error("Map placement could not be reopened.");
    for (std::size_t index = 0; index < StageNames.size(); ++index)
        if (!restored.HasOverrides(static_cast<CinematicStage>(static_cast<int>(CinematicStage::Ice) + index)))
            throw std::runtime_error("A saved scene placement was missing.");
}

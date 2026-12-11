// ============================================================
// ファイル: SceneMapWindow.h
// 配置を上から見て動かすための編集窓。
// 見た目を確かめながらずらして、そのまま保存できるようにしたい。
// ============================================================
#pragma once

#include "SceneLayout.h"

#include <Windows.h>

class Renderer;
class CinematicSequence;

// 実体はMain.cppのg_sceneMap。renderer / sequence / layoutは借り物で、
// 窓が開いている間、持ち主より先に消えてはいけない。
// Toggleで開閉し、閉じたらClosedMessageをownerへ送る。
class SceneMapWindow final
{
public:
    static constexpr UINT ClosedMessage = WM_APP + 1;
    static constexpr UINT StageChangedMessage = WM_APP + 2;
    // ownerは通知先の窓。visibleを偽にすると出さずに開く（確認用）。
    // 開いているときに呼ぶと閉じる。
    void Toggle(HWND owner, Renderer& renderer, CinematicSequence& sequence, SceneLayout& layout, bool visible = true);
    void Close();
    bool IsOpen() const { return m_window != nullptr; }
    // 確認用。開いた状態で呼ぶこと。evidenceへ保存して読み直し、合わなければ例外。
    void VerifyEdits(const std::filesystem::path& evidence);

private:
    static LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT OnMessage(UINT message, WPARAM wParam, LPARAM lParam);
    void SetStage(int index);
    void Draw(HDC dc, const RECT& client) const;
    void Refit();
    void Select(POINT mouse);
    void Drag(POINT mouse);
    void Nudge(float dx, float dy, float dz);
    void Save();

    // m_window / m_owner / m_scenesは窓のハンドルで、閉じたらm_windowはnullptrに戻る。
    // m_objectsは表示用に写した一覧で、元の配置そのものではない。
    HWND m_window = nullptr;
    HWND m_owner = nullptr;
    HWND m_scenes = nullptr;
    Renderer* m_renderer = nullptr;
    CinematicSequence* m_sequence = nullptr;
    SceneLayout* m_layout = nullptr;
    std::vector<SceneLayoutObject> m_objects;
    std::optional<std::size_t> m_selected;
    DirectX::XMFLOAT3 m_dragInitialOffset{};
    POINT m_dragStart{};
    float m_centerX = 0.0f, m_centerZ = 0.0f, m_mapWidth = 1.0f, m_mapDepth = 1.0f;
    bool m_dragging = false;
    bool m_dirty = false;
};

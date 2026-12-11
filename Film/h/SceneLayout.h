// ============================================================
// ファイル: SceneLayout.h
// 置いた物を後から動かすための上書き。元の配置は変えず、ずらした分と隠した物だけを持つ。
// 見た目を確かめながらずらして、元の表を汚さずに保存できるようにしたい。
// ============================================================
#pragma once

#include "CinematicScene.h"

#include <cstddef>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// 編集画面に出す1件。idは対応付けの番号、positionは上書きを足した後の位置（メートル）。
struct SceneLayoutObject
{
    std::uint32_t id;
    std::wstring name;
    DirectX::XMFLOAT3 position;
};


// 実体はMain.cppのg_sceneLayoutで、プロセスの間ずっと生きる。
// Rendererとシーンマップは借りて読むだけ。変更のたびにRevisionが増えるので、
// 描画側はこれを見て作り直すか決める。
class SceneLayout final
{
public:
    static constexpr std::uint32_t CloudFieldId = 1;
    static constexpr std::uint32_t StrikeTargetId = 2;
    // DebugStrikeは確認用の雷。AddDebugStrikeは今の場面に1発足し、足せたら真。
    // ActiveDebugStrikeは光っている間だけ、位置と経過秒を返す。
    struct DebugStrike { CinematicStage stage; float time; DirectX::XMFLOAT3 position; };
    bool AddDebugStrike(CinematicStage stage, float time);
    std::optional<std::pair<DebugStrike, float>> ActiveDebugStrike(CinematicStage stage, float time, bool playing) const;

    // ModelId: 物が編集対象ならその番号、対象外ならnullopt。
    // Objects: 編集画面用の一覧を値で返す。meshNameは名前を引くための借り物で、無くてもよい。
    static std::optional<std::uint32_t> ModelId(CinematicStage stage, const SceneObject& object);
    std::vector<SceneLayoutObject> Objects(CinematicStage stage, const SceneSnapshot& authoredScene,
        const std::function<std::string_view(std::uint32_t)>& meshName = {}) const;
    // Offsetは上書きがなければ0。SetOffset / Reset / ToggleVisibilityは、
    // 変わったら真、対象外や同じ値なら偽。ずらし量の単位はメートル。
    DirectX::XMFLOAT3 Offset(CinematicStage stage, std::uint32_t id) const;
    DirectX::XMFLOAT3 RiverObstacleOffset(std::size_t index) const;
    bool HasOverrides(CinematicStage stage) const;
    bool SetOffset(CinematicStage stage, std::uint32_t id, DirectX::XMFLOAT3 offset);
    bool Reset(CinematicStage stage, std::uint32_t id);
    bool ToggleVisibility(CinematicStage stage, std::uint32_t id);
    std::uint64_t Revision() const { return m_revision; }


    // 上書きをsceneへ直接かける。隠した物は取り除く。
    // 呼ぶ前にsceneは元の配置で組み立てておくこと。
    void Apply(CinematicStage stage, SceneSnapshot& scene) const;

    // 保存先はLocalAppData配下。Loadはファイルが無ければ偽で今の上書きはそのまま、
    // 壊れていたら例外。Saveは途中で失敗しても元のファイルが壊れないよう置き換える。
    static std::filesystem::path StoragePath();
    bool Load(const std::filesystem::path& path);
    void Save(const std::filesystem::path& path) const;

private:
    using Key = std::pair<CinematicStage, std::uint32_t>;
    std::map<Key, DirectX::XMFLOAT3> m_offsets;
    std::set<Key> m_hidden;
    std::vector<DebugStrike> m_debugStrikes;
    std::chrono::steady_clock::time_point m_debugPreviewStart{};
    std::uint64_t m_revision = 0;
};

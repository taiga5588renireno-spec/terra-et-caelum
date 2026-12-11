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

struct SceneLayoutObject
{
    std::uint32_t id;
    std::wstring name;
    DirectX::XMFLOAT3 position;
};


class SceneLayout final
{
public:
    static constexpr std::uint32_t CloudFieldId = 1;
    static constexpr std::uint32_t StrikeTargetId = 2;
    struct DebugStrike { CinematicStage stage; float time; DirectX::XMFLOAT3 position; };
    bool AddDebugStrike(CinematicStage stage, float time);
    std::optional<std::pair<DebugStrike, float>> ActiveDebugStrike(CinematicStage stage, float time, bool playing) const;

    static std::optional<std::uint32_t> ModelId(CinematicStage stage, const SceneObject& object);
    std::vector<SceneLayoutObject> Objects(CinematicStage stage, const SceneSnapshot& authoredScene,
        const std::function<std::string_view(std::uint32_t)>& meshName = {}) const;
    DirectX::XMFLOAT3 Offset(CinematicStage stage, std::uint32_t id) const;
    DirectX::XMFLOAT3 RiverObstacleOffset(std::size_t index) const;
    bool HasOverrides(CinematicStage stage) const;
    bool SetOffset(CinematicStage stage, std::uint32_t id, DirectX::XMFLOAT3 offset);
    bool Reset(CinematicStage stage, std::uint32_t id);
    bool ToggleVisibility(CinematicStage stage, std::uint32_t id);
    std::uint64_t Revision() const { return m_revision; }


    void Apply(CinematicStage stage, SceneSnapshot& scene) const;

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

#include "SceneLayout.h"
#include "ForestLayoutData.h"
#include "RiverFlowData.h"

#include <Windows.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <unordered_set>

namespace
{
    using DirectX::XMFLOAT3;
    constexpr std::string_view FileHeader = "fragments-scene-layout 1";
    constexpr float MaxOffsetMetres = 2000.0f;
    constexpr std::uint32_t LeftBoards = 110;
    constexpr std::uint32_t RightBoards = 111;
    constexpr std::uint32_t NearBoards = 112;
    constexpr std::uint32_t FarBoards = 113;
    constexpr std::uint32_t Spotlight = 1160;

    constexpr std::array FileStages{
        std::pair{CinematicStage::Ice, std::string_view{"ICE"}},
        std::pair{CinematicStage::Forest, std::string_view{"FOREST"}},
        std::pair{CinematicStage::Cloud, std::string_view{"CLOUD"}},
        std::pair{CinematicStage::Storm, std::string_view{"STORM"}},
        std::pair{CinematicStage::AfterStorm, std::string_view{"AFTER_STORM"}}
    };

    bool IsAtmospheric(CinematicStage stage)
    {

        return stage == CinematicStage::Cloud || stage == CinematicStage::Storm || stage == CinematicStage::AfterStorm;
    }

    bool ValidId(CinematicStage stage, std::uint32_t id)
    {

        switch (stage)
        {
        case CinematicStage::Ice:
            return (id >= LeftBoards && id <= FarBoards) || id == Spotlight;
        case CinematicStage::Forest:
        {
            const auto entry = std::lower_bound(std::begin(ForestPlacements), std::end(ForestPlacements), id,
                [](const ForestPlacementData& placement, std::uint32_t key) { return placement.stableId < key; });
            return entry != std::end(ForestPlacements) && entry->stableId == id;
        }
        default:
            return IsAtmospheric(stage) &&
                (id == SceneLayout::CloudFieldId || id == SceneLayout::StrikeTargetId);
        }
    }

    bool ValidOffset(XMFLOAT3 offset)
    {

        return std::abs(offset.x) <= MaxOffsetMetres && std::abs(offset.y) <= MaxOffsetMetres &&
            std::abs(offset.z) <= MaxOffsetMetres;
    }

    bool Zero(XMFLOAT3 offset)
    {

        return offset.x == 0 && offset.y == 0 && offset.z == 0;
    }

    XMFLOAT3 Translate(XMFLOAT3 position, XMFLOAT3 offset)
    {

        return {position.x + offset.x, position.y + offset.y, position.z + offset.z};
    }

    std::wstring IceName(std::uint32_t id)
    {

        switch (id)
        {
        case LeftBoards: return L"リンク側壁（左）";
        case RightBoards: return L"リンク側壁（右）";
        case NearBoards: return L"リンク側壁（手前）";
        case FarBoards: return L"リンク側壁（奥）";
        default: return L"天井スポットライト";
        }
    }

    XMFLOAT3 CloudAnchor(CinematicStage stage)
    {

        switch (stage)
        {
        case CinematicStage::Cloud: return {3.0f, 34.0f, 72.0f};
        case CinematicStage::Storm: return {2.0f, 42.0f, 160.0f};
        default: return {0.0f, 44.0f, 245.0f};
        }
    }
}

std::optional<std::uint32_t> SceneLayout::ModelId(CinematicStage stage, const SceneObject& object)
{
    const auto id = object.stableId;
    if (stage == CinematicStage::Forest && object.mesh == PrimitiveMesh::Imported && id >= object.assetRange)
    {

        const auto placementId = id - object.assetRange;
        if (ValidId(stage, placementId)) return placementId;
    }
    if (stage != CinematicStage::Ice) return std::nullopt;
    if (id >= LeftBoards && id <= FarBoards) return id;
    if (id >= 114 && id <= 117) return id - 4;

    if (id >= 1000 && id <= 1014) return LeftBoards;
    if (id >= 1015 && id <= 1025) return NearBoards;
    if (id >= 1026 && id <= 1040) return RightBoards;
    if (id >= 1041 && id <= 1051) return FarBoards;
    if (id >= Spotlight && id <= 1168) return Spotlight;
    return std::nullopt;
}

std::vector<SceneLayoutObject> SceneLayout::Objects(CinematicStage stage, const SceneSnapshot& authoredScene,
    const std::function<std::string_view(std::uint32_t)>& meshName) const
{
    if (IsAtmospheric(stage))
    {

        const XMFLOAT3 cloudAnchor = CloudAnchor(stage);
        const XMFLOAT3 strikeAnchor = Translate(cloudAnchor, {10, 7, 14});
        return {{CloudFieldId, L"雲層", Translate(cloudAnchor, Offset(stage, CloudFieldId))},
            {StrikeTargetId, L"雷の発光位置", Translate(strikeAnchor, Offset(stage, StrikeTargetId))}};
    }

    std::vector<SceneLayoutObject> models;

    std::unordered_set<std::uint32_t> seen;
    for (const auto& object : authoredScene.objects)
    {
        const auto id = ModelId(stage, object);
        if (!id || !seen.insert(*id).second) continue;
        std::wstring name;
        if (stage == CinematicStage::Ice)
            name = IceName(*id);
        else if (meshName)
        {
            const auto model = meshName(object.assetMesh);
            name.assign(model.begin(), model.end());
        }
        if (name.empty()) name = L"モデル";
        const XMFLOAT3 position{object.world._41, object.world._42, object.world._43};
        models.push_back({*id, std::move(name), Translate(position, Offset(stage, *id))});
    }
    return models;
}

DirectX::XMFLOAT3 SceneLayout::Offset(CinematicStage stage, std::uint32_t id) const
{

    const auto found = m_offsets.find({stage, id});
    return found == m_offsets.end() ? XMFLOAT3{} : found->second;
}

DirectX::XMFLOAT3 SceneLayout::RiverObstacleOffset(std::size_t index) const
{

    return index < RiverFlow::ObstacleCount
        ? Offset(CinematicStage::Forest, RiverFlow::SourcePlacementIds[index]) : XMFLOAT3{};
}

bool SceneLayout::HasOverrides(CinematicStage stage) const
{
    const auto found = m_offsets.lower_bound({stage, 0});
    const auto hidden = m_hidden.lower_bound({stage, 0});

    const bool movedObjects = found != m_offsets.end() && found->first.first == stage;
    const bool hiddenObjects = hidden != m_hidden.end() && hidden->first == stage;
    return movedObjects || hiddenObjects;
}

bool SceneLayout::ToggleVisibility(CinematicStage stage, std::uint32_t id)
{
    if (stage != CinematicStage::Ice && stage != CinematicStage::Forest) return false;

    const Key key{stage, id};
    if (m_hidden.erase(key) == 0) m_hidden.insert(key);
    ++m_revision;
    return true;
}

bool SceneLayout::AddDebugStrike(CinematicStage stage, float time)
{
    if (!IsAtmospheric(stage)) return false;

    const auto origin = Translate(CloudAnchor(stage), {10, 7, 14});
    m_debugStrikes.push_back({stage, time, Translate(origin, Offset(stage, StrikeTargetId))});
    m_debugPreviewStart = std::chrono::steady_clock::now();
    ++m_revision;
    return true;
}

std::optional<std::pair<SceneLayout::DebugStrike, float>> SceneLayout::ActiveDebugStrike(
    CinematicStage stage, float time, bool playing) const
{

    if (!playing && !m_debugStrikes.empty())
    {
        const auto& strike = m_debugStrikes.back();
        const float age = std::chrono::duration<float>(std::chrono::steady_clock::now() - m_debugPreviewStart).count();
        if (strike.stage == stage && age < .65f) return std::pair{strike, age};
    }
    for (auto it = m_debugStrikes.rbegin(); playing && it != m_debugStrikes.rend(); ++it)
    {
        const float age = time - it->time;
        if (it->stage == stage && age >= 0 && age < .65f) return std::pair{*it, age};
    }
    return std::nullopt;
}

bool SceneLayout::SetOffset(CinematicStage stage, std::uint32_t id, XMFLOAT3 offset)
{

    if (!ValidId(stage, id) || !ValidOffset(offset)) return false;
    if (Zero(offset)) return Reset(stage, id);
    const auto old = Offset(stage, id);
    if (old.x == offset.x && old.y == offset.y && old.z == offset.z) return false;
    m_offsets.insert_or_assign({stage, id}, offset);
    ++m_revision;
    return true;
}

bool SceneLayout::Reset(CinematicStage stage, std::uint32_t id)
{

    if (m_offsets.erase({stage, id}) == 0) return false;
    ++m_revision;
    return true;
}


void SceneLayout::Apply(CinematicStage stage, SceneSnapshot& scene) const
{

    if (!HasOverrides(stage)) return;
    XMFLOAT3 minimum{}, maximum{};

    std::erase_if(scene.objects, [&](const SceneObject& object) {
        const auto id = ModelId(stage, object);
        return id && m_hidden.contains({stage, *id});
    });
    for (auto& object : scene.objects)
    {
        const auto id = ModelId(stage, object);
        if (!id) continue;
        const auto offset = Offset(stage, *id);
        if (Zero(offset)) continue;
        object.world._41 += offset.x;
        object.world._42 += offset.y;
        object.world._43 += offset.z;
        if (!object.castsShadow) continue;
        minimum = {std::min(minimum.x, offset.x), std::min(minimum.y, offset.y), std::min(minimum.z, offset.z)};
        maximum = {std::max(maximum.x, offset.x), std::max(maximum.y, offset.y), std::max(maximum.z, offset.z)};
    }

    scene.casterBounds.minimum = Translate(scene.casterBounds.minimum, minimum);
    scene.casterBounds.maximum = Translate(scene.casterBounds.maximum, maximum);
    if (stage == CinematicStage::Ice && scene.overrideLocalLights)
    {
        const auto offset = Offset(stage, Spotlight);
        scene.spotLight.position[0] += offset.x;
        scene.spotLight.position[1] += offset.y;
        scene.spotLight.position[2] += offset.z;

        scene.spotLight.direction[0] -= offset.x;
        scene.spotLight.direction[1] -= offset.y;
        scene.spotLight.direction[2] -= offset.z;
    }
}

std::filesystem::path SceneLayout::StoragePath()
{

    const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (!size) throw std::runtime_error("Could not locate Local AppData for the scene layout.");
    std::wstring localAppData(size, L'\0');
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData.data(), size);
    if (!length || length >= size) throw std::runtime_error("Could not read the scene layout directory.");
    localAppData.resize(length);
    return std::filesystem::path(localAppData) / L"FRAGMENTS" / L"SceneLayout.txt";
}

bool SceneLayout::Load(const std::filesystem::path& path)
{
    std::ifstream file(path);
    if (!file)
    {
        if (!std::filesystem::exists(path)) return false;
        throw std::runtime_error("Could not open the scene layout.");
    }
    std::string line;
    if (!std::getline(file, line) || line != FileHeader)
        throw std::runtime_error("Unsupported scene layout format.");


    decltype(m_offsets) loaded;
    while (std::getline(file, line))
    {
        if (line.empty()) continue;
        std::istringstream row(line);
        row.imbue(std::locale::classic());
        std::string stageName;
        std::string trailing;
        std::int64_t id = 0;
        XMFLOAT3 offset{};
        const bool parsedPlacement = static_cast<bool>(row >> stageName >> id >> offset.x >> offset.y >> offset.z);
        const bool hasExtraColumn = parsedPlacement && static_cast<bool>(row >> trailing);
        const bool idInRange = id > 0 && id <= std::numeric_limits<std::uint32_t>::max();
        if (!parsedPlacement || hasExtraColumn || !idInRange)
            throw std::runtime_error("Invalid scene layout row.");
        const auto stage = std::find_if(FileStages.begin(), FileStages.end(),
            [&](const auto& entry) { return entry.second == stageName; });
        const auto modelId = static_cast<std::uint32_t>(id);
        if (stage == FileStages.end() || !ValidId(stage->first, modelId) || !ValidOffset(offset) ||
            !loaded.emplace(Key{stage->first, modelId}, offset).second)
            throw std::runtime_error("Invalid or duplicate scene layout placement.");
    }
    if (!file.eof() || file.bad()) throw std::runtime_error("Could not read the entire scene layout.");

    std::erase_if(loaded, [](const auto& placement) { return Zero(placement.second); });
    m_offsets = std::move(loaded);
    ++m_revision;
    return true;
}

void SceneLayout::Save(const std::filesystem::path& path) const
{
    const auto destination = std::filesystem::absolute(path);
    const auto folder = destination.parent_path();
    std::filesystem::create_directories(folder);

    wchar_t candidate[MAX_PATH]{};
    if (!GetTempFileNameW(folder.c_str(), L"map", 0, candidate))
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Could not create the scene layout draft");
    try
    {
        std::ofstream file{std::filesystem::path(candidate)};
        if (!file) throw std::runtime_error("Could not open the scene layout draft.");

        file.imbue(std::locale::classic());
        file << FileHeader << '\n' << std::setprecision(std::numeric_limits<float>::max_digits10);
        for (const auto& [stage, name] : FileStages)
        {
            for (auto placement = m_offsets.lower_bound({stage, 0});
                placement != m_offsets.end() && placement->first.first == stage; ++placement)
            {
                const auto& offset = placement->second;
                file << name << ' ' << placement->first.second << ' ' << offset.x << ' ' << offset.y << ' ' << offset.z << '\n';
            }
        }
        file.close();
        if (!file) throw std::runtime_error("Could not write the scene layout.");
        if (!MoveFileExW(candidate, destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Could not replace the scene layout");
    }
    catch (...)
    {
        DeleteFileW(candidate);
        throw;
    }
}

// ============================================================
// ファイル: ProductionAssets.cpp
// .fmeshを読み、壊れた素材を描画へ渡さない。描画範囲とチャンクもここで作る。
// 外部ファイル前提で上限と整合を全部見る。読めたものだけAssetMeshで返す。
// ============================================================
#include "ProductionAssets.h"
#include <Windows.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <type_traits>

namespace
{
// 川の上流は水際を残し、切り立った両岸を低い起伏に変える。
float UpperBankHeight(float x, float y, float z)
{
    const auto fade = [](float t) {
        t = std::clamp(t, 0.f, 1.f);
        return t * t * (3.f - 2.f * t);
    };
    const float upstream = fade((z - 55.f) / 26.f);
    const float dryBank = fade((y + .16f) / 1.4f);
    const float relief = .38f * std::sin(.55f * x + .26f * z) + .22f * std::cos(.67f * z - .29f * x);
    const float bank = y + upstream * dryBank * (relief - .62f * y);
    // 地形の終端を左右非対称の尾根にして、川の先に空が抜けないようにする。
    const float ridge = 9.f + 2.f * std::sin(.23f * x) + 1.3f * std::cos(.47f * x);
    return bank + fade((z - 109.f + 3.f * std::sin(.38f * x)) / 12.f) * ridge;
}

void ShapeUpperRiver(AssetMesh& mesh)
{
    using namespace DirectX;
    for (auto& vertex : mesh.vertices)
    {
        auto& p = vertex.position;
        if (p.z <= 55.f) continue;
        const float height = UpperBankHeight(p.x, p.y, p.z);
        // 高さの変化で法線も傾ける。川岸に古い崖の陰影を残さない。
        const float dx = UpperBankHeight(p.x + .01f, p.y, p.z) - height;
        const float dz = UpperBankHeight(p.x, p.y, p.z + .01f) - height;
        const float dy = UpperBankHeight(p.x, p.y + .01f, p.z) - height;
        auto& n = vertex.normal;
        const auto tilted = XMVectorSet(dy * n.x - dx * n.y, .01f * n.y, dy * n.z - dz * n.y, 0.f);
        XMStoreFloat3(&n, XMVector3Normalize(tilted));
        p.y = height;
        mesh.bounds.maximum.y = std::max(mesh.bounds.maximum.y, height);
        mesh.bounds.minimum.y = std::min(mesh.bounds.minimum.y, height);
    }
}

// .fmeshを読むための残量管理付き読み手。streamはこのオブジェクトが所有する。
// 上限を超えるファイルは開いた時点で例外。読み過ぎ・途中切れも例外で止める。
class Reader
{
  public:
    explicit Reader(const std::filesystem::path &path) : stream(path, std::ios::binary)
    {
        if (!stream)
            throw std::runtime_error("Could not open production mesh.");

        stream.seekg(0, std::ios::end);
        remaining = static_cast<std::size_t>(stream.tellg());
        stream.seekg(0);
        if (remaining > 256u * 1024u * 1024u)
            throw std::runtime_error("Production mesh exceeds 256 MiB limit.");
    }
    // destinationへbytes分書く。書ける領域は呼び出し側が用意する前提。
    // 残量を超えたら読まずに例外。
    void Read(void *destination, std::size_t bytes)
    {

        if (bytes > remaining || !stream.read(static_cast<char *>(destination), static_cast<std::streamsize>(bytes)))
            throw std::runtime_error("Truncated production mesh.");
        remaining -= bytes;
    }
    template <class T> T Value()
    {

        static_assert(std::is_trivially_copyable_v<T>);
        T value{};
        Read(&value, sizeof(T));
        return value;
    }
    // 長さ付き文字列を読む。長過ぎるものと埋め込みnullは素材側の異常として例外。
    std::string String()
    {

        const auto bytes = Value<std::uint32_t>();
        if (bytes > 260)
            throw std::runtime_error("Mesh string is too long.");
        std::string value(bytes, '\0');
        Read(value.data(), bytes);
        if (value.find('\0') != std::string::npos)
            throw std::runtime_error("Mesh string contains embedded null.");
        return value;
    }
    std::size_t Remaining() const
    {

        return remaining;
    }

  private:
    std::ifstream stream;
    std::size_t remaining = 0;
};
// 材質の値にNaNや無限が混ざっていたら例外。描画側で静かに壊れるより先に止める。
void Finite(const DirectX::XMFLOAT4 &value)
{

    if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z) || !std::isfinite(value.w))
        throw std::runtime_error("Mesh material contains nonfinite values.");
}
}  

// ---- メッシュ読み込みと検証 ----
// .fmeshを読み、検証を通ったものだけAssetMeshで返す。所有は戻り値。
// テクスチャはパスだけ解決する（実読みはRendererAssets側）。同じフォルダ内の名前だけ許す。
// 失敗時は例外で、部分的な結果は返さない。検証の順は件数→材質と範囲→頂点と索引→残りデータ。
AssetMesh LoadProductionMesh(const std::filesystem::path &path)
{
    Reader reader(path);

    char magic[4]{};
    reader.Read(magic, 4);
    if (std::memcmp(magic, "FMSH", 4) != 0 || reader.Value<std::uint32_t>() != 1)
        throw std::runtime_error("Unknown production mesh format.");
    const auto vertexCount = reader.Value<std::uint32_t>();
    const auto indexCount = reader.Value<std::uint32_t>();
    const auto rangeCount = reader.Value<std::uint32_t>();
    const auto materialCount = reader.Value<std::uint32_t>();
    if (!vertexCount || vertexCount > 2000000 || !indexCount || indexCount > 6000000 || !rangeCount ||
        rangeCount > 64 || !materialCount || materialCount > 64)
        throw std::runtime_error("Production mesh counts exceed their limits.");
    AssetMesh mesh;
    mesh.bounds.minimum = reader.Value<DirectX::XMFLOAT3>();
    mesh.bounds.maximum = reader.Value<DirectX::XMFLOAT3>();
    mesh.name = reader.String();
    const auto minimum = mesh.bounds.minimum, maximum = mesh.bounds.maximum;
    if (!std::isfinite(minimum.x) || !std::isfinite(minimum.y) || !std::isfinite(minimum.z) ||
        !std::isfinite(maximum.x) || !std::isfinite(maximum.y) || !std::isfinite(maximum.z) || minimum.x > maximum.x ||
        minimum.y > maximum.y || minimum.z > maximum.z)
        throw std::runtime_error("Invalid production mesh bounds.");

// ---- マテリアルと描画範囲 ----
    const auto folder = path.parent_path();
    for (std::uint32_t i = 0; i < materialCount; ++i)
    {
        AssetMaterial material;
        material.baseColor = reader.Value<DirectX::XMFLOAT4>();
        material.pbr = reader.Value<DirectX::XMFLOAT4>();
        Finite(material.baseColor);
        Finite(material.pbr);
        const auto alpha = reader.Value<std::uint32_t>();
        material.cutout = alpha == 1;
        material.alphaCutoff = reader.Value<float>();
        if (alpha > 1 || !std::isfinite(material.alphaCutoff) || material.alphaCutoff < 0 || material.alphaCutoff > 1)
            throw std::runtime_error("Invalid mesh alpha settings.");
        for (auto &texture : material.textures)
        {
            const auto name = reader.String();
            if (name.empty())
                continue;
            const std::filesystem::path relative(std::u8string(name.begin(), name.end()));
            if (relative.is_absolute() || relative.has_parent_path() || relative.filename() != relative)
                throw std::runtime_error("Texture must be in its mesh folder.");
            texture = folder / relative;
        }
        mesh.materials.push_back(std::move(material));
    }
    for (std::uint32_t i = 0; i < rangeCount; ++i)
    {
        AssetRange range;
        range.geometry.firstIndex = reader.Value<std::uint32_t>();
        range.geometry.indexCount = reader.Value<std::uint32_t>();
        range.material = reader.Value<std::uint32_t>();

        const bool containsTriangles = range.geometry.indexCount != 0 && range.geometry.indexCount % 3 == 0;
        const bool indicesInRange = range.geometry.firstIndex <= indexCount &&
            range.geometry.indexCount <= indexCount - range.geometry.firstIndex;
        if (!containsTriangles || !indicesInRange || range.material >= materialCount)
            throw std::runtime_error("Invalid production mesh range.");
        mesh.ranges.push_back(range);
    }
// ---- 頂点・索引の検証 ----
    // 件数の上限を通してから確保する。壊れた件数で巨大な確保をしないため。
    mesh.vertices.resize(vertexCount);
    mesh.indices.resize(indexCount);
    reader.Read(mesh.vertices.data(), mesh.vertices.size() * sizeof(SceneVertex));
    reader.Read(mesh.indices.data(), mesh.indices.size() * sizeof(std::uint32_t));
    if (reader.Remaining() != 0)
        throw std::runtime_error("Unexpected trailing production mesh data.");
    for (auto index : mesh.indices)
        if (index >= vertexCount)
            throw std::runtime_error("Production mesh index exceeds vertices.");

    if (mesh.name == "forest_terrain") ShapeUpperRiver(mesh);
    const DirectX::XMFLOAT3 boundsCentre{
        (minimum.x + maximum.x) * .5f, (mesh.bounds.minimum.y + mesh.bounds.maximum.y) * .5f, (minimum.z + maximum.z) * .5f};
    for (const auto &vertex : mesh.vertices)
    {
        const auto values = std::bit_cast<std::array<float, 16>>(vertex);
        for (float value : values)
            if (!std::isfinite(value))
                throw std::runtime_error("Nonfinite production vertex.");
        const auto& normal = vertex.normal;
        const float normalLengthSquared = normal.x * normal.x + normal.y * normal.y + normal.z * normal.z;
        if (normalLengthSquared < .01f || normalLengthSquared > 4)
            throw std::runtime_error("Invalid production mesh normal.");
        const float fromCentreX = vertex.position.x - boundsCentre.x;
        const float fromCentreY = vertex.position.y - boundsCentre.y;
        const float fromCentreZ = vertex.position.z - boundsCentre.z;
        const float radiusSquared = fromCentreX * fromCentreX + fromCentreY * fromCentreY + fromCentreZ * fromCentreZ;
        mesh.boundingSphereRadius = std::max(mesh.boundingSphereRadius, std::sqrt(radiusSquared));
    }

// ---- チャンク分割 ----
    // 大きな範囲は描く前に切れるよう、場所や個数でチャンクへ分ける。
    // 葉はセルの単位で索引を並べ替えるので、範囲内の三角形の順序は変わる前提で使う。
    for (auto &range : mesh.ranges)
    {
        const auto boundsFor = [&](std::uint32_t firstIndex, std::uint32_t count)
        {
            const auto first = mesh.vertices[mesh.indices[firstIndex]].position;
            SceneBounds bounds{first, first};
            for (auto index = firstIndex + 1; index < firstIndex + count; ++index)
            {
                const auto point = mesh.vertices[mesh.indices[index]].position;
                auto& low = bounds.minimum;
                auto& high = bounds.maximum;
                low = {std::min(low.x, point.x), std::min(low.y, point.y), std::min(low.z, point.z)};
                high = {std::max(high.x, point.x), std::max(high.y, point.y), std::max(high.z, point.z)};
            }
            return bounds;
        };
        const auto firstIndex = range.geometry.firstIndex;
        const auto count = range.geometry.indexCount;
        range.bounds = boundsFor(firstIndex, count);

        const bool foliage = mesh.name.starts_with("forest_foliage_") ||
            mesh.name.starts_with("perf_forest_foliage_");
        if (foliage && count >= 3072)
        {

            std::map<std::pair<double, double>, std::vector<std::uint32_t>> cells;
            for (std::uint32_t offset = 0; offset < count; offset += 3)
            {
                const auto* triangle = mesh.indices.data() + firstIndex + offset;
                const auto& a = mesh.vertices[triangle[0]].position;
                const auto& b = mesh.vertices[triangle[1]].position;
                const auto& c = mesh.vertices[triangle[2]].position;
                constexpr double cellSizeMetres = 6.0;
                constexpr double triangleVertexCount = 3.0;
                const double cellDivisor = cellSizeMetres * triangleVertexCount;
                const double centreSumX = static_cast<double>(a.x) + b.x + c.x;
                const double centreSumZ = static_cast<double>(a.z) + b.z + c.z;
                const auto cellX = std::floor(centreSumX / cellDivisor);
                const auto cellZ = std::floor(centreSumZ / cellDivisor);
                auto& indices = cells[{cellZ, cellX}];
                indices.insert(indices.end(), triangle, triangle + 3);
            }
            if (cells.size() > 1)
            {
                range.chunks.reserve(cells.size());
                auto first = firstIndex;
                for (const auto& [cell, indices] : cells)
                {
                    const auto length = static_cast<std::uint32_t>(indices.size());
                    std::copy(indices.begin(), indices.end(), mesh.indices.begin() + first);
                    range.chunks.push_back({{first, length}, boundsFor(first, length)});
                    first += length;
                }
            }
            continue;
        }


        // 枝の高さで三角形をまとめる。境界は頂点全体から求め、風で揺れる幅も含める。
        const bool splitTree = mesh.name == "broadleaf_tree" || mesh.name.starts_with("fir_tree_cached_") ||
            mesh.name.starts_with("fir_tree_coarse_");
        constexpr std::uint32_t indicesPerTriangle = 3;
        constexpr std::uint32_t minimumTrianglesToSplit = 1024;
        if (splitTree && count / indicesPerTriangle >= minimumTrianglesToSplit)
        {
            // 高さを12段に分ける。三角形が段をまたいでも、重心のある段に一度だけ入れる。
            constexpr size_t bandCount = 12;
            std::array<std::vector<std::uint32_t>, bandCount> indicesByHeight;
            const float baseY = range.bounds.minimum.y;
            const float height = std::max(range.bounds.maximum.y - baseY, .001f);
            for (std::uint32_t offset = 0; offset < count; offset += 3)
            {
                const auto* tri = mesh.indices.data() + firstIndex + offset;
                const auto& a = mesh.vertices[tri[0]].position;
                const auto& b = mesh.vertices[tri[1]].position;
                const auto& c = mesh.vertices[tri[2]].position;
                const float centreY = (a.y + b.y + c.y) / 3.f;
                const float fraction = std::clamp((centreY - baseY) / height, 0.f, 1.f);
                // てっぺんの頂点は高さがちょうど100%なので、最後の段に収める。
                const size_t band = std::min(static_cast<size_t>(fraction * bandCount), bandCount - 1);
                auto& indices = indicesByHeight[band];
                indices.insert(indices.end(), tri, tri + indicesPerTriangle);
            }
            auto first = firstIndex;
            for (const auto& indices : indicesByHeight)
            {
                if (indices.empty()) continue;
                const auto length = static_cast<std::uint32_t>(indices.size());
                std::copy(indices.begin(), indices.end(), mesh.indices.begin() + first);
                auto bounds = boundsFor(first, length);
                // BreezePosition の横揺れは最大で 0.14 m × 0.35。余白を6 cm取り、画面端で枝が消えるのを防ぐ。
                constexpr float breezeMargin = .06f;
                auto& min = bounds.minimum;
                auto& max = bounds.maximum;
                min = {min.x - breezeMargin, min.y - breezeMargin, min.z - breezeMargin};
                max = {max.x + breezeMargin, max.y + breezeMargin, max.z + breezeMargin};
                range.chunks.push_back({{first, length}, bounds});
                first += length;
            }
            continue;
        }

        const bool terrain = mesh.name == "forest_terrain";
        const bool tree = mesh.name.starts_with("perf_fir_tree_");
        const std::uint32_t ChunkIndices = (terrain ? 512u : 4096u) * 3;
        if ((!tree && !terrain) || count <= ChunkIndices) continue;
        range.chunks.reserve(1 + (count - 1) / ChunkIndices);
        for (std::uint32_t offset = 0; offset < count; offset += ChunkIndices)
        {
            const auto first = firstIndex + offset;
            const auto length = std::min(ChunkIndices, count - offset);
            range.chunks.push_back({{first, length}, boundsFor(first, length)});
        }
    }
    // 枝と下草を分割すると、隣の三角形が離れた頂点を読むようになる。
    // 影・水面反射・通常描画で同じ頂点列を使うため、読み込み時に一度だけ使用順に並べる。
    const bool forestPlant = mesh.name == "broadleaf_tree" || mesh.name.starts_with("fir_tree_cached_") ||
        mesh.name.starts_with("fir_tree_coarse_") || mesh.name.starts_with("forest_foliage_");
    if (forestPlant)
    {
        std::vector<std::uint32_t> newIndex(vertexCount, vertexCount);
        decltype(mesh.vertices) ordered;
        ordered.reserve(vertexCount);
        for (auto& index : mesh.indices)
        {
            auto& destination = newIndex[index];
            if (destination == vertexCount)
            {
                destination = static_cast<std::uint32_t>(ordered.size());
                ordered.push_back(mesh.vertices[index]);
            }
            index = destination;
        }
        // 三角形の順序と頂点の値は保存する。未参照の頂点はGPUへ転送しない。
        mesh.vertices.swap(ordered);
    }
    return mesh;
}

// 素材フォルダは実行ファイルの隣のAssets/Production。作業フォルダに依存させない。
// 実行ファイルの場所が取れなければ例外。
std::filesystem::path ProductionAssetFolder()
{

    wchar_t executable[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (!length || length >= MAX_PATH)
        throw std::runtime_error("Could not find production asset folder.");
    return std::filesystem::path(executable).parent_path() / L"Assets" / L"Production";
}

// 実素材を全部読み、範囲とテクスチャの存在を確かめる。壊した一時ファイルが
// 拒否されることも見る。戻り値0が成功、失敗は例外。一時ファイルは例外時も消える。
// 実素材がある環境前提なので、素材が無い場所では失敗する。通常再生からは呼ばない。
int RunProductionAssetSelfTest()
{

    const auto folder = ProductionAssetFolder();
    std::ifstream manifest(folder / "meshes.txt");
    if (!manifest)
        throw std::runtime_error("Production manifest is missing.");
    std::string name;
    std::filesystem::path sample;
    size_t count = 0;
    while (std::getline(manifest, name))
    {
        if (name.empty())
            continue;
        const auto path = folder / std::filesystem::path(std::u8string(name.begin(), name.end()));
        const auto mesh = LoadProductionMesh(path);
        if (mesh.ranges.empty())
            throw std::runtime_error("Production model has no drawable ranges.");



        for (const auto &range : mesh.ranges)
        {
            const auto minimum = range.bounds.minimum, maximum = range.bounds.maximum;
            if (!std::isfinite(minimum.x) || !std::isfinite(minimum.y) || !std::isfinite(minimum.z) ||
                !std::isfinite(maximum.x) || !std::isfinite(maximum.y) || !std::isfinite(maximum.z) ||
                minimum.x > maximum.x || minimum.y > maximum.y || minimum.z > maximum.z)
                throw std::runtime_error("Invalid production range bounds.");
            const auto end = range.geometry.firstIndex + range.geometry.indexCount;
            for (auto index = range.geometry.firstIndex; index < end; ++index)
            {
                const auto point = mesh.vertices[mesh.indices[index]].position;
                if (point.x < minimum.x || point.x > maximum.x || point.y < minimum.y || point.y > maximum.y ||
                    point.z < minimum.z || point.z > maximum.z)
                    throw std::runtime_error("Production range bounds exclude a referenced vertex.");
            }
        }
        for (const auto &material : mesh.materials)
            for (const auto &texture : material.textures)
                if (!texture.empty() && !std::filesystem::exists(texture))
                    throw std::runtime_error("Production texture is missing.");
        if (sample.empty())
            sample = path;
        ++count;
    }
    if (count < 29)
        throw std::runtime_error("The 29 source models must remain available alongside authored batches.");
    std::ifstream original(sample, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(original)), {});
    const auto temporary = std::filesystem::temp_directory_path() /
                           (L"fragments-mesh-validation-" + std::to_wstring(GetCurrentProcessId()) + L".fmesh");
    // 一時ファイルの後始末。例外で抜けても消えるようデストラクタに寄せる。
    struct Cleanup
    {
        std::filesystem::path path;
        ~Cleanup()
        {
            std::error_code error;
            std::filesystem::remove(path, error);
        }
    } cleanup{temporary};
    auto rejects = [&](const std::vector<char> &malformed) {
        {
            std::ofstream stream(temporary, std::ios::binary);
            stream.write(malformed.data(), static_cast<std::streamsize>(malformed.size()));
        }
        try
        {
            static_cast<void>(LoadProductionMesh(temporary));
        }
        catch (const std::runtime_error &)
        {
            return;
        }
        throw std::runtime_error("Malformed external mesh was accepted.");
    };

    rejects(std::vector<char>(bytes.begin(), bytes.begin() + std::min<size_t>(bytes.size(), 60)));
    auto invalid = bytes;
    const std::uint32_t excessive = 0xffffffffu;
    std::memcpy(invalid.data() + 8, &excessive, 4);
    rejects(invalid);
    invalid = bytes;
    std::memcpy(invalid.data() + invalid.size() - 4, &excessive, 4);
    rejects(invalid);
    invalid = bytes;
    invalid[0] = 'X';
    rejects(invalid);
    return 0;
}

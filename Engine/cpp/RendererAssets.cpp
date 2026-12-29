// ============================================================
// ファイル: RendererAssets.cpp
// 素材の読み込みとGPUへの転送、森の配置と樹木LODの判定を担当する。
// 描画そのものはRendererPasses側。ここでは「何を、どの形で置くか」を決める。
// 素材が壊れていたら黙って変な絵を出すより、落とすか外して気づける形にする。
// ============================================================
#include "Renderer.h"
#include "ForestLayoutData.h"
#include "TreeVertexPacking.h"
#include "WaterMaterialData.h"
#include "RiverFlowData.h"
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <future>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <algorithm>
#include <cfloat>
#include <climits>

using Microsoft::WRL::ComPtr;
namespace
{
// 読み込み時だけ地面の三角形を1m四方の区画に分ける。
// 木の真下にある区画だけを調べ、描画用の頂点をGPUへ渡す前に根元の高さを決める。
std::unordered_map<unsigned, float> GroundForestTrees(const AssetMesh& terrain)
{
    using Cell = std::pair<int, int>;
    std::map<Cell, std::vector<unsigned>> cells;
    // 区画は森林マップの外周まで。範囲外の頂点も端の区画にまとめる。
    auto cell = [](float p) { return static_cast<int>(std::floor(std::clamp(p, -52.f, 124.f))); };
    auto vertex = [&](unsigned index) { return terrain.vertices[terrain.indices[index]].position; };
    for (unsigned i = 0; i + 2 < terrain.indices.size(); i += 3)
    {
        const auto a = vertex(i), b = vertex(i + 1), c = vertex(i + 2);
        const int left = cell(std::min({a.x, b.x, c.x})), right = cell(std::max({a.x, b.x, c.x}));
        const int nearZ = cell(std::min({a.z, b.z, c.z})), farZ = cell(std::max({a.z, b.z, c.z}));
        for (int x = left; x <= right; ++x)
            for (int z = nearZ; z <= farZ; ++z)
                cells[{x, z}].push_back(i);
    }
    auto heightAt = [&](float x, float z) {
        const auto region = cells.find({cell(x), cell(z)});
        float top = -FLT_MAX;
        if (region == cells.end()) return top;
        for (unsigned i : region->second)
        {
            // 真上から見た三角形の中での位置を求め、同じ比率で高さを補間する。
            const auto a = vertex(i), b = vertex(i + 1), c = vertex(i + 2);
            const float bx = b.x - a.x, bz = b.z - a.z, cx = c.x - a.x, cz = c.z - a.z;
            const float area = bx * cz - bz * cx;
            if (std::abs(area) < 1.e-8f) continue;
            const float u = ((x - a.x) * cz - (z - a.z) * cx) / area;
            const float v = (bx * (z - a.z) - bz * (x - a.x)) / area;
            if (u < -1.e-5f || v < -1.e-5f || u + v > 1.00001f) continue;
            top = std::max(top, a.y + u * (b.y - a.y) + v * (c.y - a.y));
        }
        return top;
    };

    std::unordered_map<unsigned, float> heights;
    for (const auto& tree : ForestPlacements)
    {
        if (!std::string_view(tree.meshName).starts_with("fir_tree_")) continue;
        const float x = tree.world[12], z = tree.world[14];
        const float center = heightAt(x, z);
        if (center == -FLT_MAX) continue;
        // 幹の中心だけだと下り斜面で根が露出する。根の周囲も調べて低い側へ埋める。
        float ground = center;
        const float radius = .4f * std::hypot(tree.world[0], tree.world[2]);
        for (float side : {-radius, radius})
            for (float height : {heightAt(x + side, z), heightAt(x, z + side)})
                if (height != -FLT_MAX) ground = std::min(ground, height);
        heights.emplace(tree.stableId, ground - .11f);
    }
    return heights;
}

void Check(HRESULT hr)
{

    if (FAILED(hr))
        throw std::runtime_error("Production GPU upload failed.");
}
// 環境光の値にNaNや負の輝度が混ざると、画面全体が黒や白に飛んで原因が見えなくなる。
// 転送前に弾いて、素材側の問題だと分かるようにする。
void ValidateHalfPayload(const std::vector<std::uint8_t> &pixels)
{
    for (size_t i = 0; i < pixels.size(); i += 2)
    {
        std::uint16_t value = 0;
        std::memcpy(&value, pixels.data() + i, 2);

        const bool nonFinite = (value & 0x7c00u) == 0x7c00u;
        const bool negative = (value & 0x8000u) != 0 && (value & 0x7fffu) != 0;
        if (nonFinite || negative)
            throw std::runtime_error("Environment payload contains nonfinite or negative radiance.");
    }
}
D3D12_HEAP_PROPERTIES Heap(D3D12_HEAP_TYPE type)
{

    D3D12_HEAP_PROPERTIES result{};
    result.Type = type;
    result.CreationNodeMask = result.VisibleNodeMask = 1;
    return result;
}


// 水面メッシュの外形（凸包）を作る。反射を描く範囲を水面の形に絞るため。
// 全画面に反射を描くと重いので、水がある所だけに寄せたい。
std::vector<DirectX::XMFLOAT2> BuildWaterOutline(const AssetMesh& mesh)
{
    std::vector<DirectX::XMFLOAT2> points;
    points.reserve(mesh.vertices.size());
    for (const auto& vertex : mesh.vertices) points.emplace_back(vertex.position.x, vertex.position.z);
    const auto coordinate = [](const auto& point) { return std::tie(point.x, point.y); };
    std::sort(points.begin(), points.end(), [&](const auto& a, const auto& b) { return coordinate(a) < coordinate(b); });
    points.erase(std::unique(points.begin(), points.end(), [&](const auto& a, const auto& b)
        { return coordinate(a) == coordinate(b); }), points.end());
    if (points.size() < 3) return {};

    const auto cross = [](const auto& a, const auto& b, const auto& c)
    {
        const double abX = static_cast<double>(b.x) - a.x;
        const double abZ = static_cast<double>(b.y) - a.y;
        const double acX = static_cast<double>(c.x) - a.x;
        const double acZ = static_cast<double>(c.y) - a.y;
        return abX * acZ - abZ * acX;
    };
    std::vector<DirectX::XMFLOAT2> outline;
    const auto appendEdge = [&](auto begin, auto end)
    {
        const auto first = outline.size();
        for (auto point = begin; point != end; ++point)
        {

            while (outline.size() >= first + 2 && cross(outline[outline.size() - 2], outline.back(), *point) <= 0)
                outline.pop_back();
            outline.push_back(*point);
        }
        outline.pop_back();
    };
    appendEdge(points.begin(), points.end());
    appendEdge(points.rbegin(), points.rend());
    return outline;
}
}  
// テクスチャを1枚ごとに転送して待つと、読み込みが待ち時間だらけになる。
// まとめて積んで一度に流す。ただし溜めすぎるとアップロード用メモリを圧迫するので上限で区切る。
struct Renderer::TextureUploadBatch
{
    static constexpr UINT64 Budget = 64ull * 1024 * 1024;
    Renderer& renderer;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    std::vector<std::array<ComPtr<ID3D12Resource>, 2>> pending;
    UINT64 bytes = 0;

    ID3D12GraphicsCommandList* Record(const ComPtr<ID3D12Resource>& upload,
        const ComPtr<ID3D12Resource>& target, UINT64 size)
    {

        if (pending.empty())
        {
            if (!list)
            {
                Check(renderer.m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                    IID_PPV_ARGS(&allocator)));
                Check(renderer.m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                    allocator.Get(), nullptr, IID_PPV_ARGS(&list)));
            }
            else
            {
                Check(allocator->Reset());
                Check(list->Reset(allocator.Get(), nullptr));
            }
        }
        pending.push_back({upload, target});
        bytes += size;
        return list.Get();
    }

    // 流した後は完了まで待つ。待たずに次へ進むと、転送元のバッファを
    // GPUが読み終わる前に手放してしまう。
    void Flush()
    {
        if (pending.empty()) return;

        Check(list->Close());
        ID3D12CommandList* commands[]{list.Get()};
        renderer.m_commandQueue->ExecuteCommandLists(1, commands);
        renderer.SubmitAndWait();
        pending.clear();
        bytes = 0;
    }
};

// 画像1枚分のGPUリソースを作り、全ミップを転送してシェーダーから読める状態にする。
// sRGBはTYPELESSで確保し、読み方（ビュー側）で色空間を決められるようにする。
// 所有権: 戻り値のComPtrがGPU側テクスチャの所有を持つ。textureは借り物で転送中だけ必要。
// アップロード用はbatchが保持し、batchの完了待ちが終わるまで解放しない。
// Mapした領域はUnmapしてからコピーを積む。
ComPtr<ID3D12Resource> Renderer::UploadAssetTexture(const AssetTexture &texture, TextureUploadBatch* batch)
{
    if (texture.mips.empty())
        throw std::runtime_error("Texture has no mip levels.");
    D3D12_RESOURCE_DESC description{};
    description.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    description.Width = texture.mips.front().width;
    description.Height = texture.mips.front().height;
    description.DepthOrArraySize = 1;
    description.MipLevels = static_cast<UINT16>(texture.mips.size());
    description.Format =
        texture.format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ? DXGI_FORMAT_R8G8B8A8_TYPELESS : texture.format;
    description.SampleDesc.Count = 1;
    const auto defaultHeap = Heap(D3D12_HEAP_TYPE_DEFAULT), uploadHeap = Heap(D3D12_HEAP_TYPE_UPLOAD);
    ComPtr<ID3D12Resource> resource, upload;
    Check(m_device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &description,
                                            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&resource)));

    // GPU側の行はアライメントで水増しされる。素材の行幅と違うので、
    // 配置情報（footprint）を聞いてから行ごとに詰め直す必要がある。
    const UINT count = static_cast<UINT>(texture.mips.size());
    std::vector<D3D12_PLACED_SUBRESOURCE_FOOTPRINT> footprints(count);
    std::vector<UINT> rows(count);
    std::vector<UINT64> rowBytes(count);
    UINT64 uploadBytes = 0;
    m_device->GetCopyableFootprints(&description, 0, count, 0, footprints.data(), rows.data(), rowBytes.data(),
                                    &uploadBytes);
    for (UINT mip = 0; mip < count; ++mip)
        if (texture.mips[mip].pixels.size() != rowBytes[mip] * rows[mip])
            throw std::runtime_error("Texture mip byte count differs from format.");

    // 上限を超える分は先に流す。大きなテクスチャ1枚で溜め込みが膨らむのを防ぐ。
    if (batch && batch->bytes + uploadBytes > TextureUploadBatch::Budget)
        batch->Flush();
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = uploadBytes;
    buffer.Height = 1;
    buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    Check(m_device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &buffer,
                                            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload)));
    void *mapped = nullptr;
    const D3D12_RANGE noRead{0, 0};
    Check(upload->Map(0, &noRead, &mapped));
    for (UINT mip = 0; mip < count; ++mip)
    {
        const auto& footprint = footprints[mip];
        auto* uploadMip = static_cast<std::byte*>(mapped) + footprint.Offset;
        const auto* sourceMip = texture.mips[mip].pixels.data();
        const auto sourceRowBytes = static_cast<size_t>(rowBytes[mip]);
        for (UINT row = 0; row < rows[mip]; ++row)
        {
            const size_t destinationOffset = static_cast<size_t>(row) * footprint.Footprint.RowPitch;
            const size_t sourceOffset = static_cast<size_t>(row) * sourceRowBytes;
            std::memcpy(uploadMip + destinationOffset, sourceMip + sourceOffset, sourceRowBytes);
        }
    }
    upload->Unmap(0, nullptr);
    ID3D12GraphicsCommandList* commands = m_commandList.Get();
    if (batch)
        commands = batch->Record(upload, resource, uploadBytes);
    else
    {
        Check(m_commandAllocators[0]->Reset());
        Check(commands->Reset(m_commandAllocators[0].Get(), nullptr));
    }
    for (UINT mip = 0; mip < count; ++mip)
    {
        D3D12_TEXTURE_COPY_LOCATION from{}, to{};
        from.pResource = upload.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint = footprints[mip];
        to.pResource = resource.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        to.SubresourceIndex = mip;
        commands->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    }
    // コピー先のままではシェーダーから読めない。転送が終わったここで用途を切り替える。
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = resource.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

    commands->ResourceBarrier(1, &barrier);
    if (!batch)
    {
        Check(commands->Close());
        ID3D12CommandList *lists[]{commands};
        m_commandQueue->ExecuteCommandLists(1, lists);
        SubmitAndWait();
    }
    return resource;
}
// 本編の素材一式を読み込む入口。水面の法線、環境光、モデルとそのテクスチャの順。
// どれか欠けても起動自体は止めず、欠けた分だけ無効にして描画側に判断させる。
// 素材のGPU資源はRenderer側のComPtr群が所有する。テクスチャのキャッシュは生成中だけ持ち、
// モデル側へ渡した分が生き残る。失敗は例外で、半端な素材で描画へ進まない。
void Renderer::CreateProductionAssets()
{
    const auto folder = ProductionAssetFolder();
    try
    {
        m_waterNormal = UploadAssetTexture(LoadAssetTexture(folder / WaterMaterial::NormalTextureFile, TextureRole::Normal));
        m_waterNormal->SetName(L"Shared river slope normal (linear, mipmapped)");
    }
    catch (const std::exception& error)
    {

        OutputDebugStringA(error.what());
        m_waterNormal.Reset();
    }
    std::ifstream manifest(folder / "meshes.txt");

    auto read = [](std::ifstream &stream, void *value, size_t bytes) {
        if (!stream.read(static_cast<char *>(value), static_cast<std::streamsize>(bytes)))
            throw std::runtime_error("Truncated environment asset.");
    };
    // 環境光（HDRパノラマ＋BRDF表）は自作フォーマットなので、ヘッダとサイズを厳しく見る。
    // ずれたまま読むと絵が静かに壊れる。合わなければ丸ごと無効にする。
    if (std::filesystem::exists(folder / "forest.environment") && std::filesystem::exists(folder / "ggx.brdf"))
    {
        try
        {
            std::ifstream environment(folder / "forest.environment", std::ios::binary);
            std::array<UINT, 5> header{};
            read(environment, header.data(), sizeof(header));
            if (std::memcmp(header.data(), "FENV", 4) || header[1] != 1 || header[2] != 512 || header[3] != 256 ||
                header[4] != 10)
                throw std::runtime_error("Unsupported environment asset.");
            read(environment, m_environmentSh.data(), sizeof(m_environmentSh));
            for (const auto &coefficient : m_environmentSh)
                if (!std::isfinite(coefficient.x) || !std::isfinite(coefficient.y) || !std::isfinite(coefficient.z) ||
                    !std::isfinite(coefficient.w))
                    throw std::runtime_error("Nonfinite environment SH.");
            AssetTexture texture;
            texture.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            for (UINT mip = 0; mip < header[4]; ++mip)
            {
                TextureMip level{std::max(1u, header[2] >> mip), std::max(1u, header[3] >> mip), {}};
                UINT bytes = 0;
                read(environment, &bytes, sizeof(bytes));
                if (bytes != level.width * level.height * 8)
                    throw std::runtime_error("Invalid environment mip size.");
                level.pixels.resize(bytes);
                read(environment, level.pixels.data(), bytes);
                ValidateHalfPayload(level.pixels);
                texture.mips.push_back(std::move(level));
            }
            if (environment.peek() != std::char_traits<char>::eof())
                throw std::runtime_error("Trailing environment asset bytes.");
            m_environment = UploadAssetTexture(texture);
            m_environment->SetName(L"Forest HDR GGX panorama");
            std::ifstream brdf(folder / "ggx.brdf", std::ios::binary);
            std::array<UINT, 4> lutHeader{};
            read(brdf, lutHeader.data(), sizeof(lutHeader));
            if (std::memcmp(lutHeader.data(), "FBRD", 4) || lutHeader[1] != 1 || lutHeader[2] != 128 ||
                lutHeader[3] != 128)
                throw std::runtime_error("Unsupported BRDF asset.");
            AssetTexture lut;
            lut.format = DXGI_FORMAT_R16G16_FLOAT;
            TextureMip level{128, 128, std::vector<std::uint8_t>(128 * 128 * 4)};
            read(brdf, level.pixels.data(), level.pixels.size());
            ValidateHalfPayload(level.pixels);
            if (brdf.peek() != std::char_traits<char>::eof())
                throw std::runtime_error("Trailing BRDF asset bytes.");
            lut.mips.push_back(std::move(level));
            m_brdf = UploadAssetTexture(lut);
            m_brdf->SetName(L"GGX split sum BRDF");
        }
        catch (const std::exception &error)
        {

            OutputDebugStringA(error.what());
            m_environment.Reset();
            m_brdf.Reset();
            m_environmentSh = {};
        }
    }

    // 同じテクスチャを何度も転送しないためのキャッシュ。
    // キーにalphaの切り抜き値まで入れるのは、同じ画像でも切り抜き方が違えば別物だから。
    std::map<std::tuple<std::filesystem::path, size_t, float>, ComPtr<ID3D12Resource>> textureCache;
    TextureUploadBatch textureBatch{*this};
    std::unordered_map<unsigned, float> treeHeights;
    std::string filename;
    while (std::getline(manifest, filename))
    {
        if (filename.empty())
            continue;
        if (m_productionModels.size() >= 128)
            throw std::runtime_error("Production manifest exceeds 128 models.");
        const auto relative = std::filesystem::path(std::u8string(filename.begin(), filename.end()));
        if (relative.has_parent_path() || relative.extension() != L".fmesh")
            throw std::runtime_error("Invalid production manifest path.");
        ProductionModel model;
        try
        {
            model.mesh = LoadProductionMesh(folder / relative);
        }
        catch (const std::exception &error)
        {
            OutputDebugStringA(error.what());
            continue;
        }
        // 遠景用の板（impostor）はテクスチャが1枚でも欠けると板そのものが目立つ。
        // 壊れた板を出すくらいなら、そのモデルごと出さない。
        const bool impostor=model.mesh.name.starts_with("fir_tree_impostor_");
        bool invalidImpostor=impostor&&std::any_of(model.mesh.materials.begin(),model.mesh.materials.end(),
            [](const auto& material){return std::any_of(material.textures.begin(),material.textures.end(),
                [](const auto& path){return path.empty();});});

        // 水面と遠景の板は専用シェーダーが通常の頂点形式を使う。
        // それ以外は色の違いを調べ、1頂点につき32または48バイトだけ送る。
        if (!impostor && model.mesh.name != "forest_water")
            model.layout = CanShareTreeColors(model.mesh) ? VertexLayout::SharedColor : VertexLayout::Colored;
        // 頂点数が収まるならインデックスは16bitで足りる。その分だけ転送も読みも軽い。
        constexpr std::size_t maxVerticesFor16BitIndices = static_cast<std::size_t>(UINT16_MAX) + 1;
        if (model.mesh.vertices.size() <= maxVerticesFor16BitIndices)
            model.indexFormat = DXGI_FORMAT_R16_UINT;
        if (model.mesh.name == "forest_terrain") treeHeights = GroundForestTrees(model.mesh);
        if (model.mesh.name == "forest_water" && m_waterOutline.empty())
        {
            m_waterOutline = BuildWaterOutline(model.mesh);
            m_reflectionAperture.reserve(m_waterOutline.size() + 1);
        }
        {

            ProceduralGeometry geometry;
            geometry.vertices = std::move(model.mesh.vertices);
            geometry.indices = std::move(model.mesh.indices);
            UploadMeshBuffers(geometry, model.vertices, model.indices, model.layout, model.indexFormat);
        }
        const auto name = relative.wstring();
        model.vertices->SetName((name + L" vertices").c_str());
        model.indices->SetName((name + L" indices").c_str());
        for (const auto &material : model.mesh.materials)
        {
            ProductionMaterial gpu;
            gpu.material = material;
            // 色・法線・材質を並行して展開する。GPUへの転送は描画スレッドに限定する。
            std::array<std::future<AssetTexture>, 3> decoded;
            std::array<decltype(textureCache)::iterator, 3> entries;
            for (size_t channel = 0; channel < decoded.size(); ++channel)
            {
                const auto& path = material.textures[channel];
                const auto key = path.empty() ? std::filesystem::path(L"fallback" + std::to_wstring(channel)) : path;
                const float cutoff = channel == 0 && material.cutout ? material.alphaCutoff : 0;
                auto [entry, inserted] = textureCache.try_emplace(std::make_tuple(key, channel, cutoff));
                entries[channel] = entry;
                if (inserted)
                {
                    const auto policy = path.empty() ? std::launch::deferred : std::launch::async | std::launch::deferred;
                    decoded[channel] = std::async(policy, LoadAssetTexture, path, static_cast<TextureRole>(channel), cutoff);
                }
            }
            for (size_t channel = 0; channel < decoded.size(); ++channel)
            {
                auto& resource = entries[channel]->second;
                if (decoded[channel].valid())
                {
                    AssetTexture image;
                    try
                    {
                        image = decoded[channel].get();
                        if (impostor && (image.mips.front().width != 4096 || image.mips.front().height != 2560))
                            throw std::runtime_error("Tree impostor atlas must contain 8 by 5 tiles of 512 pixels.");
                    }
                    catch (const std::exception& error)
                    {
                        OutputDebugStringA(error.what());
                        invalidImpostor |= impostor;
                        image = LoadAssetTexture({}, static_cast<TextureRole>(channel));
                    }
                    resource = UploadAssetTexture(image, &textureBatch);
                    resource->SetName(std::get<0>(entries[channel]->first).c_str());
                }
                gpu.textures[channel] = resource;
            }
            model.materials.push_back(static_cast<UINT>(m_productionMaterials.size()));
            m_productionMaterials.push_back(std::move(gpu));
        }

        if (!invalidImpostor) m_productionModels.push_back(std::move(model));
    }
    textureBatch.Flush();
    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.NumDescriptors = SceneSrvCount * static_cast<UINT>(2 + 2 * m_productionMaterials.size());
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    Check(m_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&m_srvHeap)));
    m_productionForest = BuildProductionForest(treeHeights);
    // 水の流れに効く障害物は、実際に読み込めたモデルがあるものだけ有効にする。
    // 無い岩の周りで流れだけ曲がると不自然になる。
    m_waterObstacleMask = 0;
    for (UINT obstacle = 0; obstacle < RiverFlow::ObstacleCount; ++obstacle)
        if (std::any_of(m_productionModels.begin(), m_productionModels.end(), [&](const auto& model)
            { return model.mesh.name == RiverFlow::SourceMeshNames[obstacle]; }))
            m_waterObstacleMask |= 1u << obstacle;
    ConfigureTreeLods();
}

// 樹木の簡略版モデルを、本体と対応づける。
// 名前が合うだけでは繋がない。マテリアルまで一致しないと、切り替えた瞬間に見た目が変わる。
void Renderer::ConfigureTreeLods() {
  m_treeCoarseModels.clear();
  m_treeCachedModels.clear();
  m_treeFarModels.clear();
  m_treeImpostorModels.clear();
  m_forestReducedModels.clear();
  m_filmForestDistances.clear();
  m_titleForestDistances.clear();

  for (char variant = 'a'; variant <= 'c'; ++variant)
    for (int level = 0; level < 3; ++level) {
      const std::string source =
          "fir_tree_01_" + std::string(1, variant) + "_LOD2";
      const std::string coarse =
          (level == 2 ? "fir_tree_far_" : level == 1 ? "fir_tree_cached_" : "fir_tree_coarse_") +
          std::string(1, variant);
      UINT sourceIndex = UINT_MAX, coarseIndex = UINT_MAX;
      for (UINT index = 0; index < m_productionModels.size(); ++index) {
        if (m_productionModels[index].mesh.name == source)
          sourceIndex = index;
        if (m_productionModels[index].mesh.name == coarse)
          coarseIndex = index;
      }
      if (sourceIndex == UINT_MAX || coarseIndex == UINT_MAX)
        continue;
      const auto &original = m_productionModels[sourceIndex].mesh;
      const auto &reduced = m_productionModels[coarseIndex].mesh;
      bool matches = original.ranges.size() == reduced.ranges.size() &&
                     original.materials.size() == reduced.materials.size();
      for (size_t range = 0; matches && range < original.ranges.size(); ++range)
        matches =
            original.ranges[range].material == reduced.ranges[range].material;
      for (size_t slot = 0; matches && slot < original.materials.size();
           ++slot) {
        const auto &a = original.materials[slot];
        const auto &b = reduced.materials[slot];
        matches =
            a.textures == b.textures && a.cutout == b.cutout &&
            a.alphaCutoff == b.alphaCutoff &&
            std::memcmp(&a.baseColor, &b.baseColor, sizeof(a.baseColor)) == 0 &&
            std::memcmp(&a.pbr, &b.pbr, sizeof(a.pbr)) == 0;
      }
      if (matches)
        (level == 2 ? m_treeFarModels : level == 1 ? m_treeCachedModels : m_treeCoarseModels)
            .emplace(sourceIndex, coarseIndex);
    }
  // perf_付きの軽量版も同じ考え方。見た目が同じと確認できたものだけ差し替え候補にする。
  for(UINT source=0;source<m_productionModels.size();++source)
    for(UINT reduced=0;reduced<m_productionModels.size();++reduced) {
      const auto& a=m_productionModels[source].mesh;
      const auto& b=m_productionModels[reduced].mesh;
      if(b.name!="perf_"+a.name||a.ranges.size()!=b.ranges.size()||a.materials.size()!=b.materials.size())continue;
      bool matches=true;
      for(size_t slot=0;matches&&slot<a.materials.size();++slot) {
        const auto& x=a.materials[slot];const auto& y=b.materials[slot];
        matches=x.textures==y.textures&&x.cutout==y.cutout&&x.alphaCutoff==y.alphaCutoff&&
          std::memcmp(&x.baseColor,&y.baseColor,sizeof(x.baseColor))==0&&std::memcmp(&x.pbr,&y.pbr,sizeof(x.pbr))==0;
      }
      for(size_t slot=0;matches&&slot<a.ranges.size();++slot)matches=a.ranges[slot].material==b.ranges[slot].material;
      if(matches)m_forestReducedModels.emplace(source,reduced);
    }
  // 板（impostor）は中心と大きさが本体と合っていないと、切り替えで木が跳ねて見える。
  // 形とマテリアルを細かく確かめて、合うものだけ使う。
  for(char variant='a';variant<='d';++variant) {
    UINT source=UINT_MAX, replacement=UINT_MAX;
    for(UINT index=0;index<m_productionModels.size();++index) {
      const auto& name=m_productionModels[index].mesh.name;
      if(name==(variant=='d'?"broadleaf_tree":"fir_tree_01_"+std::string(1,variant)+"_LOD2"))source=index;
      if(name=="fir_tree_impostor_"+std::string(1,variant))replacement=index;
    }
    if(source==UINT_MAX||replacement==UINT_MAX)continue;
    auto& mesh=m_productionModels[replacement].mesh;
    if(mesh.ranges.size()!=1||mesh.materials.size()!=1||!mesh.materials[0].cutout)continue;
    const auto& lo=mesh.bounds.minimum; const auto& hi=mesh.bounds.maximum;
    const float r=(hi.x-lo.x)*.5f;
    if(r<=0||std::abs(hi.y-lo.y-2*r)>.001f||std::abs(hi.z-lo.z-2*r)>.001f)continue;
    const auto& original=m_productionModels[source].mesh;
    const auto& a=original.bounds.minimum;const auto& b=original.bounds.maximum;
    if(std::abs((lo.x+hi.x)-(a.x+b.x))>.002f||std::abs((lo.y+hi.y)-(a.y+b.y))>.002f||
       std::abs((lo.z+hi.z)-(a.z+b.z))>.002f||std::abs(r-original.boundingSphereRadius*1.025f)>.001f)continue;
    const auto& material=mesh.materials[0];
    const std::array<const wchar_t*,3> suffix{L"_albedo.png",L"_normal.png",L"_data.png"};
    const DirectX::XMFLOAT4 white{1,1,1,1},pbr{1,0,1,0};
    bool valid=material.alphaCutoff==.38f&&std::memcmp(&material.baseColor,&white,sizeof(white))==0&&
        std::memcmp(&material.pbr,&pbr,sizeof(pbr))==0;
    for(size_t channel=0;channel<3;++channel) {
      const std::wstring base(mesh.name.begin(),mesh.name.end());
      valid&=material.textures[channel].filename()==base+suffix[channel];
    }
    if(!valid)continue;

    mesh.ranges[0].bounds=mesh.bounds;
    m_treeImpostorModels.emplace(source,replacement);
  }

  // カメラの動きは撮影用に決まっている。だから木ごとの距離は毎フレーム測らず、
  // 起動時に経路全体で測っておく。描画中は表を引くだけで済む。
  constexpr float samplesPerSecond = 60.0f;
  constexpr size_t steps = static_cast<size_t>(CinematicSequence::SceneDuration * samplesPerSecond);
  std::array<CameraState, steps + 1> cameraSamples{};
  for (size_t sample = 0; sample <= steps; ++sample)
    cameraSamples[sample] = EvaluateForestCamera(static_cast<float>(sample) / samplesPerSecond);
  BuildForestShotDistances(cameraSamples, m_filmForestDistances, false);
  if (m_titlePresentation) {
    for (size_t sample = 0; sample <= steps; ++sample) {
      const float progress = static_cast<float>(sample) / static_cast<float>(steps);
      cameraSamples[sample] = EvaluateTitleForestCamera(progress);
    }
    BuildForestShotDistances(cameraSamples, m_titleForestDistances, true);
  }
}


// 木1本ごとに「撮影中に一番近づく距離」を先に求める。
// 近づく木は本物のまま、ずっと遠い木だけ簡略版や板に落とすための材料。
void Renderer::BuildForestShotDistances(std::span<const CameraState> cameraSamples,
                                        ForestShotDistances& distances, bool includeReducedProps) const {
  using namespace DirectX;
  for (const SceneObject& object : m_productionForest.objects) {

    // 同じ木の部品ごとに測っても無駄なので、代表の1つだけ測る。
    if (object.assetRange != 0) continue;
    const UINT sourceModel = object.assetMesh;
    const auto impostor = m_treeImpostorModels.find(sourceModel);
    const bool hasImpostor = impostor != m_treeImpostorModels.end();
    const bool hasTreeLod = hasImpostor || m_treeCoarseModels.contains(sourceModel) || m_treeFarModels.contains(sourceModel);
    const bool hasReducedProp = includeReducedProps && m_forestReducedModels.contains(sourceModel);
    if (!hasTreeLod && !hasReducedProp) continue;

    const XMMATRIX world = XMLoadFloat4x4(&object.world);
    const auto& bounds = m_productionModels[sourceModel].mesh.bounds;

    constexpr float boundsPadding = .15f;
    XMFLOAT3 minimum{FLT_MAX, FLT_MAX, FLT_MAX};
    XMFLOAT3 maximum{-FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (UINT corner = 0; corner < 8; ++corner) {
      const float x = corner & 1 ? bounds.maximum.x + boundsPadding : bounds.minimum.x - boundsPadding;
      const float y = corner & 2 ? bounds.maximum.y + boundsPadding : bounds.minimum.y - boundsPadding;
      const float z = corner & 4 ? bounds.maximum.z + boundsPadding : bounds.minimum.z - boundsPadding;
      XMFLOAT3 point;
      XMStoreFloat3(&point, XMVector3TransformCoord(XMVectorSet(x, y, z, 1), world));
      minimum = {std::min(minimum.x, point.x), std::min(minimum.y, point.y), std::min(minimum.z, point.z)};
      maximum = {std::max(maximum.x, point.x), std::max(maximum.y, point.y), std::max(maximum.z, point.z)};
    }

    bool impostorClearOfCameras = hasImpostor;
    XMVECTOR impostorCenter = XMVectorZero();
    float impostorClearance = 0.0f;
    XMMATRIX worldToModel = XMMatrixIdentity();
    if (hasImpostor) {
      const auto& impostorBounds = m_productionModels[impostor->second].mesh.bounds;
      impostorCenter = (XMLoadFloat3(&impostorBounds.minimum) + XMLoadFloat3(&impostorBounds.maximum)) * .5f;
      const float impostorRadius = (impostorBounds.maximum.x - impostorBounds.minimum.x) * .5f;
      impostorClearance = impostorRadius * 1.3f;
      worldToModel = XMMatrixInverse(nullptr, world);
    }

    float trunkDistanceSquared = FLT_MAX;
    float boundsDistanceSquared = FLT_MAX;
    for (const auto& camera : cameraSamples) {
      const auto [x, y, z] = camera.position;
      const float trunkX = object.world._41 - x;
      const float trunkZ = object.world._43 - z;
      trunkDistanceSquared = std::min(trunkDistanceSquared, trunkX * trunkX + trunkZ * trunkZ);
      // 水面に映る姿も見る。直接は遠くても、反射では近くに映ることがある。
      const float reflectedHeight = 2.0f * WaterMaterial::SurfaceHeight - y;

      const float dx = x - std::clamp(x, minimum.x, maximum.x);
      const float dz = z - std::clamp(z, minimum.z, maximum.z);
      for (const float cameraHeight : {y, reflectedHeight}) {
        const float dy = cameraHeight - std::clamp(cameraHeight, minimum.y, maximum.y);
        boundsDistanceSquared = std::min(boundsDistanceSquared, dx * dx + dy * dy + dz * dz);
        if (impostorClearOfCameras) {
          const auto localCamera = XMVector3TransformCoord(XMVectorSet(x, cameraHeight, z, 1), worldToModel);
          const float distanceToCenter = XMVectorGetX(XMVector3Length(localCamera - impostorCenter));
          impostorClearOfCameras = distanceToCenter > impostorClearance;
        }
      }
    }

    const float closestBounds = std::max(0.0f, std::sqrt(boundsDistanceSquared) - .25f);
    distances.emplace(object.stableId, ForestShotDistance{
        std::sqrt(trunkDistanceSquared), closestBounds, impostorClearOfCameras});
  }
}


// この木を今どの形で描くかを決める。近い木は本物、遠い木ほど軽い形へ。
// 解像度が上がると粗さが見えやすくなるので、切り替え距離も解像度に合わせて伸ばす。
UINT Renderer::SelectTreeModel(const SceneObject &actor, bool geometryPass,
                               UINT shadowPass, bool reflectionPass,
                               const CameraState* freeCamera) const {
  if (!m_treeLodEnabled)
    return actor.assetMesh;
  const auto cached = m_treeCachedModels.find(actor.assetMesh);
  const UINT fullModel =
      cached != m_treeCachedModels.end() ? cached->second : actor.assetMesh;
  if (!geometryPass && !m_treeShadowLodEnabled)
    return actor.assetMesh;
  // 自由カメラで近づいて見ている木は、撮影用の距離表で落とさない。確認作業の邪魔になる。
  if (freeCamera) {

    const float dx = actor.world._41 - freeCamera->position[0];
    const float dz = actor.world._43 - freeCamera->position[2];
    constexpr float inspectionDistance = 32.0f;
    if (dx * dx + dz * dz < inspectionDistance * inspectionDistance)
      return fullModel;
  }

  const auto& shotDistances = m_titlePresentation ? m_titleForestDistances : m_filmForestDistances;
  const UINT placementId = actor.stableId - actor.assetRange;
  const auto placement = shotDistances.find(placementId);
  const auto* distance = placement != shotDistances.end() ? &placement->second : nullptr;

  constexpr float closeDetailDistance = 4.0f;
  const auto farCompanion = m_treeFarModels.find(actor.assetMesh);
  const float resolutionScale = std::max(1.0f, static_cast<float>(m_height) / 1080.0f);

  const float previewImpostorDistance = m_titlePresentation ? 12.0f : 8.0f;
  const float impostorDistanceAt1080p = m_quality == QualityPreset::Cinematic ? 28.0f :
                                       m_quality == QualityPreset::High ? 16.0f : previewImpostorDistance;
  const float impostorDistance = impostorDistanceAt1080p * resolutionScale;
  const auto impostor = m_treeImpostorModels.find(actor.assetMesh);
  constexpr UINT directionalCascadeCount = 3;
  const bool directionalShadow = !geometryPass && shadowPass < directionalCascadeCount;
  // 板への切り替えは、撮影中ずっと遠い木だけ。途中で近づく木を板にすると目立つ。
  // 影は粗さが目立ちにくいので、影側だけ早めに板へ落とす。
  if (m_farTreeLodEnabled && (geometryPass || directionalShadow) && impostor != m_treeImpostorModels.end()) {
    const bool distantThroughoutShot = distance && distance->boundsMetres >= impostorDistance;
    const bool canShowImpostor = distantThroughoutShot && (!m_titlePresentation || distance->impostorClearOfCameras);
    const bool useBroadleafNearShadow = !m_titlePresentation &&
        m_productionModels[actor.assetMesh].mesh.name == "broadleaf_tree";
    const bool useForShadow = directionalShadow && (shadowPass > 0 || useBroadleafNearShadow);
    if (canShowImpostor || useForShadow)
      return impostor->second;

    const bool preserveNearReflection = m_titlePresentation && distance && distance->boundsMetres < closeDetailDistance;
    if (reflectionPass && m_quality == QualityPreset::Preview && distance &&
        distance->impostorClearOfCameras && !preserveNearReflection)
      return impostor->second;
  }
  const auto reduced = m_forestReducedModels.find(actor.assetMesh);

  // 軽量版はプレビュー時だけ。近い木まで落とすと画質確認の意味がなくなる。
  const bool allowsReducedMesh = m_titlePresentation
      ? distance && distance->boundsMetres >= closeDetailDistance
      : !distance || distance->trunkMetres >= closeDetailDistance || !geometryPass || reflectionPass;
  if (m_quality == QualityPreset::Preview && reduced != m_forestReducedModels.end() && allowsReducedMesh)
    return reduced->second;
  const float farMeshDistanceAt1080p = m_quality == QualityPreset::Cinematic ? 40.0f :
                                     m_quality == QualityPreset::High ? 28.0f : 20.0f;
  const float farMeshDistance = farMeshDistanceAt1080p * resolutionScale;
  if (m_farTreeLodEnabled && farCompanion != m_treeFarModels.end() && distance && distance->boundsMetres >= farMeshDistance)
    return farCompanion->second;
  const auto companion = m_treeCoarseModels.find(actor.assetMesh);
  if (companion == m_treeCoarseModels.end())
    return fullModel;
  if (!geometryPass)
    return directionalShadow && shadowPass > 0 ? companion->second : fullModel;
  if (m_quality == QualityPreset::Cinematic)
    return fullModel;
  if (!distance) return fullModel;
  const float retainDistance = m_quality == QualityPreset::High ? 10.0f : 6.0f;
  const float distanceToDetail = m_titlePresentation ? distance->boundsMetres : distance->trunkMetres;
  return distanceToDetail >= retainDistance ? companion->second : fullModel;
}

// 読み込んだモデルを、実際の森の配置として並べる。
// 地形が無ければ森自体が成立しないので、空を返して描画側に任せる。
SceneSnapshot Renderer::BuildProductionForest(const std::unordered_map<unsigned, float>& treeHeights) const
{
    using namespace DirectX;
    SceneSnapshot scene;
    scene.overrideLocalLights = true;
    scene.pointLight.intensity = 0;
    scene.spotLight.intensity = 0;
    scene.casterBounds = {{ForestLayoutMinimum[0], ForestLayoutMinimum[1], ForestLayoutMinimum[2]},
                          {ForestLayoutMaximum[0], ForestLayoutMaximum[1], ForestLayoutMaximum[2]}};
    auto add = [&](UINT model, const XMMATRIX& world, UINT stableId, bool castsShadow, bool reflection) {

        const auto& bounds = m_productionModels[model].mesh.bounds;
        if (castsShadow)
            for (unsigned corner = 0; corner < 8; ++corner)
            {
                XMFLOAT3 p;
                XMStoreFloat3(&p, XMVector3TransformCoord(XMVectorSet(
                    corner & 1 ? bounds.maximum.x : bounds.minimum.x,
                    corner & 2 ? bounds.maximum.y : bounds.minimum.y,
                    corner & 4 ? bounds.maximum.z : bounds.minimum.z, 1), world));
                auto& minimum = scene.casterBounds.minimum;
                auto& maximum = scene.casterBounds.maximum;
                minimum = {std::min(minimum.x, p.x), std::min(minimum.y, p.y), std::min(minimum.z, p.z)};
                maximum = {std::max(maximum.x, p.x), std::max(maximum.y, p.y), std::max(maximum.z, p.z)};
            }
        for (UINT range = 0; range < m_productionModels[model].mesh.ranges.size(); ++range)
        {
            SceneObject object;
            object.stableId = stableId + range;
            object.mesh = PrimitiveMesh::Imported;
            object.assetMesh = model;
            object.assetRange = range;
            object.castsShadow = castsShadow;
            object.appearsInReflection = reflection;
            XMStoreFloat4x4(&object.world, world);
            scene.objects.push_back(object);
        }
    };
    std::map<std::string, UINT> models;
    bool terrain = false;
    for (UINT model = 0; model < m_productionModels.size(); ++model)
    {
        const auto& name = m_productionModels[model].mesh.name;
        models.emplace(name, model);
        if (name.starts_with("forest_"))
        {
            const bool water = name == "forest_water";
            add(model, XMMatrixIdentity(), 10000 + model * 64, !water, !water);
            terrain |= name == "forest_terrain";
        }
    }
    if (!terrain)
        return {};

    for (const auto& placement : ForestPlacements)
    {
        const auto model = models.find(placement.meshName);
        if (model == models.end())
            continue;  
        XMFLOAT4X4 matrix;
        static_assert(sizeof(matrix) == sizeof(placement.world));
        std::memcpy(&matrix, placement.world, sizeof(matrix));
        // 配置データのままだと少し浮く木がある。地面に合わせる補正をここで足す。
        const auto grounding = std::lower_bound(std::begin(ForestGroundOffsets), std::end(ForestGroundOffsets),
            placement.stableId, [](const auto& entry, unsigned id) { return entry.stableId < id; });
        if (grounding != std::end(ForestGroundOffsets) && grounding->stableId == placement.stableId)
            matrix._42 += grounding->offsetY;
        if (const auto contact = treeHeights.find(placement.stableId); contact != treeHeights.end())
        {
            // 手前の撮影済み区間では深く植えた木を持ち上げず、浮きだけを補正する。
            matrix._42 = matrix._43 >= 55.f ? contact->second : std::min(matrix._42, contact->second);
        }
        add(model->second, XMLoadFloat4x4(&matrix), placement.stableId,
            placement.castsShadow, placement.reflection);
    }
    return scene;
}

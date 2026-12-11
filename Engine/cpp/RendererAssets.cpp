#include "Renderer.h"
#include "ForestLayoutData.h"
#include "TreeVertexPacking.h"
#include "WaterMaterialData.h"
#include "RiverFlowData.h"
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <algorithm>
#include <cfloat>
#include <climits>

using Microsoft::WRL::ComPtr;
namespace
{
void Check(HRESULT hr)
{

    if (FAILED(hr))
        throw std::runtime_error("Production GPU upload failed.");
}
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

    std::map<std::tuple<std::filesystem::path, size_t, float>, ComPtr<ID3D12Resource>> textureCache;
    TextureUploadBatch textureBatch{*this};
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
        const bool impostor=model.mesh.name.starts_with("fir_tree_impostor_");
        bool invalidImpostor=impostor&&std::any_of(model.mesh.materials.begin(),model.mesh.materials.end(),
            [](const auto& material){return std::any_of(material.textures.begin(),material.textures.end(),
                [](const auto& path){return path.empty();});});

        const bool packedVertices = !impostor && model.mesh.name != "forest_water";
        model.vertexStride = packedVertices ? sizeof(PackedTreeVertex) : sizeof(SceneVertex);
        constexpr std::size_t maxVerticesFor16BitIndices = static_cast<std::size_t>(UINT16_MAX) + 1;
        if (model.mesh.vertices.size() <= maxVerticesFor16BitIndices)
            model.indexFormat = DXGI_FORMAT_R16_UINT;
        if (model.mesh.name == "forest_water" && m_waterOutline.empty())
        {
            m_waterOutline = BuildWaterOutline(model.mesh);
            m_reflectionAperture.reserve(m_waterOutline.size() + 1);
        }
        {

            ProceduralGeometry geometry;
            geometry.vertices = std::move(model.mesh.vertices);
            geometry.indices = std::move(model.mesh.indices);
            UploadMeshBuffers(geometry, model.vertices, model.indices, packedVertices, model.indexFormat);
        }
        const auto name = relative.wstring();
        model.vertices->SetName((name + L" vertices").c_str());
        model.indices->SetName((name + L" indices").c_str());
        for (const auto &material : model.mesh.materials)
        {
            ProductionMaterial gpu;
            gpu.material = material;
            for (size_t channel = 0; channel < 3; ++channel)
            {
                const auto key = material.textures[channel].empty()
                                     ? std::filesystem::path(L"fallback" + std::to_wstring(channel))
                                     : material.textures[channel];
                const float cutoff = channel == 0 && material.cutout ? material.alphaCutoff : 0;
                const auto cacheKey = std::make_tuple(key, channel, cutoff);
                const auto cached = textureCache.find(cacheKey);
                if (cached != textureCache.end())
                    gpu.textures[channel] = cached->second;
                else
                {
                    AssetTexture image;
                    try
                    {
                        image = LoadAssetTexture(material.textures[channel], static_cast<TextureRole>(channel),
                                                 cutoff);
                        if(impostor&&(image.mips.front().width!=4096||image.mips.front().height!=2560))
                            throw std::runtime_error("Tree impostor atlas must contain 8 by 5 tiles of 512 pixels.");
                    }
                    catch (const std::exception &error)
                    {
                        OutputDebugStringA(error.what());
                        invalidImpostor |= impostor;
                        image = LoadAssetTexture({}, static_cast<TextureRole>(channel));
                    }
                    gpu.textures[channel] = UploadAssetTexture(image, &textureBatch);
                    gpu.textures[channel]->SetName(key.c_str());
                    textureCache.emplace(cacheKey, gpu.textures[channel]);
                }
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
    m_productionForest = BuildProductionForest();
    m_waterObstacleMask = 0;
    for (UINT obstacle = 0; obstacle < RiverFlow::ObstacleCount; ++obstacle)
        if (std::any_of(m_productionModels.begin(), m_productionModels.end(), [&](const auto& model)
            { return model.mesh.name == RiverFlow::SourceMeshNames[obstacle]; }))
            m_waterObstacleMask |= 1u << obstacle;
    ConfigureTreeLods();
}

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


void Renderer::BuildForestShotDistances(std::span<const CameraState> cameraSamples,
                                        ForestShotDistances& distances, bool includeReducedProps) const {
  using namespace DirectX;
  for (const SceneObject& object : m_productionForest.objects) {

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

SceneSnapshot Renderer::BuildProductionForest() const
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
        const auto grounding = std::lower_bound(std::begin(ForestGroundOffsets), std::end(ForestGroundOffsets),
            placement.stableId, [](const auto& entry, unsigned id) { return entry.stableId < id; });
        if (grounding != std::end(ForestGroundOffsets) && grounding->stableId == placement.stableId)
            matrix._42 += grounding->offsetY;
        add(model->second, XMLoadFloat4x4(&matrix), placement.stableId,
            placement.castsShadow, placement.reflection);
    }
    return scene;
}

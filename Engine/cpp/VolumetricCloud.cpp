// ============================================================
// ファイル: VolumetricCloud.cpp
// 体積雲の本体。自作 FBM＋3段階 Worley の3Dテクスチャを、シェーダ側でレイマーチする。
// 問題はフル解像度で歩数を稼ぐと重いこと。考えは半解像度＋時間再投影で画素数を落とすこと。
// やったことは March→Temporal→Composite の3段構成。Preview 1080p で 3.39ms（RTX 3050 Laptop 実測）。
// このファイルはノイズ生成とパスの段取りが担当で、雲の陰影そのものは VolumetricCloud.hlsl 側。
// ============================================================
#include "../h/PlaybackShader.h"
#include "VolumetricCloud.h"
#include "GpuProfiler.h"
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <d3dcompiler.h>
#include <stdexcept>
#include <string>
#include <vector>

using namespace DirectX;
using Microsoft::WRL::ComPtr;
namespace
{
void CheckCloud(HRESULT result, const char *operation)
{
    if (FAILED(result))
        throw std::runtime_error(std::string(operation) + " failed.");
}
D3D12_HEAP_PROPERTIES Heap(D3D12_HEAP_TYPE type)
{
    D3D12_HEAP_PROPERTIES p{};
    p.Type = type;
    p.CreationNodeMask = p.VisibleNodeMask = 1;
    return p;
}
D3D12_RESOURCE_DESC Buffer(UINT64 bytes)
{
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = bytes;
    d.Height = d.DepthOrArraySize = d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return d;
}
// 状態遷移はここで一本化する。書き手と読み手の切り替えを散らすとバリア漏れが起きる。
D3D12_RESOURCE_BARRIER Transition(ID3D12Resource *resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    return b;
}
// 格子座標から決定的な乱数を作る。同じ座標なら毎回同じ値でないと、雲の形が安定しない。
std::uint32_t Hash(std::uint32_t v)
{

    v ^= v >> 16;
    v *= 0x7feb352d;
    v ^= v >> 15;
    v *= 0x846ca68b;
    return v ^ (v >> 16);
}

// period で座標を巻くのが肝。テクスチャの端と端がつながり、繰り返し模様に継ぎ目が出ない。
float Random(int x, int y, int z, int period, UINT channel = 0)
{

    auto wrap = [&](int v) { return static_cast<UINT>((v % period + period) % period); };

    const UINT xSeed = wrap(x) * 73856093u;
    const UINT ySeed = wrap(y) * 19349663u;
    const UINT zSeed = wrap(z) * 83492791u;
    const UINT channelSeed = channel * 2971215073u;
    const UINT random24Bits = Hash(xSeed ^ ySeed ^ zSeed ^ channelSeed) & 0xffffffu;
    return random24Bits / 16777216.0f;
}
// 格子の角の値を滑らかに混ぜる。直線補間だと格子の筋が見えるので smoothstep 形に寄せる。
float ValueNoise(float x, float y, float z, int period)
{
    const int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y)),
              iz = static_cast<int>(std::floor(z));
    float fx = x - ix, fy = y - iy, fz = z - iz;
    fx = fx * fx * (3 - 2 * fx);
    fy = fy * fy * (3 - 2 * fy);
    fz = fz * fz * (3 - 2 * fz);
    auto mix = [](float a, float b, float t) { return a + (b - a) * t; };

    float slices[2]{};
    for (int dz = 0; dz < 2; ++dz)
    {
        const int cellZ = iz + dz;
        const float lowerRow = mix(Random(ix, iy, cellZ, period), Random(ix + 1, iy, cellZ, period), fx);
        const float upperRow = mix(Random(ix, iy + 1, cellZ, period), Random(ix + 1, iy + 1, cellZ, period), fx);
        slices[dz] = mix(lowerRow, upperRow, fy);
    }
    return mix(slices[0], slices[1], fz);
}
// 一番近い種点までの距離で模様を作る。これが雲のもこもこした膨らみの元になる。
// 隣のセルまで見るのは、種点がセルの外にある場合を取りこぼさないため。
float Worley(float x, float y, float z, int period)
{
    const int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y)),
              iz = static_cast<int>(std::floor(z));

    float nearest = 4;
    for (int dz = -1; dz <= 1; ++dz)
        for (int dy = -1; dy <= 1; ++dy)
            for (int dx = -1; dx <= 1; ++dx)
            {
                const int a = ix + dx, b = iy + dy, c = iz + dz;
                const float px = a + Random(a, b, c, period, 1) - x, py = b + Random(a, b, c, period, 2) - y,
                            pz = c + Random(a, b, c, period, 3) - z;
                nearest = std::min(nearest, px * px + py * py + pz * pz);
            }
    return std::clamp(1 - std::sqrt(nearest) / 1.15f, 0.0f, 1.0f);
}
}  


// 品質ごとの歩数。Preview は軽さ優先で、歩数を落とした分は時間方向の蓄積で補う。
UINT VolumetricCloud::ViewSteps(QualityPreset q)
{


    return q == QualityPreset::Cinematic ? 288u : q == QualityPreset::High ? 216u : 112u;
}


// 定数とセグメントのサイズは固定で確認する。HLSL 側とずれたら起動時に気付きたい。
// 所有権: deviceはComPtrで保持する。depthはSRVへ焼く借り物で、差し替えたらResizeで張り直す。
// ノイズ・履歴・定数はこのクラス所有。定数はMapしっぱなしで破棄時にUnmapする。
VolumetricCloud::VolumetricCloud(ID3D12Device *device, UINT width, UINT height, ID3D12Resource *depth)
    : m_device(device), m_width(width), m_height(height)
{
    static_assert(sizeof(LightningEvents::Segment) == 32);
    static_assert(sizeof(Constants) == 2448);
    CreatePipeline();
    CreateNoise();
    CreateTargets(depth);
    const auto upload = Heap(D3D12_HEAP_TYPE_UPLOAD);
    const auto cb = Buffer((sizeof(Constants) + 255) & ~UINT64(255));
    for (UINT i = 0; i < m_constants.size(); ++i)
    {
        CheckCloud(m_device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &cb,
                                                     D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                     IID_PPV_ARGS(&m_constants[i])),
                   "Create cloud constants");
        const D3D12_RANGE noRead{0, 0};
        CheckCloud(m_constants[i]->Map(0, &noRead, &m_mapped[i]), "Map cloud constants");
    }
}
VolumetricCloud::~VolumetricCloud()
{
    for (UINT i = 0; i < m_constants.size(); ++i)
        if (m_constants[i] && m_mapped[i])
            m_constants[i]->Unmap(0, nullptr);
}


// 入力は定数1つ＋SRV 7枚に固定する。パスごとに結び直すより、テーブルを差し替える方が楽。
void VolumetricCloud::CreatePipeline()
{
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 7;
    D3D12_ROOT_PARAMETER parameters[2]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable = {1, &range};
    parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC samplers[2]{};
    for (UINT i = 0; i < 2; ++i)
    {
        auto &s = samplers[i];
        s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        s.AddressU = s.AddressV = s.AddressW = i ? D3D12_TEXTURE_ADDRESS_MODE_WRAP : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        s.MaxLOD = D3D12_FLOAT32_MAX;
        s.ShaderRegister = i;
        s.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    D3D12_ROOT_SIGNATURE_DESC signature{};
    signature.NumParameters = 2;
    signature.pParameters = parameters;
    signature.NumStaticSamplers = 2;
    signature.pStaticSamplers = samplers;
    ComPtr<ID3DBlob> serialized, errors, vertex, pixel;
    CheckCloud(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors),
               "Serialize cloud signature");
    CheckCloud(m_device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                             IID_PPV_ARGS(&m_signature)),
               "Create cloud signature");
    wchar_t executable[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
    if (!length || length >= MAX_PATH)
        throw std::runtime_error("Could not locate cloud shader.");
    const std::wstring path(executable, length),
        shader = path.substr(0, path.find_last_of(L"\\/") + 1) + L"VolumetricCloud.hlsl";
    auto compile = [&](const char *entry, const char *profile, ComPtr<ID3DBlob> &blob) {
        const HRESULT result = LoadPlaybackShader(shader.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry,
                                                  profile, D3DCOMPILE_ENABLE_STRICTNESS, 0, &blob, &errors);
        if (FAILED(result))
            throw std::runtime_error(errors ? static_cast<const char *>(errors->GetBufferPointer()) : entry);
    };
    compile("VSFullScreen", "vs_5_0", vertex);
    // March / Temporal / Composite / Lightning の4パス。稲妻だけ頂点シェーダが別。
    const char *entries[]{"MarchPS", "TemporalPS", "CompositePS", "LightningPS"};
    for (UINT i = 0; i < 4; ++i)
    {
        if (i == 3) compile("LightningVS", "vs_5_0", vertex);
        compile(entries[i], "ps_5_0", pixel);
        D3D12_GRAPHICS_PIPELINE_STATE_DESC p{};
        p.pRootSignature = m_signature.Get();
        p.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
        p.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
        p.BlendState.IndependentBlendEnable = TRUE;
        for (auto &b : p.BlendState.RenderTarget)
        {
            b.SrcBlend = b.SrcBlendAlpha = D3D12_BLEND_ONE;
            b.DestBlend = b.DestBlendAlpha = i == 3 ? D3D12_BLEND_ONE :
                i == 2 ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_ZERO;
            b.BlendEnable = i >= 2;
            b.BlendOp = b.BlendOpAlpha = D3D12_BLEND_OP_ADD;
            b.LogicOp = D3D12_LOGIC_OP_NOOP;
            b.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        }
        p.SampleMask = UINT_MAX;
        p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        p.RasterizerState.DepthClipEnable = TRUE;
        p.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        p.SampleDesc.Count = 1;
        p.NumRenderTargets = i >= 2 ? 1 : 2;
        p.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        if (i < 2)
            p.RTVFormats[1] = DXGI_FORMAT_R32G32_FLOAT;
        CheckCloud(m_device->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&m_pipeline[i])), "Create cloud pipeline");
    }
}


// ノイズは起動時に CPU で焼いて GPU へ送る。毎フレーム生成する理由がない。
// 大きい形（FBM）と細部（Worley 3段階）を分けることで、輪郭と質感を別々に調整できる。
// 転送用バッファと専用キューは関数内の所有。フェンスで完了を待ってから戻るので、
// 戻った時点でノイズは読める状態で、転送用も解放してよい。MapはUnmapしてからコピーを積む。
void VolumetricCloud::CreateNoise()
{


    ComPtr<ID3D12CommandQueue> queue;
    D3D12_COMMAND_QUEUE_DESC q{};
    q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    CheckCloud(m_device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)), "Create noise upload queue");
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    CheckCloud(m_device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&allocator)), "Create noise upload allocator");
    CheckCloud(m_device->CreateCommandList(0, q.Type, allocator.Get(), nullptr, IID_PPV_ARGS(&list)),
               "Create noise upload list");
    std::array<ComPtr<ID3D12Resource>, 2> uploads;
    const auto gpu = Heap(D3D12_HEAP_TYPE_DEFAULT), cpu = Heap(D3D12_HEAP_TYPE_UPLOAD);
    // 64^3 が大きい形、32^3 が細部。細部は繰り返し読むので解像度は低くて足りる。
    for (UINT texture = 0; texture < 2; ++texture)
    {
        const UINT size = texture ? 32 : 64;
        D3D12_RESOURCE_DESC d{};
        d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        d.Width = d.Height = size;
        d.DepthOrArraySize = static_cast<UINT16>(size);
        d.MipLevels = 1;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count = 1;
        CheckCloud(m_device->CreateCommittedResource(&gpu, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST,
                                                     nullptr, IID_PPV_ARGS(&m_noise[texture])),
                   "Create cloud noise texture");
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT64 total = 0;
        m_device->GetCopyableFootprints(&d, 0, 1, 0, &footprint, nullptr, nullptr, &total);
        const auto buffer = Buffer(total);
        CheckCloud(m_device->CreateCommittedResource(&cpu, D3D12_HEAP_FLAG_NONE, &buffer,
                                                     D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                     IID_PPV_ARGS(&uploads[texture])),
                   "Create noise upload buffer");
        void *mapped = nullptr;
        const D3D12_RANGE noRead{0, 0};
        CheckCloud(uploads[texture]->Map(0, &noRead, &mapped), "Map cloud noise upload");
        for (UINT z = 0; z < size; ++z)
            for (UINT y = 0; y < size; ++y)
                for (UINT x = 0; x < size; ++x)
                {
                    const float u = (x + .5f) / size, v = (y + .5f) / size, w = (z + .5f) / size;
                    // FBM は4オクターブ。粗い形に細かい揺らぎを重ねて、雲らしい不均一さを作る。
                    float fbm = 0, amplitude = .533333f;
                    for (int octave = 0; octave < 4; ++octave)
                    {
                        const int period = 2 << octave;
                        fbm += ValueNoise(u * period, v * period, w * period, period) * amplitude;
                        amplitude *= .5f;
                    }
                    // Worley は粗・中・細の3段階。1段階だけだと膨らみの大きさが均一に見える。
                    const float cellular = Worley(u * 4, v * 4, w * 4, 4);
                    const float medium = Worley(u * 8, v * 8, w * 8, 8);
                    const float fine = Worley(u * 16, v * 16, w * 16, 16);

                    const UINT64 sliceRow = static_cast<UINT64>(z) * size + y;
                    const UINT64 rowOffset = sliceRow * footprint.Footprint.RowPitch;
                    auto* output = static_cast<unsigned char*>(mapped) + footprint.Offset + rowOffset + x * 4;

                    // 細部テクスチャの R は3段階の合成、GBA は段階そのもの。シェーダ側で使い分けられる。
                    const float detail = cellular * .625f + medium * .25f + fine * .125f;
                    output[0] = static_cast<unsigned char>(std::clamp(texture ? detail : fbm, 0.0f, 1.0f) * 255);
                    output[1] = static_cast<unsigned char>(cellular * 255);
                    output[2] = static_cast<unsigned char>(medium * 255);
                    output[3] = static_cast<unsigned char>(fine * 255);
                }
        uploads[texture]->Unmap(0, nullptr);
        D3D12_TEXTURE_COPY_LOCATION source{}, destination{};
        source.pResource = uploads[texture].Get();
        source.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        source.PlacedFootprint = footprint;
        destination.pResource = m_noise[texture].Get();
        destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
        const auto readable = Transition(m_noise[texture].Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        list->ResourceBarrier(1, &readable);
    }
    CheckCloud(list->Close(), "Close noise upload list");
    ID3D12CommandList *submitted[]{list.Get()};
    queue->ExecuteCommandLists(1, submitted);
    ComPtr<ID3D12Fence> fence;
    CheckCloud(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "Create noise upload fence");
    CheckCloud(queue->Signal(fence.Get(), 1), "Signal noise upload fence");
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event)
        throw std::runtime_error("Could not create noise upload event.");
    const HRESULT result = fence->SetEventOnCompletion(1, event);
    if (FAILED(result))
    {
        CloseHandle(event);
        CheckCloud(result, "Wait noise upload");
    }

    WaitForSingleObject(event, INFINITE);
    CloseHandle(event);
}


D3D12_GPU_DESCRIPTOR_HANDLE VolumetricCloud::Table(UINT index) const
{
    auto h = m_srvHeap->GetGPUDescriptorHandleForHeapStart();
    h.ptr += static_cast<UINT64>(index) * 7 * m_srvStride;
    return h;
}

D3D12_CPU_DESCRIPTOR_HANDLE VolumetricCloud::Rtv(UINT index, bool metadata) const
{
    auto h = m_rtvHeap->GetCPUDescriptorHandleForHeapStart();
    h.ptr += (index * 2 + static_cast<UINT>(metadata)) * static_cast<SIZE_T>(m_rtvStride);
    return h;
}


// 描画先は半解像度。雲は輪郭が柔らかいので、画素数を落としても見た目の損が小さい。
// 色に加えてメタデータも持つのは、再投影で「どこから来た画素か」を追うため。
void VolumetricCloud::CreateTargets(ID3D12Resource *depth)
{
    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap.NumDescriptors = 6;
    CheckCloud(m_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&m_rtvHeap)), "Create cloud RTV heap");
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.NumDescriptors = 35;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    CheckCloud(m_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&m_srvHeap)), "Create cloud SRV heap");
    m_srvStride = m_device->GetDescriptorHandleIncrementSize(heap.Type);
    m_rtvStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    const auto gpu = Heap(D3D12_HEAP_TYPE_DEFAULT);
    for (UINT i = 0; i < 3; ++i)
        for (UINT meta = 0; meta < 2; ++meta)
        {
            D3D12_RESOURCE_DESC d{};
            d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            d.Width = std::max(1u, (m_width + 1) / 2);
            d.Height = std::max(1u, (m_height + 1) / 2);
            d.DepthOrArraySize = d.MipLevels = 1;
            d.SampleDesc.Count = 1;
            d.Format = meta ? DXGI_FORMAT_R32G32_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            D3D12_CLEAR_VALUE clear{};
            clear.Format = d.Format;
            auto &resource = meta ? m_metadata[i] : m_color[i];
            CheckCloud(m_device->CreateCommittedResource(&gpu, D3D12_HEAP_FLAG_NONE, &d,
                                                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, &clear,
                                                         IID_PPV_ARGS(&resource)),
                       "Create cloud half-resolution image");
            m_device->CreateRenderTargetView(resource.Get(), nullptr, Rtv(i, meta != 0));
        }
    // 入力テーブルは用途別に5組。履歴の参照先だけが違う組を用意しておく。
    for (UINT table = 0; table < 5; ++table)
    {
        const UINT history = table == 1 || table == 4 ? 2 : 1;
        ID3D12Resource *resources[]{depth,
                                    m_noise[0].Get(),
                                    m_noise[1].Get(),
                                    m_color[0].Get(),
                                    m_metadata[0].Get(),
                                    m_color[history].Get(),
                                    m_metadata[history].Get()};
        for (UINT input = 0; input < 7; ++input)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.Format = input == 0 ? DXGI_FORMAT_R32_FLOAT : resources[input]->GetDesc().Format;
            srv.ViewDimension =
                input == 1 || input == 2 ? D3D12_SRV_DIMENSION_TEXTURE3D : D3D12_SRV_DIMENSION_TEXTURE2D;
            if (srv.ViewDimension == D3D12_SRV_DIMENSION_TEXTURE3D)
                srv.Texture3D.MipLevels = 1;
            else
                srv.Texture2D.MipLevels = 1;
            auto handle = m_srvHeap->GetCPUDescriptorHandleForHeapStart();
            handle.ptr += (table * 7 + input) * static_cast<SIZE_T>(m_srvStride);
            m_device->CreateShaderResourceView(resources[input], &srv, handle);
        }
    }
    // 作り直した直後の履歴は信用しない。古い絵を混ぜると残像になる。
    m_historyValid = false;
    m_history = 0;
}


// 前提: 呼ぶ前にGPUが旧ターゲットと履歴を読み終わっていること。depthは新しい借り物を渡す。
void VolumetricCloud::Resize(UINT width, UINT height, ID3D12Resource *depth)
{
    m_width = width;
    m_height = height;
    CreateTargets(depth);
}


// 1フレームの段取り。まず履歴が使えるか判定し、定数を詰めて3パスを積む。
// 前提: commandsとhdrは借り物。定数はframeIndexの枠へ書くので、その枠をGPUが読み終わってから呼ぶ。
// 履歴テクスチャはフレームをまたいでこのクラスが持ち、状態は各段で切り替えて戻す。
void VolumetricCloud::Render(ID3D12GraphicsCommandList *commands, D3D12_CPU_DESCRIPTOR_HANDLE hdr,
                             const CloudFrame &frame, GpuProfiler *profiler)
{
    if (frame.frameIndex >= m_constants.size())
        throw std::runtime_error("Invalid cloud constant frame.");

    // 前フレームとの差を見る。時間が跳んだ／カメラが飛んだら、再投影の前提が崩れる。
    const float elapsedSincePreviousFrame = frame.elapsed - m_previous.elapsed;
    const XMVECTOR cameraDisplacement = XMLoadFloat3(&frame.cameraPosition) - XMLoadFloat3(&m_previous.cameraPosition);
    const float cameraTravelMetres = XMVectorGetX(XMVector3Length(cameraDisplacement));


    const auto close = [](float a, float b, float absolute, float relative = 0.0f) {
        return std::abs(a - b) <= std::max(absolute, std::max(std::abs(a), std::abs(b)) * relative);
    };
    const auto close3 = [&](const XMFLOAT3 &a, const XMFLOAT3 &b, float absolute, float relative = 0.0f) {
        return close(a.x, b.x, absolute, relative) && close(a.y, b.y, absolute, relative) &&
               close(a.z, b.z, absolute, relative);
    };

    // 雲の形や光が大きく変わったら履歴を捨てる。古い見た目を引きずる方が目立つ。
    const bool sameField = close(frame.bottom, m_previous.bottom, .1f) && close(frame.top, m_previous.top, .12f) &&
                           close(frame.recoveryCrownHeight, m_previous.recoveryCrownHeight, .12f) &&
                           close(frame.coverage, m_previous.coverage, .005f) &&
                           close(frame.storm, m_previous.storm, .01f) && close(frame.clearing, m_previous.clearing, .01f) &&
                           frame.hazeEnabled == m_previous.hazeEnabled &&
                           close3(frame.offset, m_previous.offset, 0.0f) &&
                           close(frame.extinction, m_previous.extinction, .002f, .02f) &&
                           close3(frame.wind, m_previous.wind, .02f) &&
                           close3(frame.lightDirection, m_previous.lightDirection, .005f) &&
                           close3(frame.lightRadiance, m_previous.lightRadiance, .02f, .02f);
    const bool samePlaybackPosition = frame.historyRevision == m_previous.historyRevision &&
                                      frame.quality == m_previous.quality;
    const bool cameraMovedContinuously = elapsedSincePreviousFrame >= 0.0f &&
                                         elapsedSincePreviousFrame <= .25f && cameraTravelMetres < 8.0f;
    const bool neitherFrameHasFlash = frame.flash < .005f && m_previous.flash < .005f;
    // 履歴を使う条件は全部そろったときだけ。閃光のフレームも混ぜると光が尾を引くので外す。
    const bool history = m_historyValid && frame.temporalEnabled && m_previous.temporalEnabled && sameField &&
                         samePlaybackPosition && cameraMovedContinuously && neitherFrameHasFlash;
    // 定数を詰める。履歴が使えないときは前フレーム行列に今の行列を入れ、再投影を実質無効にする。
    Constants c{};
    XMStoreFloat4x4(&c.inverseViewProjection, XMMatrixTranspose(XMLoadFloat4x4(&frame.inverseViewProjection)));
    XMStoreFloat4x4(&c.viewProjection, XMMatrixTranspose(XMLoadFloat4x4(&frame.viewProjection)));
    XMStoreFloat4x4(&c.previousViewProjection,
                    XMMatrixTranspose(XMLoadFloat4x4(history ? &m_previous.viewProjection : &frame.viewProjection)));
    c.cameraTime = {frame.cameraPosition.x, frame.cameraPosition.y, frame.cameraPosition.z, frame.elapsed};
    c.previousCamera = {m_previous.cameraPosition.x, m_previous.cameraPosition.y, m_previous.cameraPosition.z,
                        m_previous.elapsed};
    XMFLOAT3 direction{};
    XMStoreFloat3(&direction, XMVector3Normalize(XMLoadFloat3(&frame.lightDirection)));
    c.sunDirectionExtinction = {direction.x, direction.y, direction.z, std::clamp(frame.extinction, .001f, 1.0f)};
    c.sunColorCoverage = {frame.lightRadiance.x, frame.lightRadiance.y,
                          frame.lightRadiance.z, std::clamp(frame.coverage, .05f, .9f)};
    const float deckTop = std::max(frame.bottom + 1.0f, frame.top);

    // レイの最大長に上限を付ける。遠くまで歩いても雲は薄く、歩数の無駄になる。
    constexpr float maximumRayLengthMetres = 400.0f;
    // 再生時間から連続した位相を作る。一時停止中は雲の標本位置も止まる。
    constexpr float cyclesPerSecond = 6.f;
    const float samplePhase = std::fmod(frame.elapsed * cyclesPerSecond, 1.f);
    c.layer = {frame.bottom, deckTop + frame.recoveryCrownHeight, maximumRayLengthMetres, samplePhase};
    c.windAndClearing = {frame.wind.x, frame.wind.y, frame.wind.z, std::clamp(frame.clearing, 0.0f, 1.0f)};
    c.previousWind = {m_previous.wind.x, m_previous.wind.y, m_previous.wind.z, 0};
    c.resolution = {static_cast<float>((m_width + 1) / 2), static_cast<float>((m_height + 1) / 2),
                    static_cast<float>(m_width), static_cast<float>(m_height)};
    c.samples = {static_cast<float>(ViewSteps(frame.quality)),
                 frame.quality == QualityPreset::Preview ? 2.0f
                 : frame.quality == QualityPreset::High  ? 3.0f
                                                         : 4.0f,
                 std::clamp(frame.storm, 0.0f, 1.0f), frame.hazeEnabled ? 1.0f : 0.0f};
    // 履歴の重みは 0.85。強すぎると残像、弱すぎると半解像度の粗さが残る、その中間。
    c.temporal = {history ? 1.0f : 0.0f, .85f, deckTop, frame.recoveryCrownHeight};
    c.lightningPositionFlash = {frame.lightningPosition.x, frame.lightningPosition.y, frame.lightningPosition.z, frame.flash};
    c.lightningSettings = {frame.boltIntensity, 0.0f, frame.violetLightning ? 1.0f : 0.0f, 0.0f};
    c.lightning = frame.lightning.segments;
    c.cloudOffset = {frame.offset.x, frame.offset.y, frame.offset.z, 0};
    std::memcpy(m_mapped[frame.frameIndex], &c, sizeof(c));
    commands->SetGraphicsRootSignature(m_signature.Get());
    ID3D12DescriptorHeap *heaps[]{m_srvHeap.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetGraphicsRootConstantBufferView(0, m_constants[frame.frameIndex]->GetGPUVirtualAddress());
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commands->IASetVertexBuffers(0, 0, nullptr);
    commands->IASetIndexBuffer(nullptr);

    // 半解像度パス共通の段取り。バリア→描画→バリア戻しを1か所に閉じ込める。
    auto volumePass = [&](UINT pipeline, UINT table, UINT output) {
        D3D12_RESOURCE_BARRIER begin[]{Transition(m_color[output].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                  D3D12_RESOURCE_STATE_RENDER_TARGET),
                                       Transition(m_metadata[output].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                  D3D12_RESOURCE_STATE_RENDER_TARGET)};
        commands->ResourceBarrier(2, begin);
        D3D12_CPU_DESCRIPTOR_HANDLE targets[]{Rtv(output), Rtv(output, true)};
        commands->OMSetRenderTargets(2, targets, FALSE, nullptr);
        const D3D12_VIEWPORT viewport{0, 0, c.resolution.x, c.resolution.y, 0, 1};
        const D3D12_RECT scissor{0, 0, static_cast<LONG>(c.resolution.x), static_cast<LONG>(c.resolution.y)};
        commands->RSSetViewports(1, &viewport);
        commands->RSSetScissorRects(1, &scissor);
        commands->SetPipelineState(m_pipeline[pipeline].Get());
        commands->SetGraphicsRootDescriptorTable(1, Table(table));
        commands->DrawInstanced(3, 1, 0, 0);
        for (auto &b : begin)
            std::swap(b.Transition.StateBefore, b.Transition.StateAfter);
        commands->ResourceBarrier(2, begin);
    };
    {
        // まず今フレームの雲を半解像度で描く。ここが一番重いので計測も分ける。
        auto timing = profiler ? profiler->GetScope(commands, "Cloud.March") : GpuProfiler::Scope{};
        volumePass(0, 0, 0);
    }
    {
        auto timing = profiler ? profiler->GetScope(commands, "Cloud.Temporal") : GpuProfiler::Scope{};

        // 次に前フレームと混ぜて履歴を更新する。書き先は前回と交互に替える。
        const UINT nextHistory = 1 + m_history;
        volumePass(1, nextHistory, nextHistory);
    }
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(m_width), static_cast<float>(m_height), 0, 1};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(m_width), static_cast<LONG>(m_height)};
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &scissor);
    commands->OMSetRenderTargets(1, &hdr, FALSE, nullptr);
    {
        // 最後にフル解像度の HDR へ重ねる。雲の柔らかさで半解像度との境目は目立たない。
        auto timing = profiler ? profiler->GetScope(commands, "Cloud.Composite") : GpuProfiler::Scope{};
        commands->SetPipelineState(m_pipeline[2].Get());
        commands->SetGraphicsRootDescriptorTable(1, Table(3 + m_history));
        commands->DrawInstanced(3, 1, 0, 0);
    }
    // 稲妻は雲の後に加算する。雲の中の光として見せたいので、合成より後がいい。
    if (frame.lightning.count && frame.boltIntensity > .001f)
    {
        auto boltTiming = profiler ? profiler->GetScope(commands, "Cloud.Lightning") : GpuProfiler::Scope{};
        commands->SetPipelineState(m_pipeline[3].Get());
        commands->DrawInstanced(6, frame.lightning.count, 0, 0);
    }
    m_history = 1 - m_history;
    m_historyValid = true;
    m_previous = frame;
    ++m_historyCounts[history ? 0 : 1];
}

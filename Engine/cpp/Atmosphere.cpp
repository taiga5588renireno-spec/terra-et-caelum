// ============================================================
// ファイル: Atmosphere.cpp
// 空と霧。雲より手前の空気感を、深度を見ながら全画面1パスで HDR に重ねる。
// 問題は遠景が素の色のままだと地形と空が浮いて見えること。
// 考えは距離と高さで霧を積み、影のカスケードも見て光の当たり方をそろえること。
// ============================================================
#include "../h/PlaybackShader.h"
#include "Atmosphere.h"

#include <Windows.h>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <d3dcompiler.h>
#include <stdexcept>
#include <string>

using namespace DirectX;
using Microsoft::WRL::ComPtr;

namespace
{
// 失敗をその場で止める。空が欠けたまま進むと、原因が描画なのか生成なのか切り分けにくい。
void CheckAtmosphere(HRESULT result, const char *operation)
{
    if (FAILED(result))
        throw std::runtime_error(std::string(operation) + " failed.");
}
// シェーダは exe の隣に置く前提。作業フォルダに依存させると起動場所で壊れる。
std::wstring AtmosphereShaderPath()
{
    wchar_t path[MAX_PATH]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        throw std::runtime_error("Could not locate Atmosphere.hlsl.");
    const std::wstring executable(path, length);
    return executable.substr(0, executable.find_last_of(L"\\/") + 1) + L"Atmosphere.hlsl";
}
// 霧を積む歩数。霧は雲ほど形が細かくないので、歩数は少なめで足りる。
UINT FogSteps(QualityPreset quality)
{

    switch (quality)
    {
    case QualityPreset::High:
        return 10;
    case QualityPreset::Cinematic:
        return 12;
    default:
        return 8;
    }
}
}  


// 生成時に定数サイズを固定で確認する。HLSL 側とずれたら描画前に気付きたい。
// 所有権: deviceはComPtrで保持する。depth・影・反射深度はSRVへ焼く借り物で、
// 差し替えたらRebindResourcesかResizeで張り直す。定数はMapしっぱなしで破棄時にUnmapする。
Atmosphere::Atmosphere(ID3D12Device *device, ID3D12Resource *depth, ID3D12Resource *directionalShadow,
                       ID3D12Resource *reflectionDepth)
    : m_device(device)
{

    static_assert(sizeof(Constants) == 448);
    CreatePipeline();
    CreateConstantBuffers();
    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.NumDescriptors = 4;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    CheckAtmosphere(m_device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&m_heap)), "Create atmosphere descriptor heap");
    RebindResources(depth, directionalShadow, reflectionDepth);
}

// Map したまま破棄しない。定数バッファは寿命の終わりで必ず Unmap する。
Atmosphere::~Atmosphere()
{
    for (UINT frame = 0; frame < FrameCount; ++frame)
        if (m_constants[frame] && m_mapped[frame])
            m_constants[frame]->Unmap(0, nullptr);
}


// 入力は定数1つと SRV 2枚（深度・影）だけ。増やすほど結び直しの手間が増えるので絞る。
void Atmosphere::CreatePipeline()
{
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    range.NumDescriptors = 2;
    D3D12_ROOT_PARAMETER parameters[2]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
    parameters[0].Descriptor.ShaderRegister = 0;
    parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[1].DescriptorTable = {1, &range};
    parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    // 影は比較サンプラ。範囲外は白＝影なしにして、画面端が不自然に暗くならないようにする。
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_BORDER;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL;
    sampler.BorderColor = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC signature{};
    signature.NumParameters = 2;
    signature.pParameters = parameters;
    signature.NumStaticSamplers = 1;
    signature.pStaticSamplers = &sampler;
    ComPtr<ID3DBlob> serialized, errors;
    CheckAtmosphere(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors),
                    "Serialize atmosphere root signature");
    CheckAtmosphere(m_device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                                  IID_PPV_ARGS(&m_signature)),
                    "Create atmosphere root signature");
    const auto path = AtmosphereShaderPath();
    // コンパイル失敗はシェーダのエラー文をそのまま出す。直す場所がすぐ分かる方がいい。
    const auto compile = [&](const char *entry, const char *profile, ComPtr<ID3DBlob> &shader) {
        const HRESULT result = LoadPlaybackShader(path.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry,
                                                  profile, D3DCOMPILE_ENABLE_STRICTNESS, 0, &shader, &errors);
        if (FAILED(result))
            throw std::runtime_error(errors ? static_cast<const char *>(errors->GetBufferPointer()) : entry);
    };
    ComPtr<ID3DBlob> vertex, pixel;
    compile("VSFullScreen", "vs_5_0", vertex);
    compile("SkyFogPS", "ps_5_0", pixel);
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
    pipeline.pRootSignature = m_signature.Get();
    pipeline.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
    pipeline.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
    // 空と霧は上書きではなく重ねる。Src=1 / Dest=1-alpha で、既にある絵に空気を足す。
    auto &blend = pipeline.BlendState.RenderTarget[0];
    blend.BlendEnable = TRUE;
    blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pipeline.SampleMask = UINT_MAX;
    pipeline.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pipeline.RasterizerState.DepthClipEnable = TRUE;
    pipeline.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pipeline.NumRenderTargets = 1;
    pipeline.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
    pipeline.SampleDesc.Count = 1;
    CheckAtmosphere(m_device->CreateGraphicsPipelineState(&pipeline, IID_PPV_ARGS(&m_skyFog)),
                    "Create sky and fog pipeline");
}


// 定数はフレーム分＋視点2つ分を1本に持つ。反射側でも同じ空を使いたいため。
void Atmosphere::CreateConstantBuffers()
{
    D3D12_HEAP_PROPERTIES properties{};
    properties.Type = D3D12_HEAP_TYPE_UPLOAD;
    properties.CreationNodeMask = properties.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC description{};
    description.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;

    description.Width = 2 * ViewConstantStride;
    description.Height = description.DepthOrArraySize = description.MipLevels = 1;
    description.SampleDesc.Count = 1;
    description.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    for (UINT frame = 0; frame < FrameCount; ++frame)
    {
        CheckAtmosphere(m_device->CreateCommittedResource(&properties, D3D12_HEAP_FLAG_NONE, &description,
                                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                          IID_PPV_ARGS(&m_constants[frame])),
                        "Create atmosphere constants");
        const D3D12_RANGE noRead{0, 0};
        CheckAtmosphere(m_constants[frame]->Map(0, &noRead, &m_mapped[frame]), "Map atmosphere constants");
    }
}


// 深度や影が差し替わったら SRV を張り替える。古い深度を指したままだと霧の距離が嘘になる。
// 前提: depthは必須でnullなら例外。GPUが古い深度や影を読んでいる最中に張り替えない
// （差し替え側で完了を待つ）。SRVは資源を所有しない。
void Atmosphere::RebindResources(ID3D12Resource *depth, ID3D12Resource *directionalShadow,
                                 ID3D12Resource *reflectionDepth)
{
    if (!depth)
        throw std::runtime_error("Atmosphere needs the current scene depth.");

    const auto depthDescription = depth->GetDesc();
    m_width = static_cast<UINT>(depthDescription.Width);
    m_height = depthDescription.Height;
    m_hasDirectionalShadow = directionalShadow != nullptr;
    // 視点ごとに深度＋影の組を持つ。反射側は反射用の深度があればそちらを使う。
    for (UINT view = 0; view < 2; ++view)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R32_FLOAT;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        auto handle = m_heap->GetCPUDescriptorHandleForHeapStart();
        handle.ptr += view * 2 * m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        m_device->CreateShaderResourceView(view == 1 && reflectionDepth ? reflectionDepth : depth, &srv, handle);
        handle.ptr += m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        srv.Texture2DArray.MipLevels = 1;
        srv.Texture2DArray.ArraySize = 3;
        m_device->CreateShaderResourceView(directionalShadow, &srv, handle);
    }
}


// サイズ変更は結び直しだけ。パイプラインまで作り直す必要はない。
void Atmosphere::Resize(UINT width, UINT height, ID3D12Resource *depth, ID3D12Resource *directionalShadow,
                        ID3D12Resource *reflectionDepth)
{

    RebindResources(depth, directionalShadow, reflectionDepth);
    m_width = std::max(1u, width);
    m_height = std::max(1u, height);
}


// 空も霧も切れているフレームは何も積まない。無駄な全画面パスを回さないため。
// 前提: commandsとhdrRtvは借り物。frameIndexとviewIndexが枠の範囲外なら例外。
// 定数はその枠へ直接書くので、枠をGPUが読み終わってから呼ぶ。
void Atmosphere::Render(ID3D12GraphicsCommandList *commands, D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv,
                        const AtmosphereFrame &frame, const D3D12_RECT *reflectionRect)
{
    if (!frame.skyEnabled && !frame.fogEnabled)
        return;
    if (frame.frameIndex >= FrameCount)
        throw std::runtime_error("Atmosphere frame index is outside its constant buffers.");
    if (frame.viewIndex >= 2)
        throw std::runtime_error("Atmosphere view index is outside its two view slots.");
    // ここから定数を詰める。行列は転置して HLSL の並びに合わせる。
    Constants constants{};
    XMStoreFloat4x4(&constants.inverseViewProjection, XMMatrixTranspose(XMLoadFloat4x4(&frame.inverseViewProjection)));
    for (UINT cascade = 0; cascade < 3; ++cascade)
        XMStoreFloat4x4(&constants.directionalViewProjection[cascade],
                        XMMatrixTranspose(XMLoadFloat4x4(&frame.directionalViewProjection[cascade])));
    constants.cameraPositionTime =
        XMFLOAT4(frame.cameraPosition.x, frame.cameraPosition.y, frame.cameraPosition.z, frame.elapsed);
    constants.cameraForwardFar =
        XMFLOAT4(frame.cameraForward.x, frame.cameraForward.y, frame.cameraForward.z, frame.farClip);
    // 光の向きがゼロだと正規化で壊れる。その場合は真下向きに逃がす。
    XMVECTOR lightDirection = XMLoadFloat3(&frame.lightDirection);
    if (XMVectorGetX(XMVector3LengthSq(lightDirection)) < 0.000001f)
        lightDirection = XMVectorSet(0, -1, 0, 0);
    XMFLOAT3 normalizedDirection{};
    XMStoreFloat3(&normalizedDirection, XMVector3Normalize(lightDirection));
    constants.lightDirectionIntensity = XMFLOAT4(normalizedDirection.x, normalizedDirection.y, normalizedDirection.z,
                                                 std::max(0.0f, frame.lightIntensity));
    constants.lightColor = XMFLOAT4(frame.lightColor.x, frame.lightColor.y, frame.lightColor.z, 0);
    constants.skyZenith = XMFLOAT4(frame.skyZenith.x, frame.skyZenith.y, frame.skyZenith.z, frame.highCloudCoverage);
    constants.skyHorizon = XMFLOAT4(frame.skyHorizon.x, frame.skyHorizon.y, frame.skyHorizon.z, 0);
    constants.fogColorDensity =
        XMFLOAT4(frame.fogColor.x, frame.fogColor.y, frame.fogColor.z, std::clamp(frame.fogDensity, 0.0f, 0.2f));

    // 霧の設定はここで範囲に収める。極端な値が来ても画面が真っ白にならないように。
    const float fogHeightFalloff = std::max(0.0f, frame.fogHeightFalloff);
    const float fogNear = std::max(0.0001f, frame.nearClip);
    const float fogFar = std::clamp(frame.farClip, 1.0f, 100.0f);
    const float fogSteps = static_cast<float>(FogSteps(frame.quality));
    constants.fogSettings = XMFLOAT4(fogHeightFalloff, fogNear, fogFar, fogSteps);
    constants.wind = XMFLOAT4(frame.wind.x, frame.wind.y, frame.wind.z, frame.viewIndex == 1 ? 1.0f : 0.0f);
    constants.cascadeFar = XMFLOAT4(frame.cascadeFar[0], frame.cascadeFar[1], frame.cascadeFar[2], 0);
    // 影が無い／切れているときはシェーダ側にも分かるよう 0 を渡す。
    constants.shadowSettings =
        XMFLOAT4(1.0f / std::max(1u, frame.shadowMapResolution),
                 frame.shadowsEnabled && m_hasDirectionalShadow ? 1.0f : 0.0f, 0.0004f, frame.fogEnabled ? 1.0f : 0.0f);
    const UINT width = frame.width > 1 ? frame.width : m_width;
    const UINT height = frame.height > 1 ? frame.height : m_height;
    constants.viewport =
        XMFLOAT4(static_cast<float>(width), static_cast<float>(height), frame.skyEnabled ? 1.0f : 0.0f,
                 frame.reflectionHeight);

    // 視点ごとの定数位置へ書いて、そのまま描画に使う。
    const UINT offset = frame.viewIndex * ViewConstantStride;
    std::memcpy(static_cast<std::byte *>(m_mapped[frame.frameIndex]) + offset, &constants, sizeof(constants));
    commands->SetGraphicsRootSignature(m_signature.Get());
    ID3D12DescriptorHeap *heaps[]{m_heap.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    commands->SetGraphicsRootConstantBufferView(0, m_constants[frame.frameIndex]->GetGPUVirtualAddress() + offset);
    auto table = m_heap->GetGPUDescriptorHandleForHeapStart();
    const auto descriptorStride = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const UINT firstViewDescriptor = frame.viewIndex * 2;
    table.ptr += static_cast<UINT64>(firstViewDescriptor) * descriptorStride;
    commands->SetGraphicsRootDescriptorTable(1, table);
    commands->SetPipelineState(m_skyFog.Get());
    commands->OMSetRenderTargets(1, &hdrRtv, FALSE, nullptr);
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    commands->RSSetViewports(1, &viewport);

    // 反射描画では描く範囲を絞る。全画面を塗ると反射先の外まで空がはみ出す。
    commands->RSSetScissorRects(1, reflectionRect ? reflectionRect : &scissor);
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commands->IASetVertexBuffers(0, 0, nullptr);
    commands->IASetIndexBuffer(nullptr);
    // 頂点バッファなしの全画面三角形1枚。空と霧にジオメトリは要らない。
    commands->DrawInstanced(3, 1, 0, 0);
}

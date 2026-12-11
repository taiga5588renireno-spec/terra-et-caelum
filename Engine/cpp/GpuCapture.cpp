// ============================================================
// ファイル: GpuCapture.cpp
// PIXの区間名付けと、RenderDocキャプチャの開始・終了。重い所を後で開いて見る入口。
// RenderDoc経由で起動していないと、キャプチャは例外で止める。
// ============================================================
#include "GpuCapture.h"
#include "../ThirdParty/RenderDoc/renderdoc_app.h"
#include <cstdint>
#include <pix3.h>
#include <stdexcept>
#include <vector>

namespace
{
// 読み込み済みのrenderdoc.dllからAPIを引く。戻り値の所有はRenderDoc側で、解放しない。
// RenderDoc経由で起動していない・APIが取れない場合は例外。
RENDERDOC_API_1_6_0 *CaptureApi()
{

    const HMODULE module = GetModuleHandleW(L"renderdoc.dll");
    if (!module)
        throw std::runtime_error("GPU capture requires launch through renderdoccmd or RenderDoc.");
    const auto getApi = reinterpret_cast<pRENDERDOC_GetAPI>(GetProcAddress(module, "RENDERDOC_GetAPI"));
    RENDERDOC_API_1_6_0 *api = nullptr;
    if (!getApi || !getApi(eRENDERDOC_API_Version_1_6_0, reinterpret_cast<void **>(&api)))
        throw std::runtime_error("RenderDoc capture API 1.6 is unavailable.");
    return api;
}
}  

// 区間の開始と終了をスコープの寿命に合わせる。commandsは借り物で、
// スコープを抜けるまでコマンドリストが生きている前提。labelは開始時点で渡す。
GpuEventScope::GpuEventScope(ID3D12GraphicsCommandList *commands, const char *label) : m_commands(commands)
{

    PIXBeginEvent(commands, PIX_COLOR(80, 130, 180), "%s", label);
}
GpuEventScope::~GpuEventScope()
{

    PIXEndEvent(m_commands);
}

// キャプチャを開始する。pathTemplateが空なら例外。親フォルダは無ければ作る。
// 開始できたかその場で確かめ、できていなければ例外。EndGpuCaptureと対で呼ぶ。
void BeginGpuCapture(HWND window, const std::filesystem::path &pathTemplate)
{
    if (pathTemplate.empty())
        throw std::runtime_error("GPU capture path is empty.");
    if (pathTemplate.has_parent_path())
        std::filesystem::create_directories(pathTemplate.parent_path());

    const auto utf8 = pathTemplate.u8string();
    auto *api = CaptureApi();
    api->SetCaptureFilePathTemplate(reinterpret_cast<const char *>(utf8.c_str()));
    api->SetCaptureTitle("FRAGMENTS - DirectX 12 production inspection");
    api->StartFrameCapture(nullptr, window);
    if (!api->IsFrameCapturing())
        throw std::runtime_error("RenderDoc did not start capturing.");
}

// キャプチャを終え、最新ファイルのパスを返す。ファイルの存在まで確かめてから返す。
// Beginしていない・成果物が無い場合は例外。
std::filesystem::path EndGpuCapture(HWND window)
{
    auto *api = CaptureApi();
    if (!api->EndFrameCapture(nullptr, window))
        throw std::runtime_error("RenderDoc did not finish the GPU capture.");
    const auto count = api->GetNumCaptures();
    if (!count)
        throw std::runtime_error("RenderDoc produced no capture.");

    const auto captureIndex = count - 1;
    std::uint32_t length = 0;
    if (!api->GetCapture(captureIndex, nullptr, &length, nullptr) || !length)
        throw std::runtime_error("Could not read capture path.");
    std::vector<char> filename(static_cast<std::size_t>(length) + 1);
    if (!api->GetCapture(captureIndex, filename.data(), &length, nullptr))
        throw std::runtime_error("Could not read completed capture.");
    const std::string name(filename.data());
    const std::filesystem::path path(std::u8string(name.begin(), name.end()));
    if (!std::filesystem::exists(path))
        throw std::runtime_error("Completed GPU capture file is missing.");
    return path;
}

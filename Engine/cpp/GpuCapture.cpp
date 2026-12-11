#include "GpuCapture.h"
#include "../ThirdParty/RenderDoc/renderdoc_app.h"
#include <cstdint>
#include <pix3.h>
#include <stdexcept>
#include <vector>

namespace
{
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

GpuEventScope::GpuEventScope(ID3D12GraphicsCommandList *commands, const char *label) : m_commands(commands)
{

    PIXBeginEvent(commands, PIX_COLOR(80, 130, 180), "%s", label);
}
GpuEventScope::~GpuEventScope()
{

    PIXEndEvent(m_commands);
}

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

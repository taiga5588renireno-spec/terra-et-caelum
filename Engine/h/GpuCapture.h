#pragma once
#include <Windows.h>
#include <d3d12.h>
#include <filesystem>

class GpuEventScope final
{
  public:
    GpuEventScope(ID3D12GraphicsCommandList *commands, const char *label);
    ~GpuEventScope();
    GpuEventScope(const GpuEventScope &) = delete;
    GpuEventScope &operator=(const GpuEventScope &) = delete;

  private:
    ID3D12GraphicsCommandList *m_commands;
};



void BeginGpuCapture(HWND window, const std::filesystem::path &pathTemplate);
std::filesystem::path EndGpuCapture(HWND window);

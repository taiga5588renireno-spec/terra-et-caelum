// ============================================================
// ファイル: GpuCapture.h
// PIXなどで1フレームを掴むための入口と、コマンド列への目印付け。
// 普段の描画には影響させず、調べたい時だけ使う。
// ============================================================
#pragma once
#include <Windows.h>
#include <d3d12.h>
#include <filesystem>

// コマンド列に目印の開始／終了を積むRAII。commandsは借り物で所有しない。
// スコープを抜けると自動で閉じる。commandsが生きている間に必ず壊すこと。
class GpuEventScope final
{
  public:
    // labelはキャプチャ画面で見る名前。生成時に開始、破棄時に終了を積む。
    GpuEventScope(ID3D12GraphicsCommandList *commands, const char *label);
    ~GpuEventScope();
    GpuEventScope(const GpuEventScope &) = delete;
    GpuEventScope &operator=(const GpuEventScope &) = delete;

  private:
    ID3D12GraphicsCommandList *m_commands;
};



// windowを対象にキャプチャ開始を要求する。pathTemplateは保存先の雛形。
// 対応ツールが無い環境では何も起きない前提で、描画は続行する。
void BeginGpuCapture(HWND window, const std::filesystem::path &pathTemplate);
// キャプチャを終え、保存されたファイルのパスを返す。取れなければ空パス。
std::filesystem::path EndGpuCapture(HWND window);

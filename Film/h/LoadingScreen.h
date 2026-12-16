#pragma once
#include <Windows.h>
#include <thread>

namespace LoadingScreen
{
    // 読み込みの進み具合は、実際に終わった仕事を基準に切り替える。
    enum class Stage { Graphics, Audio, FirstFrame };
    void Show(std::stop_token stop, HINSTANCE instance);
    void SetStage(Stage stage);
    bool Cancelled();
}

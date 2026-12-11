// 一時停止中の自由カメラ入力。再生に戻れば元のカメラへ帰るので、映像の流れは壊さない。

#include "AppShared.h"

#include <Windows.h>

#include <algorithm>
#include <array>

namespace App
{
	// 一時停止中だけ自由カメラで見回せる。再生に戻るときは元のカメラへ帰すので、映像の流れを壊さない。
	void ReleaseCameraInput(HWND window)
	{

		g_cameraKeys.fill(false);
		if (g_cameraDragging && GetCapture() == window) ReleaseCapture();
		g_cameraDragging = false;
	}

	void UpdateCameraMode(HWND window)
	{
		ReleaseCameraInput(window);
		const auto frame = g_sequence.CurrentFrame();

		const bool insideFilm = frame.stage >= CinematicStage::Ice && frame.stage < CinematicStage::End;
		g_freeCameraActive = !frame.playing && insideFilm;
		if (g_freeCameraActive) g_freeCamera.Anchor(frame.camera);
	}

	bool SetCameraKey(WPARAM key, bool pressed)
	{

		constexpr std::array<WPARAM, CameraFast + 1> keys{'A', 'D', 'Q', 'E', 'S', 'W', VK_SHIFT};
		const auto found = std::find(keys.begin(), keys.end(), key);
		if (found == keys.end()) return false;
		g_cameraKeys[found - keys.begin()] = pressed;
		return true;
	}

	const CameraState* UpdateInspectionCamera(float seconds)
	{
		if (!g_freeCameraActive) return nullptr;
		const auto axis = [](CameraKey positive, CameraKey negative)
		{
			return static_cast<float>(g_cameraKeys[positive]) - static_cast<float>(g_cameraKeys[negative]);
		};

		const float strafe = axis(CameraRight, CameraLeft);
		const float rise = axis(CameraUp, CameraDown);
		const float advance = axis(CameraForward, CameraBack);
		g_freeCamera.Move(strafe, rise, advance, seconds, g_cameraKeys[CameraFast]);
		return &g_freeCamera.State();
	}

}

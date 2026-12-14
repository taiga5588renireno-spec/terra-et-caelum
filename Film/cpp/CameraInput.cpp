// 一時停止中の操作だけを自由カメラに渡す。本編のカメラ位置は変更しない。
#include "AppShared.h"

#include <Windows.h>

#include <algorithm>
#include <array>

namespace App
{
	// 別のウィンドウでキーを離すと、この画面には通知が来ない。切り替え時に入力を消しておく。
	void ReleaseCameraInput(HWND window)
	{

		g_cameraKeys.fill(false);
		if (g_cameraDragging && GetCapture() == window) ReleaseCapture();
		g_cameraDragging = false;
	}

	// 今の再生状態から、自由カメラを使ってよいかを決め直す。
	// 一時停止した瞬間の位置と向きから操作を始める。タイトルと終了画面では使わない。
	void UpdateCameraMode(HWND window)
	{
		ReleaseCameraInput(window);
		const auto frame = g_sequence.CurrentFrame();

		const bool insideFilm = frame.stage >= CinematicStage::Ice && frame.stage < CinematicStage::End;
		g_freeCameraActive = !frame.playing && insideFilm;
		if (g_freeCameraActive) g_freeCamera.Anchor(frame.camera);
	}

	// 移動キーの押下を記録する。対象外のキーならfalseを返し、呼び側の通常処理へ回す。
	// 所有権: 状態はApp共有の配列に持つ。フォーカス喪失時はReleaseCameraInputで全部落とす前提。
	bool SetCameraKey(WPARAM key, bool pressed)
	{

		constexpr std::array<WPARAM, CameraFast + 1> keys{'A', 'D', 'Q', 'E', 'S', 'W', VK_SHIFT};
		const auto found = std::find(keys.begin(), keys.end(), key);
		if (found == keys.end()) return false;
		g_cameraKeys[found - keys.begin()] = pressed;
		return true;
	}

	// 押されているキー分だけ自由カメラを進め、その状態を返す。無効ならnullptrで通常カメラを使う。
	// 仕様: secondsは前フレームからの経過時間。
	// 所有権: 戻り値はApp共有の自由カメラ内部への借り物。次の更新やモード切替までだけ有効で、保持しない。
	const CameraState* UpdateInspectionCamera(float seconds)
	{
		if (!g_freeCameraActive) return nullptr;
		// 右だけなら1、左だけなら−1。左右を同時に押すと差が0になり、横には動かない。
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

// ============================================================
// ファイル: CameraInput.cpp
// 一時停止中の自由カメラ入力。止めた画を見回すためのもので、再生に戻れば元のカメラへ帰る。
// 映像の流れそのものは壊さない。
// ============================================================

// 一時停止中の自由カメラ入力。再生に戻れば元のカメラへ帰るので、映像の流れは壊さない。

#include "AppShared.h"

#include <Windows.h>

#include <algorithm>
#include <array>

namespace App
{
	// ---- 自由カメラの入口 ----
	// 仕様: 押したままのキーとマウスの掴みを全部離す。
	// 所有権: windowは本窓の借り物。キャプチャを持っているときだけ返す。
	// 呼ぶ場面: フォーカスを失ったとき、モードが切り替わるとき。押しっぱなしを残さないため。
	// 一時停止中だけ自由カメラで見回せる。再生に戻るときは元のカメラへ帰すので、映像の流れを壊さない。
	void ReleaseCameraInput(HWND window)
	{

		g_cameraKeys.fill(false);
		if (g_cameraDragging && GetCapture() == window) ReleaseCapture();
		g_cameraDragging = false;
	}

	// 今の再生状態から、自由カメラを使ってよいかを決め直す。
	// 仕様: 本編の場面で一時停止中だけ有効。有効化の瞬間に今のカメラ位置へ錨を下ろす。
	// 前提: 場面や再生状態が変わるたびに呼ぶ。呼ばないと古い判定が残る。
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

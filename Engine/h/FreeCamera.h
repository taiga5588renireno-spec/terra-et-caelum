// ============================================================
// ファイル: FreeCamera.h
// 映像のカメラを外れて、自分の手で景色を見回すためのカメラ。
// 本編のカメラワークは汚さず、確認用に別で持つ。
// ============================================================
#pragma once

#include "Timeline.h"

// 確認用の自由カメラ。状態は値で持ち、GPU資源は持たない。
class FreeCamera final
{
public:
	// 映像カメラの姿勢から引き継いで始める。飛ばずにその場から見回せるため。
	void Anchor(const CameraState& camera);
	// dx／dyはマウス移動量。向き（yaw／pitch）を更新する。
	void Look(float dx, float dy);
	// right／up／forwardは入力方向、secondsは経過時間、fastで高速移動。
	void Move(float right, float up, float forward, float seconds, bool fast);

	// 現在の姿勢への参照。このオブジェクトが生きている間だけ有効。
	const CameraState& State() const { return m_camera; }

private:
	CameraState m_camera{};
	float m_yaw = 0.0f;
	float m_pitch = 0.0f;
};

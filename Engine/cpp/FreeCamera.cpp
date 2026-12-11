// ============================================================
// ファイル: FreeCamera.cpp
// 再生カメラから引き継いで、手で見回せるカメラ。映像のカメラ自体は書き換えない。
// 位置と向きだけを持ち、描画側が毎フレーム読む。
// ============================================================
#include "FreeCamera.h"

#include <DirectXMath.h>
#include <algorithm>
#include <cmath>


// 再生カメラの写しを受け取り、向きをyawとpitchへ逆算する。操作を始める前に1回呼ぶ。
// 呼ばないと既定の位置・向きから始まる。回転は正規化してから使う。
void FreeCamera::Anchor(const CameraState& camera)
{

	m_camera = camera;
	const auto rotation = DirectX::XMVectorSet(
		camera.rotation[0], camera.rotation[1], camera.rotation[2], camera.rotation[3]);
	const auto forward = DirectX::XMMatrixRotationQuaternion(DirectX::XMQuaternionNormalize(rotation)).r[2];
	m_yaw = std::atan2(DirectX::XMVectorGetX(forward), DirectX::XMVectorGetZ(forward));
	m_pitch = std::asin(std::clamp(DirectX::XMVectorGetY(forward), -1.0f, 1.0f));
}


// マウスの移動量（ピクセル）で見回す。pitchは真上・真下の手前で止め、yawは一周で巻き戻す。
// ロールは持たない。結果はm_camera.rotationへ書き戻す。
void FreeCamera::Look(float dx, float dy)
{
	if (dx == 0.0f && dy == 0.0f) return;

	constexpr float radiansPerPixel = 0.003f;
	constexpr float pitchLimit = DirectX::XM_PIDIV2 - 0.02f;
	const float nextYaw = m_yaw + dx * radiansPerPixel;
	const float nextPitch = m_pitch - dy * radiansPerPixel;
	m_yaw = std::remainder(nextYaw, DirectX::XM_2PI);
	m_pitch = std::clamp(nextPitch, -pitchLimit, pitchLimit);
	DirectX::XMFLOAT4 rotation{};
	DirectX::XMStoreFloat4(&rotation, DirectX::XMQuaternionRotationRollPitchYaw(-m_pitch, m_yaw, 0.0f));
	m_camera.rotation = {rotation.x, rotation.y, rotation.z, rotation.w};
}


// 入力方向へseconds分だけ進む。fastで速度が変わる。
// 入力の長さで割るので斜めでも速くならない。secondsに上限を付けて、引っかかり時の跳びを防ぐ。
// 前後はyaw基準、upは世界の上方向。
void FreeCamera::Move(float right, float up, float forward, float seconds, bool fast)
{

	const float inputLength = std::sqrt(right * right + up * up + forward * forward);
	if (inputLength == 0.0f) return;
	const float speed = fast ? 12.0f : 3.0f;

	const float frameSeconds = std::clamp(seconds, 0.0f, 0.05f);
	const float distance = speed * frameSeconds / std::max(1.0f, inputLength);
	const float sinYaw = std::sin(m_yaw);
	const float cosYaw = std::cos(m_yaw);
	const float worldX = right * cosYaw + forward * sinYaw;
	const float worldZ = forward * cosYaw - right * sinYaw;
	m_camera.position[0] += worldX * distance;
	m_camera.position[1] += up * distance;
	m_camera.position[2] += worldZ * distance;
}

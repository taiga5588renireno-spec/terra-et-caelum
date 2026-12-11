#include "FreeCamera.h"

#include <DirectXMath.h>
#include <algorithm>
#include <cmath>


void FreeCamera::Anchor(const CameraState& camera)
{

	m_camera = camera;
	const auto rotation = DirectX::XMVectorSet(
		camera.rotation[0], camera.rotation[1], camera.rotation[2], camera.rotation[3]);
	const auto forward = DirectX::XMMatrixRotationQuaternion(DirectX::XMQuaternionNormalize(rotation)).r[2];
	m_yaw = std::atan2(DirectX::XMVectorGetX(forward), DirectX::XMVectorGetZ(forward));
	m_pitch = std::asin(std::clamp(DirectX::XMVectorGetY(forward), -1.0f, 1.0f));
}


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

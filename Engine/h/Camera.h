#pragma once

#include "Timeline.h"

#include <DirectXMath.h>

class Camera final
{
public:
	void SetState(const CameraState& state)
	{

		m_state = state;
	}

	DirectX::XMMATRIX ViewMatrix() const
	{
		const DirectX::XMVECTOR rotation = DirectX::XMQuaternionNormalize(DirectX::XMVectorSet(
			m_state.rotation[0], m_state.rotation[1], m_state.rotation[2], m_state.rotation[3]));

		const auto orientation = DirectX::XMMatrixRotationQuaternion(rotation);
		const auto translation = DirectX::XMMatrixTranslation(m_state.position[0], m_state.position[1], m_state.position[2]);
		const auto cameraWorld = orientation * translation;
		return DirectX::XMMatrixInverse(nullptr, cameraWorld);
	}

	DirectX::XMMATRIX ProjectionMatrix(float aspectRatio) const
	{

		const float fovRadians = DirectX::XMConvertToRadians(m_state.fovDegrees);
		return DirectX::XMMatrixPerspectiveFovLH(fovRadians, aspectRatio, 0.1f, 100.0f);
	}

private:
	CameraState m_state{{0.0f, 0.0f, -4.8f}, {0.0f, 0.0f, 0.0f, 1.0f}, 48.0f, 4.8f, 2.8f};
};

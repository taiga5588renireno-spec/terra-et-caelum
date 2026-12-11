#pragma once

#include "Timeline.h"

class FreeCamera final
{
public:
	void Anchor(const CameraState& camera);
	void Look(float dx, float dy);
	void Move(float right, float up, float forward, float seconds, bool fast);

	const CameraState& State() const { return m_camera; }

private:
	CameraState m_camera{};
	float m_yaw = 0.0f;
	float m_pitch = 0.0f;
};

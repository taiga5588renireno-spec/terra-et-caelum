// ============================================================
// ファイル: Camera.h
// タイムラインが決めたカメラ状態を、描画用のビュー／射影行列に変える。
// 動きの演出は持たない。今の姿勢をそのまま行列にするだけ。
// ============================================================
#pragma once

#include "Timeline.h"

#include <DirectXMath.h>

// CameraStateを値で保持するだけ。GPU資源は持たない。
class Camera final
{
public:
	// 今の姿勢を差し替える。描画前に毎フレーム呼ぶ想定。
	void SetState(const CameraState& state)
	{

		m_state = state;
	}

	// 位置と回転（クォータニオン）からビュー行列を返す。回転は内部で正規化する。
	DirectX::XMMATRIX ViewMatrix() const
	{
		const DirectX::XMVECTOR rotation = DirectX::XMQuaternionNormalize(DirectX::XMVectorSet(
			m_state.rotation[0], m_state.rotation[1], m_state.rotation[2], m_state.rotation[3]));

		const auto orientation = DirectX::XMMatrixRotationQuaternion(rotation);
		const auto translation = DirectX::XMMatrixTranslation(m_state.position[0], m_state.position[1], m_state.position[2]);
		const auto cameraWorld = orientation * translation;
		return DirectX::XMMatrixInverse(nullptr, cameraWorld);
	}

	// aspectRatioは幅÷高さ。近平面0.1・遠平面100で、FOVは状態側の値を使う。
	DirectX::XMMATRIX ProjectionMatrix(float aspectRatio) const
	{

		const float fovRadians = DirectX::XMConvertToRadians(m_state.fovDegrees);
		return DirectX::XMMatrixPerspectiveFovLH(fovRadians, aspectRatio, 0.1f, 100.0f);
	}

private:
	CameraState m_state{{0.0f, 0.0f, -4.8f}, {0.0f, 0.0f, 0.0f, 1.0f}, 48.0f, 4.8f, 2.8f};
};

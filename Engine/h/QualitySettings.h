// ============================================================
// ファイル: QualitySettings.h
// 画質プリセットの定義。重さと見た目のトレードオフを1か所で決める。
// 各担当はここを見て自分の解像度や個数を決める。
// ============================================================
#pragma once

#include <cstdint>

// 画質の段階。Previewは確認用に軽く、Cinematicは見た目優先で重い。
enum class QualityPreset
{
	Preview,
	High,
	Cinematic
};

// 影マップの解像度。方向光用と点光源用で分ける。
struct ShadowQuality
{
	std::uint32_t mapResolution;
	std::uint32_t pointResolution;
};

// プリセットから影解像度を返す。上げるほど影は滑らかだが、描画もメモリも重い。
constexpr ShadowQuality GetShadowQuality(QualityPreset preset)
{

	switch (preset)
	{
	case QualityPreset::High: return {2048, 1024};
	case QualityPreset::Cinematic: return {4096, 2048};
	default: return {1024, 512};
	}
}

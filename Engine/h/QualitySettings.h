#pragma once

#include <cstdint>

enum class QualityPreset
{
	Preview,
	High,
	Cinematic
};

struct ShadowQuality
{
	std::uint32_t mapResolution;
	std::uint32_t pointResolution;
};

constexpr ShadowQuality GetShadowQuality(QualityPreset preset)
{

	switch (preset)
	{
	case QualityPreset::High: return {2048, 1024};
	case QualityPreset::Cinematic: return {4096, 2048};
	default: return {1024, 512};
	}
}

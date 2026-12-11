#pragma once

#include "GpuProfiler.h"
#include "QualitySettings.h"

#include <condition_variable>
#include <exception>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

struct AudioDiagnostics;
struct RenderProfileDevice;
struct RenderSceneStats;

namespace DiagnosticReport
{
	struct ProfileOptions
	{
		std::filesystem::path csvPath;
		float sequenceTime = 22.0f;
		unsigned warmupFrames = 60;
		unsigned measuredFrames = 300;
		bool vsync = false;
		bool livePlayback = false;
		bool fullFilm = false;
		bool hiddenFullFilm = false;
		bool includesTitle = false;
		bool playbackSchedulingActive = false;
		UINT displayRefreshHz = 0;
	};

	std::string JsonString(const std::string& text);
	std::string CsvString(const std::string& text);
	const char* QualityName(QualityPreset quality);
	class ProfileProgress final
	{
	public:
		enum class Phase { Warmup, Measuring };

		explicit ProfileProgress(const ProfileOptions& options);
		~ProfileProgress();
		void Publish(Phase phase, unsigned completed, unsigned total);
		void Complete(unsigned measuredFrames);

	private:
		struct Update
		{
			Phase phase;
			unsigned completed;
			unsigned total;
		};

		void Write(const char* phase, unsigned completed, unsigned total) const;
		void Run();
		void Stop();

		std::filesystem::path m_path;
		std::mutex m_mutex;
		std::condition_variable m_changed;
		std::optional<Update> m_pending;
		std::exception_ptr m_writeError;
		bool m_stopping = false;
		std::thread m_worker;
	};
	void WriteProfileReport(const ProfileOptions& options, QualityPreset quality,
		const RenderProfileDevice& device, const std::vector<GpuProfiler::Result>& samples,
		const AudioDiagnostics& audio,
		bool shadows, bool bloom, bool dof, bool motion, bool reflection, bool particles,
		bool fog, bool ibl, bool ao, bool water, bool refraction, bool iceTrail, bool transition,
		bool assetDemo, bool shadowDemo, bool postDemo, bool debugGBuffer, UINT waterView, UINT lightMask,
		bool treeLod, bool treeShadowLod, float waterClockOverride, float waterFlowSpeed,
		bool sceneCulling, bool frontToBack, bool farTreeLod, bool shadowReceiverCulling, const RenderSceneStats& sceneStats);
}

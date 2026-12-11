#pragma once

#include "CinematicSequence.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

struct AudioDiagnostics
{
	bool available = false;
	bool muted = false;
	bool playing = false;
	float sequenceSeconds = 0.0f;
	float bgmSeconds = 0.0f;
	float bgmDuration = 0.0f;
	unsigned resynchronizations = 0;
	unsigned activeOneShots = 0;
	float bgmVolume = 0.0f;  
	float iceSeconds = 0.0f;  
	float iceDuration = 0.0f;
	float iceVolume = 0.0f;  
	float riverSeconds = 0.0f;  
	float riverDuration = 0.0f;
	float riverVolume = 0.0f;  
	float riverPhaseSeconds = 0.0f;  
	float rainVolume = 0.0f;  
	float rainPhaseSeconds = 0.0f;  
};

class AudioSystem final
{
public:

	static constexpr float MasterGain = 0.65f * 0.85f;
	explicit AudioSystem(const std::filesystem::path& audioFolder,
		const std::filesystem::path& bgmPath = {}, bool muted = false);
	~AudioSystem();
	AudioSystem(const AudioSystem&) = delete;
	AudioSystem& operator=(const AudioSystem&) = delete;
	void Update(const SequenceFrame& frame);
	bool IsAvailable() const;
	const std::string& Status() const;
	AudioDiagnostics Diagnostics() const;


	void ScheduleThunder(std::uint64_t eventId, float lightningTime,
		float distanceMetres, float volume = 1.0f);
	static int RunSelfTest(const std::filesystem::path& audioFolder);

private:
	class Implementation;
	std::unique_ptr<Implementation> m_implementation;
};

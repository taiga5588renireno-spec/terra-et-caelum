#pragma once

#include <filesystem>

class CinematicSequence;
class Renderer;

int RunSequenceSelfTest();
void RunForestPreviewSelfTest(Renderer& renderer, CinematicSequence& sequence,
	const std::filesystem::path& evidence);
void RunWaterFlowSelfTest(Renderer& renderer, CinematicSequence& sequence,
	const std::filesystem::path& evidence, float speed);
void RunCloudSelfTest(Renderer& renderer, CinematicSequence& sequence,
	const std::filesystem::path& evidenceFolder, bool captureSequence);
void RunIceSelfTest(Renderer& renderer, CinematicSequence& sequence,
	const std::filesystem::path& evidenceFolder, bool captureSequence, bool restoreMotion, bool restoreTransition);

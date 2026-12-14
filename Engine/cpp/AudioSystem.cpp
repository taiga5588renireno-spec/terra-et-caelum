// ============================================================
// ファイル: AudioSystem.cpp
// WAVを読み、XAudio2で映像の時刻に合わせて鳴らす。音が出せなくても映像は止めない。
// 曲と環境音は常駐ストリーム、雷だけ単発ボイス。シークやズレは作り直して合わせる。
// ============================================================
#include "AudioSystem.h"
#include "AtmosphericWeather.h"
#include "AudioTrack.h"
#include "IcePerformanceData.h"
#include "LightningEvents.h"

#include <Windows.h>
#include <xaudio2.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <limits>
#include <stdexcept>
#include <thread>
#include <vector>

namespace
{
	using Microsoft::WRL::ComPtr;
	constexpr std::size_t Bgm = 0;
	constexpr std::size_t Ice = 1;
	constexpr std::size_t Wind = 2;
	constexpr std::size_t River = 3;
	constexpr std::size_t Rain = 4;
	constexpr std::size_t Thunder = 5;
	constexpr std::array<const wchar_t*, 6> ClipNames{{
		L"ragtime-piano.wav", L"ice-skates.wav", L"wind.wav", L"river.wav", L"rain.wav", L"thunder.wav"}};

	// 読み込んだWAV1本。samplesが実データを所有する。
	// 再生バッファはsamplesを直接指すので、鳴っている間このclipを消したり差し替えたりしない。
	struct WaveClip
	{
		WAVEFORMATEX format{};
		std::vector<BYTE> samples;
		UINT32 FrameCount() const
		{

			return static_cast<UINT32>(samples.size() / format.nBlockAlign);
		}
		float Duration() const
		{

			return static_cast<float>(FrameCount()) / static_cast<float>(format.nSamplesPerSec);
		}
	};

	std::uint16_t Read16(const BYTE* bytes)
	{

		const unsigned low = bytes[0];
		const unsigned high = static_cast<unsigned>(bytes[1]) << 8;
		return static_cast<std::uint16_t>(low | high);
	}
	std::uint32_t Read32(const BYTE* bytes)
	{

		const auto low = static_cast<std::uint32_t>(Read16(bytes));
		const auto high = static_cast<std::uint32_t>(Read16(bytes + 2)) << 16;
		return low | high;
	}
	bool Tag(const BYTE* bytes, const char* tag)
	{

		return bytes[0] == tag[0] && bytes[1] == tag[1] && bytes[2] == tag[2] && bytes[3] == tag[3];
	}



// ---- WAVの読み込み ----
	// RIFFのチャンクを走査してPCM16（mono/stereo）だけ受け付ける。
	// bytesは借り物で、samplesへコピーして返す。壊れている・未対応なら例外。
	// 呼び出し側で警告に落として無音で続けるか決める。
	WaveClip DecodeWave(const std::vector<BYTE>& bytes)
	{
		if (bytes.size() < 12 || !Tag(bytes.data(), "RIFF") || !Tag(bytes.data() + 8, "WAVE"))
			throw std::runtime_error("Audio requires a RIFF PCM16 WAV file.");

		const std::uint64_t end = static_cast<std::uint64_t>(Read32(bytes.data() + 4)) + 8;
		if (end < 12 || end > bytes.size()) throw std::runtime_error("Truncated WAV container.");
		WaveClip clip;
		bool hasFormat = false;
		bool hasData = false;
		for (std::uint64_t offset = 12; offset + 8 <= end;)
		{
			const BYTE* chunk = bytes.data() + static_cast<std::size_t>(offset);
			const std::uint64_t length = Read32(chunk + 4);
			const std::uint64_t payload = offset + 8;
			if (length > end - payload) throw std::runtime_error("Truncated WAV chunk.");
			const BYTE* data = bytes.data() + static_cast<std::size_t>(payload);
			if (Tag(chunk, "fmt "))
			{
				if (hasFormat || length < 16) throw std::runtime_error("Invalid WAV format chunk.");
				clip.format.wFormatTag = Read16(data);
				clip.format.nChannels = Read16(data + 2);
				clip.format.nSamplesPerSec = Read32(data + 4);
				clip.format.nAvgBytesPerSec = Read32(data + 8);
				clip.format.nBlockAlign = Read16(data + 12);
				clip.format.wBitsPerSample = Read16(data + 14);
				hasFormat = true;
			}
			else if (Tag(chunk, "data"))
			{
				if (hasData || length == 0 || length > XAUDIO2_MAX_BUFFER_BYTES)
					throw std::runtime_error("Invalid WAV audio data chunk.");
				clip.samples.assign(data, data + static_cast<std::size_t>(length));
				hasData = true;
			}

			const std::uint64_t paddingBytes = length % 2;
			offset = payload + length + paddingBytes;
			if (offset > end) throw std::runtime_error("Missing WAV chunk padding.");
		}

		const auto& format = clip.format;
		const bool supportedChannels = format.nChannels == 1 || format.nChannels == 2;
		const bool supportedSampleRate = format.nSamplesPerSec >= 8000 && format.nSamplesPerSec <= 192000;
		const bool pcm16 = format.wFormatTag == WAVE_FORMAT_PCM && format.wBitsPerSample == 16;
		const auto bytesPerSampleFrame = format.nChannels * sizeof(std::int16_t);
		const bool consistentByteRate = format.nBlockAlign == bytesPerSampleFrame &&
			format.nAvgBytesPerSec == format.nSamplesPerSec * format.nBlockAlign;
		const bool completeFrameData = hasFormat && hasData && pcm16 && supportedChannels &&
			supportedSampleRate && consistentByteRate;
		if (!completeFrameData || clip.samples.size() % format.nBlockAlign != 0)
			throw std::runtime_error("Supported audio: PCM16, mono/stereo, 8-192 kHz, complete sample frames.");
		return clip;
	}

	// ファイルを読んでDecodeWaveへ渡す。大き過ぎるファイルは読む前に例外。
	WaveClip LoadWave(const std::filesystem::path& path)
	{
		std::ifstream stream(path, std::ios::binary | std::ios::ate);
		if (!stream) throw std::runtime_error("Audio file is missing: " + path.filename().string());

		const auto length = stream.tellg();
		constexpr std::streamoff maximum = 64 * 1024 * 1024;
		if (length <= 0 || length > maximum) throw std::runtime_error("Audio file exceeds the 64 MB clip limit.");
		std::vector<BYTE> bytes(static_cast<std::size_t>(length));
		stream.seekg(0);
		if (!stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
			throw std::runtime_error("Could not read the complete WAV file.");
		return DecodeWave(bytes);
	}

	// XAudio2側のスレッドから呼ばれる前提。ここではatomicへ書くだけにして、
	// 後始末はUpdate側で行う。所有はImplementation内で、登録を外す前に消さない。
	struct EngineCallback final : IXAudio2EngineCallback
	{
		std::atomic<HRESULT> error{S_OK};
		void STDMETHODCALLTYPE OnProcessingPassStart() override {}
		void STDMETHODCALLTYPE OnProcessingPassEnd() override {}
		void STDMETHODCALLTYPE OnCriticalError(HRESULT result) override
		{

			error.store(result);
		}
	};

	// ボイス1本。sourceは生ポインタだが所有はこちらで、DestroyVoiceで返す。
	// clipは借り物。ボイスが生きている間、clipのsamplesが生きている必要がある。
	// Destroyは何度呼んでもよい。
	struct Voice
	{
		IXAudio2SourceVoice* source = nullptr;
		const WaveClip* clip = nullptr;
		float originSeconds = 0.0f;
		float finalClockSeconds = 0.0f;
		float submittedOffsetSeconds = 0.0f;
		bool looping = false;
		std::uint64_t eventId = 0;
		void Destroy()
		{

			if (source) source->DestroyVoice();
			source = nullptr;
			clip = nullptr;
		}
		// 映像の時刻に直した再生位置。鳴り終わった単発は最後の位置を返し続ける。
		float ClockSeconds() const
		{
			if (!source || !clip) return originSeconds;
			XAUDIO2_VOICE_STATE state{};
			source->GetState(&state);

			if (!looping && state.BuffersQueued == 0) return finalClockSeconds;
			// 例えば毎秒48,000個の音のデータを24,000個再生したら、進んだ時間は0.5秒。
			const float samplesPerSecond = static_cast<float>(clip->format.nSamplesPerSec);
			const float secondsPlayed = static_cast<float>(state.SamplesPlayed) / samplesPerSecond;
			return originSeconds + secondsPlayed;
		}
		// ループ素材の今の位相。シーク後に位相が合っているか見るための値。
		float PhaseSeconds() const
		{
			if (!source || !clip) return 0.0f;

			const float unwrappedClipTime = submittedOffsetSeconds + ClockSeconds() - originSeconds;
			return std::fmod(unwrappedClipTime, clip->Duration());
		}
	};

	struct ThunderEvent
	{
		std::uint64_t id;
		float time;
		float volume;
	};
}

// ---- 再生の本体 ----
// 音まわりの所有は全部ここ。m_clipsが音データ、m_streamsとm_oneShotsがボイス、
// m_engineはComPtr、m_masterはDestroyVoiceで返す生ポインタ、m_callbackは登録中消さない。
// 生成順は素材読み込み→COM→エンジン→コールバック登録→マスターボイス。
// 素材の失敗は警告に残し、デバイス側の失敗はDisableで無音のまま続ける。例外は外へ出さない。
class AudioSystem::Implementation
{
public:
	Implementation(const std::filesystem::path& folder, const std::filesystem::path& bgmPath, bool muted,
		bool simulateMissingDevice = false)
		: m_muted(muted)
	{
		for (std::size_t index = 0; index < m_clips.size(); ++index)
		{
			try
			{
				const bool customBgm = index == Bgm && !bgmPath.empty();
				const auto path = customBgm ? bgmPath : folder / ClipNames[index];

				if (index == Bgm && !customBgm && !std::filesystem::exists(path)) continue;
				m_clips[index] = LoadWave(path);
			}
			catch (const std::exception& error)
			{
				if (!m_assetWarnings.empty()) m_assetWarnings += " | ";
				m_assetWarnings += error.what();
			}
		}
		if (simulateMissingDevice) { Disable("No audio output device; video continues silently."); return; }

		const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		m_ownsApartment = SUCCEEDED(apartment);
		if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) { Disable("Audio initialization unavailable."); return; }
		HRESULT result = XAudio2Create(m_engine.GetAddressOf(), 0, XAUDIO2_DEFAULT_PROCESSOR);
		if (FAILED(result)) { Disable("XAudio2 unavailable; video continues silently."); return; }
		result = m_engine->RegisterForCallbacks(&m_callback);
		if (FAILED(result)) { Disable("XAudio2 callback registration failed; video continues silently."); return; }
		m_callbackRegistered = true;
		result = m_engine->CreateMasteringVoice(&m_master);
		if (FAILED(result)) { Disable("No audio output device; video continues silently."); return; }
		m_master->SetVolume(m_muted ? 0.0f : AudioSystem::MasterGain);
		m_available = true;
		m_status = m_assetWarnings.empty() ? "Audio ready: music paused; quiet ICE foley and ambience." : m_assetWarnings;
	}

	~Implementation()
	{

		ReleaseEngine();
		if (m_ownsApartment) CoUninitialize();
	}

	// 毎フレーム呼ぶ前提。シーン外では全ボイスを止める。
	// シーク・再開・時刻のズレが大きい時はRestartで作り直して合わせる。
	// コールバックのエラーを見たらDisableして無音で続ける。
	void Update(const SequenceFrame& frame)
	{
		m_sequenceSeconds = frame.elapsed;
		if (!m_available) return;
		if (FAILED(m_callback.error.load())) { Disable("Audio output disconnected; video continues silently."); return; }
		const bool scene = frame.stage >= CinematicStage::Ice && frame.stage < CinematicStage::End;
		if (!scene)
		{
			DestroySources();
			m_playing = false;
			m_revision = frame.historyRevision;
			m_lastElapsed = frame.elapsed;
			m_initialized = false;
			return;
		}

		const float elapsedSinceLastUpdate = frame.elapsed - m_lastElapsed;
		// 巻き戻しや大きな時間の飛びがあれば、前の音を続けると映像と合わなくなる。
		constexpr float maxContinuousGapSeconds = 0.25f;
		const bool movedBackward = elapsedSinceLastUpdate < 0.0f;
		const bool skippedAhead = elapsedSinceLastUpdate > maxContinuousGapSeconds;
		const bool timelineJumped = frame.historyRevision != m_revision || movedBackward || skippedAhead;
		const bool discontinuity = !m_initialized || timelineJumped;
		const bool resume = frame.playing && !m_playing;
		bool drift = false;
		if (!discontinuity && !resume && frame.playing)
		{

			constexpr float allowedDriftSeconds = 0.15f;
			const float clockCheckTime = frame.elapsed + allowedDriftSeconds;
			// 映像とのずれを測るには、まだ鳴っている音が必要。氷の音が終わる直前には川の音へ移る。
			const bool iceCanBeClock = m_streams[Ice].source && clockCheckTime < m_clips[Ice].Duration();
			std::size_t clock = iceCanBeClock ? Ice : River;
			if (m_streams[Bgm].source) clock = Bgm;
			const auto& clockStream = m_streams[clock];

			const bool clockHasSamples = clockStream.source &&
				(clockStream.looping || clockCheckTime < m_clips[clock].Duration());
			if (clockHasSamples)
			{
				const float audioVideoOffset = clockStream.ClockSeconds() - frame.elapsed;
				drift = std::abs(audioVideoOffset) > allowedDriftSeconds;
			}
		}
		const bool needsResynchronization = discontinuity || resume || drift;
		if (needsResynchronization)
		{
			if (!Restart(frame)) return;
			++m_resynchronizations;
		}
		if (m_playing && !frame.playing)
		{
			for (auto& stream : m_streams) if (stream.source) stream.source->Stop();
			for (auto& voice : m_oneShots) if (voice.source) voice.source->Stop();
		}
		m_playing = frame.playing;
		const AudioMixState mix = m_track.Evaluate(frame);
		const std::array<float, 5> volumes{{mix.bgm, mix.ice, mix.wind, mix.river, mix.rain}};
		for (std::size_t index = 0; index < m_streams.size(); ++index)
			if (m_streams[index].source) m_streams[index].source->SetVolume(volumes[index]);

		if (frame.playing && !needsResynchronization)
		{
			for (const auto& event : m_events)
				if (event.time > m_lastElapsed && event.time <= frame.elapsed) PlayThunder(event, frame.elapsed, true);
		}
		m_revision = frame.historyRevision;
		m_lastElapsed = frame.elapsed;
		m_initialized = true;
	}

	// 雷を予約する。同じidの二重登録と、非有限の値は無視する。
	// distanceから音の到達遅れを足す。鳴る時刻より前に登録しておく前提。
	void ScheduleThunder(std::uint64_t id, float lightningTime, float distance, float volume)
	{
		if (!std::isfinite(lightningTime) || !std::isfinite(distance) || !std::isfinite(volume)) return;
		// 同じ稲妻が何度登録されても、雷鳴が重なって大きくならないようにする。
		if (std::ranges::find(m_events, id, &ThunderEvent::id) != m_events.end()) return;

		constexpr float speedOfSoundMetresPerSecond = 343.0f;
		// 686メートル先で光ったら、約2秒後に聞こえる。負の距離は目の前として扱う。
		const float distanceMetres = std::max(0.0f, distance);
		const float travelSeconds = distanceMetres / speedOfSoundMetresPerSecond;
		const float playbackTime = std::max(0.0f, lightningTime) + travelSeconds;
		m_events.push_back({id, playbackTime, std::clamp(volume, 0.0f, 1.0f)});
		// 後から光った近くの雷が先に聞こえることもある。届く時刻の順に並べ直す。
		std::ranges::sort(m_events, {}, &ThunderEvent::time);
	}
	// 今の状態の写しを返すだけ。所有は移らない。ボイスが無い項目は0や基準時刻になる。
	AudioDiagnostics Diagnostics() const
	{

		AudioDiagnostics result{m_available, m_muted, m_playing, m_sequenceSeconds,
			m_streams[Bgm].ClockSeconds(), m_clips[Bgm].samples.empty() ? 0.0f : m_clips[Bgm].Duration(),
			m_resynchronizations, 0};
		if (m_streams[Bgm].source) m_streams[Bgm].source->GetVolume(&result.bgmVolume);
		result.iceDuration = m_clips[Ice].samples.empty() ? 0.0f : m_clips[Ice].Duration();
		if (m_streams[Ice].source)
		{
			result.iceSeconds = m_streams[Ice].ClockSeconds();
			m_streams[Ice].source->GetVolume(&result.iceVolume);
		}
		result.riverDuration = m_clips[River].samples.empty() ? 0.0f : m_clips[River].Duration();
		if (m_streams[River].source)
		{
			result.riverSeconds = m_streams[River].ClockSeconds();
			result.riverPhaseSeconds = m_streams[River].PhaseSeconds();
			m_streams[River].source->GetVolume(&result.riverVolume);
		}
		if (m_streams[Rain].source)
		{
			result.rainPhaseSeconds = m_streams[Rain].PhaseSeconds();
			m_streams[Rain].source->GetVolume(&result.rainVolume);
		}
		for (const auto& voice : m_oneShots)
		{
			if (!voice.source) continue;
			XAUDIO2_VOICE_STATE state{};
			voice.source->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
			if (state.BuffersQueued > 0) ++result.activeOneShots;
		}
		return result;
	}

	bool m_available = false;
	std::string m_status;

private:
	// clipの途中から鳴らすボイスを作る。バッファはclip.samplesを直接指すので、
	// clipはボイスを破棄するまで生きている必要がある。空のclipは無音として成功扱い。
	// 失敗したらDisableしてfalseを返す。
	bool CreateVoice(Voice& voice, const WaveClip& clip, float offsetSeconds,
		float originSeconds, bool loop, bool playing, float volume)
	{
		voice.Destroy();
		if (!m_engine || !m_available) return false;
		if (clip.samples.empty()) return true;

		const float requestedOffset = std::max(0.0f, offsetSeconds);
		// 10秒の環境音を繰り返す場合、映像の23秒目では音の3秒目から再生する。
		const float playbackOffset = loop ? std::fmod(requestedOffset, clip.Duration()) : requestedOffset;
		const auto totalFrames = clip.FrameCount();
		const auto sampleRate = clip.format.nSamplesPerSec;
		const double requestedFrame = static_cast<double>(playbackOffset) * sampleRate;
		const auto firstSample = static_cast<UINT32>(std::min(requestedFrame, static_cast<double>(totalFrames)));
		if (firstSample >= totalFrames) return true;
		const auto remainingFrames = totalFrames - firstSample;
		HRESULT result = m_engine->CreateSourceVoice(&voice.source, &clip.format);
		if (FAILED(result)) { Disable("Could not create an audio voice; video continues silently."); return false; }
		voice.clip = &clip;
		voice.originSeconds = originSeconds;

		voice.finalClockSeconds = originSeconds + static_cast<float>(remainingFrames) / static_cast<float>(sampleRate);
		voice.submittedOffsetSeconds = static_cast<float>(firstSample) / static_cast<float>(sampleRate);
		voice.looping = loop;
		XAUDIO2_BUFFER buffer{};
		buffer.Flags = loop ? 0 : XAUDIO2_END_OF_STREAM;
		buffer.AudioBytes = static_cast<UINT32>(clip.samples.size());
		buffer.pAudioData = clip.samples.data();
		buffer.PlayBegin = firstSample;
		buffer.PlayLength = remainingFrames;
		buffer.LoopCount = loop ? XAUDIO2_LOOP_INFINITE : 0;

		result = voice.source->SubmitSourceBuffer(&buffer);
		if (FAILED(result)) { Disable("Audio buffer submission failed; video continues silently."); return false; }
		voice.source->SetVolume(volume);
		if (playing && FAILED(voice.source->Start()))
		{
			Disable("Audio playback could not start; video continues silently.");
			return false;
		}
		return true;
	}


	// 全ストリームを今の時刻から作り直す。途中まで進んだ雷も途中から鳴らす。
	// 呼ぶのはUpdateの中だけを想定する。
	bool Restart(const SequenceFrame& frame)
	{
		DestroySources();
		const AudioMixState mix = m_track.Evaluate(frame);
		const std::array<float, 5> volumes{{mix.bgm, mix.ice, mix.wind, mix.river, mix.rain}};

		for (std::size_t index = 0; index < m_streams.size(); ++index)
		{
			const bool loopAmbience = index != Bgm && index != Ice;
			if (!CreateVoice(m_streams[index], m_clips[index], frame.elapsed,
				frame.elapsed, loopAmbience, frame.playing, volumes[index])) return false;
		}

		for (const auto& event : m_events)
			if (event.time <= frame.elapsed && !m_clips[Thunder].samples.empty() &&
				frame.elapsed < event.time + m_clips[Thunder].Duration())
				PlayThunder(event, frame.elapsed, frame.playing);
		return m_available;
	}

	// 単発枠の空きへ雷を積む。空きが無ければ一番古い枠を奪う。同じidは二重に鳴らさない。
	void PlayThunder(const ThunderEvent& event, float elapsed, bool playing)
	{
		if (!m_available || !m_engine || m_clips[Thunder].samples.empty() ||
			elapsed >= event.time + m_clips[Thunder].Duration()) return;
		for (const auto& voice : m_oneShots) if (voice.source && voice.eventId == event.id) return;
		auto slot = std::ranges::find_if(m_oneShots, [](const Voice& voice)
		{
			if (!voice.source) return true;
			XAUDIO2_VOICE_STATE state{};
			voice.source->GetState(&state, XAUDIO2_VOICE_NOSAMPLESPLAYED);
			return state.BuffersQueued == 0;
		});

		if (slot == m_oneShots.end())
			slot = std::min_element(m_oneShots.begin(), m_oneShots.end(),
				[](const Voice& a, const Voice& b) { return a.originSeconds < b.originSeconds; });
		if (CreateVoice(*slot, m_clips[Thunder], elapsed - event.time, elapsed, false, playing, event.volume))
			slot->eventId = event.id;
	}
	void DestroySources()
	{

		for (auto& stream : m_streams) stream.Destroy();
		for (auto& voice : m_oneShots) voice.Destroy();
	}
	// 片付けの順はボイス→マスター→コールバック登録解除→エンジン解放。
	// この順を崩すと、消えた先をXAudio2側が触る。何度呼んでもよい。
	void ReleaseEngine()
	{

		DestroySources();
		if (m_master) m_master->DestroyVoice();
		m_master = nullptr;
		if (m_engine && m_callbackRegistered) m_engine->UnregisterForCallbacks(&m_callback);
		m_callbackRegistered = false;
		m_engine.Reset();
	}
	// 無音へ落として理由を残す。映像は止めない。
	void Disable(std::string reason)
	{

		ReleaseEngine();
		m_available = false;
		m_playing = false;
		m_status = std::move(reason);
	}

	std::array<WaveClip, 6> m_clips;
	std::array<Voice, 5> m_streams;
	std::array<Voice, 4> m_oneShots;
	std::vector<ThunderEvent> m_events;
	AudioTrack m_track;
	ComPtr<IXAudio2> m_engine;
	IXAudio2MasteringVoice* m_master = nullptr;
	EngineCallback m_callback;
	bool m_callbackRegistered = false;
	bool m_ownsApartment = false;
	bool m_muted = false;
	bool m_playing = false;
	bool m_initialized = false;
	std::uint64_t m_revision = 0;
	float m_sequenceSeconds = 0.0f;
	float m_lastElapsed = 0.0f;
	unsigned m_resynchronizations = 0;
	std::string m_assetWarnings;
};

// ---- 外向きの入口 ----
// 実体はImplementationが持ち、こちらは転送だけ。folderは素材の置き場、
// bgmPathが空でなければ曲だけそちらを使う。mutedでも再生位置の管理は続ける。
AudioSystem::AudioSystem(const std::filesystem::path& folder, const std::filesystem::path& bgmPath, bool muted)
	: m_implementation(std::make_unique<Implementation>(folder, bgmPath, muted)) {}
AudioSystem::~AudioSystem() = default;
void AudioSystem::Update(const SequenceFrame& frame) { m_implementation->Update(frame); }
bool AudioSystem::IsAvailable() const { return m_implementation->m_available; }
const std::string& AudioSystem::Status() const { return m_implementation->m_status; }
AudioDiagnostics AudioSystem::Diagnostics() const { return m_implementation->Diagnostics(); }
void AudioSystem::ScheduleThunder(std::uint64_t id, float time, float distance, float volume)
{
	m_implementation->ScheduleThunder(id, time, distance, volume);
}

// ---- 自己テスト ----
// 実素材の長さと、実再生でのシーク・一時停止・位相を確かめる。戻り値0が成功、
// 非0は失敗箇所の番号。実時間を待つので通常再生からは呼ばない。
// 音声デバイスが無い環境では、再生を伴う確認を飛ばす部分がある。
int AudioSystem::RunSelfTest(const std::filesystem::path& folder)
{
	try
	{

		std::array<float, ClipNames.size()> clipSeconds{};
		for (std::size_t index = 0; index < ClipNames.size(); ++index)
		{
			const auto path = folder / ClipNames[index];
			if (index == Bgm && !std::filesystem::exists(path)) continue;
			const WaveClip clip = LoadWave(path);
			clipSeconds[index] = clip.Duration();
			if (clipSeconds[index] <= 1.0f || clip.samples.empty()) return 60;
		}
		if (clipSeconds[Bgm] != 0.0f && std::abs(clipSeconds[Bgm] - 90.0f) > 0.001f) return 61;
		const float iceDuration = clipSeconds[Ice];


		if (iceDuration <= CinematicSequence::SceneDuration + 0.8f ||
			std::abs(iceDuration - 20.0f) > 0.001f) return 77;
		const float riverDuration = clipSeconds[River];
		const float windDuration = clipSeconds[Wind];
		const float rainDuration = clipSeconds[Rain];
		const float thunderDuration = clipSeconds[Thunder];
		if (std::abs(windDuration - 24.0f) > .001f || std::abs(rainDuration - 24.0f) > .001f ||
			std::abs(thunderDuration - 3.95f) > .001f) return 94;

		if (std::abs(riverDuration - CinematicSequence::SceneDuration) > 0.001f) return 83;

		const std::vector<BYTE> truncated{'R', 'I', 'F', 'F', 100, 0, 0, 0, 'W', 'A', 'V', 'E'};
		bool rejected = false;
		try { DecodeWave(truncated); } catch (const std::exception&) { rejected = true; }
		if (!rejected) return 62;
		AudioTrack track;
		CinematicSequence sequence;
		sequence.Start();
		for (float time = 0.0f; time < CinematicSequence::TotalDuration; time += 0.05f)
		{
			sequence.SeekBy(time - sequence.CurrentFrame().elapsed);
			const auto mix = track.Evaluate(sequence.CurrentFrame());
			if(mix.bgm!=0.0f)return 76;
			for (float gain : {mix.bgm, mix.ice, mix.wind, mix.river, mix.rain})
				if (!std::isfinite(gain) || gain < 0.0f || gain > 1.0f) return 63;
		}

		for (float time : {9.0f, 27.0f, 45.0f, 63.0f, 81.0f})
		{
			sequence.SeekBy(time - sequence.CurrentFrame().elapsed);
			const auto frame = sequence.CurrentFrame();
			const auto mix = track.Evaluate(frame);
			if ((frame.stage == CinematicStage::Forest) != (mix.river > 0.0f)) return 84;
		}
		sequence.SeekBy(19.0f - sequence.CurrentFrame().elapsed);
		const float nearRiverGain = track.Evaluate(sequence.CurrentFrame()).river;
		sequence.SeekBy(35.0f - sequence.CurrentFrame().elapsed);
		const float highRiverGain = track.Evaluate(sequence.CurrentFrame()).river;
		if (nearRiverGain <= 0.0f || highRiverGain <= 0.0f || highRiverGain >= nearRiverGain * 0.4f) return 85;
		CinematicSequence preview;
		preview.SetForestOnly(true);
		preview.Start();
		const float previewStartGain = track.Evaluate(preview.CurrentFrame()).river;
		preview.SeekBy(CinematicSequence::SceneDuration - 0.001f);
		const float previewEndGain = track.Evaluate(preview.CurrentFrame()).river;
		const float previewSeamGainError = std::abs(previewStartGain - previewEndGain);
		if (previewStartGain <= 0.0f || previewEndGain <= 0.0f || previewSeamGainError > 0.0001f) return 86;
		AudioSystem audio(folder, {}, true);  
		const bool initiallyAvailable = audio.IsAvailable();
		float maximumIceSeekError = 0.0f;
		float maximumRiverSeekError = 0.0f;
		float maximumRiverPhaseError = 0.0f;
		unsigned rainVoiceCasesPassed = 0;
		unsigned thunderCasesPassed = 0;
		struct RainCue { float time; float gain; };
		constexpr std::array<RainCue, 8> rainCues{{
			{51.0f, 0.0f}, {52.0f, 0.0f}, {54.0f, .14f}, {56.0f, .28f},
			{72.0f, .28f}, {78.5f, .14f}, {85.0f, 0.0f}, {89.0f, 0.0f}
		}};
		sequence.Replay();
		sequence.TogglePause();
		for (const auto& [time, gain] : rainCues)
		{
			sequence.SeekBy(time - sequence.CurrentFrame().elapsed);
			const auto frame = sequence.CurrentFrame();
			const auto mix = track.Evaluate(frame);
			if (std::abs(mix.rain - gain) > .0001f ||
				std::abs(mix.rain - .28f * AtmosphericWeather::Evaluate(frame.elapsed).rain) > .0001f ||
				mix.bgm != 0.0f) return 95;
			if (!initiallyAvailable) continue;
			audio.Update(frame);
			const auto state = audio.Diagnostics();
			const float phaseError = std::abs(state.rainPhaseSeconds - std::fmod(frame.elapsed, rainDuration));
			if (!state.available || state.playing || std::abs(state.rainVolume - gain) > .0001f ||
				std::min(phaseError, rainDuration - phaseError) > .001f) return 96;
			++rainVoiceCasesPassed;
		}
		if (std::abs(track.Evaluate(sequence.CurrentFrame()).wind - .05f) > .0001f) return 97;
		sequence.Replay();
		sequence.SeekBy(1.0f);
		audio.Update(sequence.CurrentFrame());
		if (initiallyAvailable && !audio.IsAvailable()) return 72;
		if (audio.IsAvailable())
		{
			const auto start = std::chrono::steady_clock::now();
			std::this_thread::sleep_for(std::chrono::milliseconds(120));
			const float elapsed = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
			sequence.Update(elapsed);
			audio.Update(sequence.CurrentFrame());

			const auto bgmClockMatches = [&](const AudioDiagnostics& state, float time, float tolerance)
			{
				if (clipSeconds[Bgm] == 0.0f)
					return state.bgmDuration == 0.0f && state.bgmSeconds == 0.0f;
				return std::abs(state.bgmSeconds - time) <= tolerance;
			};
			const auto playingState = audio.Diagnostics();
			const float playbackTime = sequence.CurrentFrame().elapsed;
			if (!playingState.available || playingState.bgmVolume != 0.0f ||
				!bgmClockMatches(playingState, playbackTime, 0.08f) ||
				std::abs(playingState.iceSeconds - playbackTime) > 0.08f ||
				playingState.iceVolume <= 0.0f) return 64;
			sequence.TogglePause();
			audio.Update(sequence.CurrentFrame());
			std::this_thread::sleep_for(std::chrono::milliseconds(30));
			const float paused = audio.Diagnostics().bgmSeconds;
			const float pausedIce = audio.Diagnostics().iceSeconds;
			std::this_thread::sleep_for(std::chrono::milliseconds(60));
			if (std::abs(audio.Diagnostics().bgmSeconds - paused) > 0.002f ||
				std::abs(audio.Diagnostics().iceSeconds - pausedIce) > 0.002f) return 65;
			sequence.SeekBy(CinematicSequence::SceneDuration * 2.0f - sequence.CurrentFrame().elapsed);
			audio.Update(sequence.CurrentFrame());
			const auto cloudState = audio.Diagnostics();
			if (!bgmClockMatches(cloudState, sequence.CurrentFrame().elapsed, 0.001f) ||
				cloudState.iceSeconds != 0.0f || cloudState.iceVolume != 0.0f) return 66;
			std::array<float, LightningEvents::Events.size()> thunderArrivals{};
			for (std::size_t index = 0; index < thunderArrivals.size(); ++index)
			{
				const auto& strike = LightningEvents::Events[index];
				const float distance = LightningEvents::DistanceMetres(strike);
				thunderArrivals[index] = strike.time + distance / 343.0f;
				audio.ScheduleThunder(strike.id, strike.time, distance, strike.thunderVolume);
			}
			const auto expectedOneShots = [&](float time)
			{

				return static_cast<unsigned>(std::ranges::count_if(thunderArrivals, [&](float arrival)
				{
					return arrival <= time && time < arrival + thunderDuration;
				}));
			};
			constexpr float ProbeOffset = 0.01f;
			for (const float arrival : thunderArrivals)
			{
				sequence.Replay();
				audio.Update(sequence.CurrentFrame());
				if (!audio.IsAvailable() || audio.Diagnostics().activeOneShots != 0) return 69;
				sequence.SeekBy(arrival - ProbeOffset);
				audio.Update(sequence.CurrentFrame());
				const auto before = audio.Diagnostics();
				if (!before.available || before.activeOneShots != expectedOneShots(arrival - ProbeOffset)) return 67;


				sequence.Update(2 * ProbeOffset);
				audio.Update(sequence.CurrentFrame());
				const auto after = audio.Diagnostics();
				if (!after.available || after.resynchronizations != before.resynchronizations ||
					after.activeOneShots != expectedOneShots(arrival + ProbeOffset)) return 68;

				sequence.TogglePause();
				sequence.SeekBy(-2 * ProbeOffset);
				audio.Update(sequence.CurrentFrame());
				const auto soughtBefore = audio.Diagnostics();
				if (!soughtBefore.available || soughtBefore.playing || soughtBefore.activeOneShots != before.activeOneShots) return 92;
				sequence.SeekBy(2 * ProbeOffset);
				audio.Update(sequence.CurrentFrame());
				const auto soughtAfter = audio.Diagnostics();
				if (!soughtAfter.available || soughtAfter.playing || soughtAfter.activeOneShots != after.activeOneShots) return 93;
				++thunderCasesPassed;
			}
			sequence.Replay();
			audio.Update(sequence.CurrentFrame());
			if (audio.Diagnostics().bgmSeconds > 0.08f || audio.Diagnostics().iceSeconds > 0.08f ||
				audio.Diagnostics().activeOneShots != 0) return 69;
			sequence.TogglePause();
			audio.Update(sequence.CurrentFrame());
			if (!audio.IsAvailable()) return 75;



			for (const float target : {1.0f, IceJumpTakeoff - 0.001f, IceJumpTakeoff,
				(IceJumpTakeoff + IceJumpLanding) * 0.5f, IceJumpLanding - 0.001f,
				IceJumpLanding, IceJumpLanding + 0.1f})
			{
				sequence.SeekBy(target - sequence.CurrentFrame().elapsed);
				audio.Update(sequence.CurrentFrame());
				const auto state = audio.Diagnostics();
				maximumIceSeekError = std::max(maximumIceSeekError,
					std::abs(state.iceSeconds - sequence.CurrentFrame().elapsed));
				if (!state.available || state.playing || maximumIceSeekError > 0.001f ||
					state.bgmVolume != 0.0f || std::abs(state.iceDuration - iceDuration) > 0.001f ||
					std::abs(state.iceVolume - track.Evaluate(sequence.CurrentFrame()).ice) > 0.0001f)
					return 78;
			}
			sequence.TogglePause();
			audio.Update(sequence.CurrentFrame());
			const auto resumeStart = std::chrono::steady_clock::now();
			std::this_thread::sleep_for(std::chrono::milliseconds(80));
			sequence.Update(std::chrono::duration<float>(std::chrono::steady_clock::now() - resumeStart).count());
			audio.Update(sequence.CurrentFrame());
			if (!audio.IsAvailable() || !audio.Diagnostics().playing ||
				std::abs(audio.Diagnostics().iceSeconds - sequence.CurrentFrame().elapsed) > 0.08f) return 79;


			sequence.SeekBy(iceDuration - 0.04f - sequence.CurrentFrame().elapsed);
			audio.Update(sequence.CurrentFrame());
			const auto endingStart = std::chrono::steady_clock::now();
			std::this_thread::sleep_for(std::chrono::milliseconds(160));
			sequence.Update(std::chrono::duration<float>(std::chrono::steady_clock::now() - endingStart).count());


			if (std::abs(audio.Diagnostics().iceSeconds - iceDuration) > 0.001f) return 80;
			audio.Update(sequence.CurrentFrame());
			if (!audio.IsAvailable() || audio.Diagnostics().iceVolume != 0.0f) return 80;
			sequence.SeekBy(iceDuration + 0.5f - sequence.CurrentFrame().elapsed);
			audio.Update(sequence.CurrentFrame());
			if (audio.Diagnostics().iceSeconds != 0.0f || audio.Diagnostics().iceVolume != 0.0f) return 81;
			sequence.Replay();
			audio.Update(sequence.CurrentFrame());
			if (!audio.IsAvailable() || audio.Diagnostics().iceSeconds > 0.08f ||
				audio.Diagnostics().bgmVolume != 0.0f) return 82;
			preview.Replay();
			preview.TogglePause();
			auto checkRiver = [&]()
			{
				const auto frame = preview.CurrentFrame();
				const auto state = audio.Diagnostics();
				maximumRiverSeekError = std::max(maximumRiverSeekError,
					std::abs(state.riverSeconds - frame.elapsed));


				const float expected = std::fmod(frame.elapsed, riverDuration);
				const float phaseError = std::abs(state.riverPhaseSeconds - expected);
				maximumRiverPhaseError = std::max(maximumRiverPhaseError,
					std::min(phaseError, std::abs(riverDuration - phaseError)));
				return state.available && !state.playing && maximumRiverSeekError <= 0.001f &&
					maximumRiverPhaseError <= 0.001f && state.bgmVolume == 0.0f &&
					std::abs(state.riverDuration - riverDuration) < 0.001f &&
					std::abs(state.riverVolume - track.Evaluate(frame).river) < 0.0001f &&
					state.riverVolume > 0.0f;
			};
			for (float target : {0.0f, 0.4f, 3.0f, 17.9f})
			{
				preview.SeekBy(CinematicSequence::SceneDuration + target - preview.CurrentFrame().elapsed);
				audio.Update(preview.CurrentFrame());
				if (!checkRiver()) return 87;
			}
			const auto pausedRiver = audio.Diagnostics();
			std::this_thread::sleep_for(std::chrono::milliseconds(60));
			if (std::abs(audio.Diagnostics().riverSeconds - pausedRiver.riverSeconds) > 0.002f ||
				std::abs(audio.Diagnostics().riverPhaseSeconds - pausedRiver.riverPhaseSeconds) > 0.002f) return 88;
			preview.TogglePause();
			preview.Update(0.25f);  
			preview.TogglePause();
			audio.Update(preview.CurrentFrame());
			if (std::abs(preview.CurrentFrame().stageTime - 0.15f) > 0.0001f || !checkRiver()) return 89;
			preview.Replay();
			preview.TogglePause();
			audio.Update(preview.CurrentFrame());
			if (!checkRiver() || audio.Diagnostics().riverPhaseSeconds > 0.001f) return 90;
			preview.TogglePause();
			audio.Update(preview.CurrentFrame());
			const auto riverResumeStart = std::chrono::steady_clock::now();
			std::this_thread::sleep_for(std::chrono::milliseconds(80));
			preview.Update(std::chrono::duration<float>(std::chrono::steady_clock::now() - riverResumeStart).count());
			audio.Update(preview.CurrentFrame());
			if (!audio.IsAvailable() || !audio.Diagnostics().playing || audio.Diagnostics().riverVolume <= 0.0f ||
				std::abs(audio.Diagnostics().riverSeconds - preview.CurrentFrame().elapsed) > 0.08f) return 91;
		}

		AudioSystem missing(folder, folder / L"missing-test-file.wav", true);
		sequence.Replay();
		missing.Update(sequence.CurrentFrame());
		if (missing.Status().empty() || missing.Diagnostics().bgmDuration != 0.0f) return 70;
		Implementation unavailable(folder, {}, true, true);
		unavailable.Update(sequence.CurrentFrame());
		if (unavailable.m_available || unavailable.m_status.empty() || unavailable.Diagnostics().playing) return 73;


		std::ofstream report(folder.parent_path().parent_path() / L"audio-test-report.json", std::ios::trunc);
		report << std::boolalpha << "{\n"
			<< "  \"initiallyAvailable\": " << initiallyAvailable << ",\n"
			<< "  \"voiceCasesExecuted\": " << initiallyAvailable << ",\n"
			<< "  \"missingBgmPassed\": true,\n"
			<< "  \"backgroundMusicPaused\": true,\n"
			<< "  \"weatherRainEnvelopeCasesPassed\": " << rainCues.size() << ",\n"
			<< "  \"weatherRainVoiceCasesPassed\": " << rainVoiceCasesPassed << ",\n"
			<< "  \"recordedWindDurationSeconds\": " << windDuration << ",\n"
			<< "  \"recordedRainDurationSeconds\": " << rainDuration << ",\n"
			<< "  \"recordedThunderDurationSeconds\": " << thunderDuration << ",\n"
			<< "  \"authoredThunderCasesPassed\": " << thunderCasesPassed << ",\n"
			<< "  \"quietIceDurationSeconds\": " << iceDuration << ",\n"
			<< "  \"iceClockCasesExecuted\": " << initiallyAvailable << ",\n"
			<< "  \"iceMaximumPausedSeekErrorSeconds\": " << maximumIceSeekError << ",\n"
			<< "  \"iceNonLoopingPassed\": " << initiallyAvailable << ",\n"
			<< "  \"recordedRiverDurationSeconds\": " << riverDuration << ",\n"
			<< "  \"birdStreams\": 0,\n"
			<< "  \"riverSceneGainsPassed\": true,\n"
			<< "  \"riverAltitudeAttenuationPassed\": true,\n"
			<< "  \"riverForestPreviewSeamGainError\": " << previewSeamGainError << ",\n"
			<< "  \"riverClockCasesExecuted\": " << initiallyAvailable << ",\n"
			<< "  \"riverMaximumPausedSeekErrorSeconds\": " << maximumRiverSeekError << ",\n"
			<< "  \"riverMaximumPausedPhaseErrorSeconds\": " << maximumRiverPhaseError << ",\n"
			<< "  \"riverPreviewWrapAndReplayPassed\": " << initiallyAvailable << ",\n"
			<< "  \"simulatedNoDevicePassed\": true\n}\n";
		if (!report) return 74;
		return 0;
	}
	catch (const std::exception&) { return 71; }
}

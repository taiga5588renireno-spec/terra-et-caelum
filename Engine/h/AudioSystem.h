// ============================================================
// ファイル: AudioSystem.h
// BGMと環境音を映像の時刻に合わせて鳴らす担当。
// 音が出ない環境でも映像は止めたくないので、失敗は状態として返して続行する。
// ============================================================
#pragma once

#include "CinematicSequence.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

// 再生状態の写し。画面表示や計測レポート用で、書き換えても再生には影響しない。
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

// 再生の実体はImplementationに隠し、unique_ptrで所有する（Pimpl）。
// 破棄時はこのオブジェクトが再生を止める。呼び出し側はUpdateを止めてから壊す。
class AudioSystem final
{
public:

	static constexpr float MasterGain = 0.65f * 0.85f;
	// audioFolder配下の環境音と、任意のbgmPathを読み込む。mutedなら鳴らさない。
	// デバイスやファイルが無くても映像は止めず、IsAvailable／Statusで知らせる。
	explicit AudioSystem(const std::filesystem::path& audioFolder,
		const std::filesystem::path& bgmPath = {}, bool muted = false);
	~AudioSystem();
	AudioSystem(const AudioSystem&) = delete;
	AudioSystem& operator=(const AudioSystem&) = delete;
	// フレームごとに呼ぶ。frameの時刻に合わせて音量と再生位置を寄せる。
	// 映像側が主で、音はそれに追従する。大きくずれたら再同期する。
	void Update(const SequenceFrame& frame);
	// 実際に鳴らせる状態か。falseでもUpdateは呼んでよい（何もしない）。
	bool IsAvailable() const;
	// 人が読むための状態文。参照はこのオブジェクトが生きている間だけ有効。
	const std::string& Status() const;
	// 現在の再生位置・音量等の写しを返す。
	AudioDiagnostics Diagnostics() const;


	// 稲光の時刻と距離から、遅れて届く雷鳴を予約する。eventIdで二重予約を防ぐ。
	// distanceMetresが大きいほど遅く小さく、volumeは元の大きさの倍率。
	void ScheduleThunder(std::uint64_t eventId, float lightningTime,
		float distanceMetres, float volume = 1.0f);
	// 音声フォルダを使って自己診断し、終了コード（0が成功）を返す。
	static int RunSelfTest(const std::filesystem::path& audioFolder);

private:
	class Implementation;
	std::unique_ptr<Implementation> m_implementation;
};

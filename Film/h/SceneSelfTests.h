// ============================================================
// ファイル: SceneSelfTests.h
// 壊れていないか確かめるための入口。普段の再生では呼ばず、確認のときにだけ動かす。
// 表や時刻の決めごとを変えたときに、目で見る前に落ちて気付けるようにしたい。
// ============================================================
#pragma once

#include <filesystem>

class CinematicSequence;
class Renderer;

// 戻り値: 0なら合格、それ以外は落ちた場所の番号。描画なしで時刻と表だけを見る。
int RunSequenceSelfTest();
// 以下は描画ありの確認。renderer / sequenceは借り物で、呼ぶ側が持つ。
// evidenceは証拠の画像や記録を出す先。中身が合わないときは例外で止まる。
// 呼ぶ順番はMain.cppの確認用起動に任せる。通常再生の途中で呼ぶものではない。
void RunForestPreviewSelfTest(Renderer& renderer, CinematicSequence& sequence,
	const std::filesystem::path& evidence);
void RunWaterFlowSelfTest(Renderer& renderer, CinematicSequence& sequence,
	const std::filesystem::path& evidence, float speed);
void RunCloudSelfTest(Renderer& renderer, CinematicSequence& sequence,
	const std::filesystem::path& evidenceFolder, bool captureSequence);
void RunIceSelfTest(Renderer& renderer, CinematicSequence& sequence,
	const std::filesystem::path& evidenceFolder, bool captureSequence, bool restoreMotion, bool restoreTransition);

// ============================================================
// ファイル: PlaybackScheduler.h
// 再生のリズムを守る担当。描画が速くても遅くても、映像の進み方がばらつかないようにする。
// 待つ判断はここに寄せて、再生ループは次のフレームを描くことだけに集中させる。
// ============================================================
#pragma once

// 再生の進み方を決める担当。描画の速さに映像が引っ張られないよう、ここで時刻を守る。

#include "AppShared.h"

#include <Windows.h>
#include <avrt.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <utility>

namespace App
{
	// 再生のリズムを守る担当。描画が速くても遅くても、映像の進み方がばらつかないようにする。
	class InteractiveFramePacer final
	{
	public:
		// window / presentReadyは借り物で、持ち主は呼ぶ側。このクラスより長く生きていること。
		// enabledが偽なら待たずにすぐ返す。タイマーが作れないときは例外を投げる。
		// 実体はMain.cppの再生ループのローカルで、ループの間だけ生きる。コピーはできない。
		InteractiveFramePacer(bool enabled, HWND window, HANDLE presentReady)
			: m_window(window), m_presentReady(presentReady)
		{
			if (!enabled) return;

			m_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
				TIMER_MODIFY_STATE | SYNCHRONIZE);
			if (!m_timer) throw std::runtime_error("Could not create the playback frame timer.");

			DWORD playbackIndex = 0;
			m_playbackTask = AvSetMmThreadCharacteristicsW(L"Playback", &playbackIndex);
		}
		~InteractiveFramePacer()
		{
			if (m_playbackTask) AvRevertMmThreadCharacteristics(m_playbackTask);
			if (m_timer) CloseHandle(m_timer);
		}
		InteractiveFramePacer(const InteractiveFramePacer&) = delete;
		InteractiveFramePacer& operator=(const InteractiveFramePacer&) = delete;
		bool UsesPlaybackScheduling() const { return m_playbackTask != nullptr; }
		double DeadlineLatenessMs() const { return m_deadlineLatenessMs; }
		double TakePresentQueueWaitMs() { return std::exchange(m_presentQueueWaitMs, 0.0); }
		UINT PresentInterval() const { return m_presentInterval; }
		UINT DisplayRefreshHz() const { return m_usingDisplayPacing ? m_displayRefreshHz : 0; }


		// 次のフレームの時刻まで待つ。戻り値が偽なら入力が来た合図で、
		// 待たずにメッセージ処理へ戻ること。
		bool Wait()
		{
			if (!m_timer) return true;
			const bool visible = IsWindowVisible(m_window) && !IsIconic(m_window);
			if (m_presentReady && visible && g_borderlessOutput && !g_sceneMap.IsOpen() && !g_performanceWindow)
			{
				UpdateDisplayMode();
				if (m_displayRefreshHz)
				{
					if (!WaitForPresentSlot()) return false;

					m_refreshRemainder += m_displayRefreshHz;
					m_presentInterval = m_refreshRemainder / PlaybackRate;
					m_refreshRemainder %= PlaybackRate;
					m_deadlineLatenessMs = 0.0;
					m_usingDisplayPacing = true;
					return true;
				}
			}
			if (m_usingDisplayPacing)
			{

				m_usingDisplayPacing = false;
				m_epoch = Clock::now();
				m_nextFrame = 0;
			}
			m_presentInterval = 1;
			constexpr double rate = static_cast<double>(PlaybackRate);
			for (;;)
			{
				const auto now = Clock::now();
				const auto frameOffset = std::chrono::duration<double>(static_cast<double>(m_nextFrame) / rate);
				const auto deadline = m_epoch + std::chrono::duration_cast<Clock::duration>(frameOffset);
				if (now >= deadline)
				{
					if (m_presentReady && visible && !WaitForPresentSlot()) return false;
					const auto readyTime = Clock::now();
					m_deadlineLatenessMs = std::chrono::duration<double, std::milli>(readyTime - deadline).count();

					const auto secondsLate = std::chrono::duration<double>(readyTime - deadline).count();
					if (secondsLate >= 1.0 / rate)
					{
						m_epoch = readyTime;
						m_nextFrame = 1;
					}
					else ++m_nextFrame;
					return true;
				}

				const auto remainingNanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count();
				const auto timerTicks = (remainingNanoseconds + 99) / 100;
				LARGE_INTEGER due{};
				due.QuadPart = -std::max<std::int64_t>(1, timerTicks);
				if (!SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE))
					throw std::runtime_error("Could not schedule the playback frame timer.");
				const DWORD result = MsgWaitForMultipleObjectsEx(1, &m_timer, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
				if (result == WAIT_OBJECT_0 + 1) return false;
				if (result != WAIT_OBJECT_0) throw std::runtime_error("Could not wait for the playback frame timer.");
			}
		}

	private:
		// 描画側の空きを待つ。偽は入力が来たとき。待てない異常は例外を投げる。
		bool WaitForPresentSlot()
		{

			const auto waitBegin = Clock::now();
			const DWORD result = MsgWaitForMultipleObjectsEx(1, &m_presentReady, INFINITE,
				QS_ALLINPUT, MWMO_INPUTAVAILABLE);
			m_presentQueueWaitMs += std::chrono::duration<double, std::milli>(Clock::now() - waitBegin).count();
			if (result == WAIT_OBJECT_0 + 1) return false;
			if (result != WAIT_OBJECT_0) throw std::runtime_error("Could not wait for the presentation queue.");
			return true;
		}

		void UpdateDisplayMode()
		{
			const HMONITOR monitor = MonitorFromWindow(m_window, MONITOR_DEFAULTTONEAREST);
			if (monitor == m_monitor && m_modeRevision == g_displayModeRevision) return;
			m_monitor = monitor;
			m_modeRevision = g_displayModeRevision;
			m_refreshRemainder = 0;
			m_displayRefreshHz = 0;
			MONITORINFOEXW info{};
			info.cbSize = sizeof(info);
			DEVMODEW mode{};
			mode.dmSize = sizeof(mode);
			if (GetMonitorInfoW(monitor, &info) && EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode))
			{

				const UINT refreshHz = std::max(PlaybackRate, static_cast<UINT>(mode.dmDisplayFrequency));
				if (mode.dmDisplayFrequency >= PlaybackRate - 1 && refreshHz <= 4 * PlaybackRate)
					m_displayRefreshHz = refreshHz;
			}
		}

		using Clock = std::chrono::steady_clock;
		HWND m_window;
		HANDLE m_presentReady;
		HANDLE m_timer = nullptr;
		HANDLE m_playbackTask = nullptr;
		HMONITOR m_monitor = nullptr;
		unsigned m_modeRevision = 0;
		UINT m_displayRefreshHz = 0;
		UINT m_refreshRemainder = 0;
		UINT m_presentInterval = 1;
		bool m_usingDisplayPacing = false;
		Clock::time_point m_epoch = Clock::now();
		std::uint64_t m_nextFrame = 0;
		double m_deadlineLatenessMs = 0.0;
		double m_presentQueueWaitMs = 0.0;
	};
}

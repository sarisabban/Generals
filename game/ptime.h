/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	ptime.h: high resolution timing. Replaces QueryPerformanceCounter,
**	timeGetTime, GetTickCount and rdtsc.
*/
#pragma once
#ifndef PORT_PLATFORM_PTIME_H
#define PORT_PLATFORM_PTIME_H

#include <cstdint>
#include <chrono>
#include <thread>
#if defined(__x86_64__) || defined(_M_X64)
#	include <x86intrin.h>
#endif

namespace Platform {

/// Monotonic high resolution counter, in ticks of PerfFrequency().
inline int64_t PerfCounter()
{
	return std::chrono::duration_cast<std::chrono::nanoseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}

/// Ticks per second of PerfCounter().
inline int64_t PerfFrequency() { return 1000000000LL; }

/// Milliseconds since an arbitrary epoch (replaces timeGetTime / GetTickCount).
inline uint32_t Milliseconds()
{
	return (uint32_t)(PerfCounter() / 1000000LL);
}

/// Raw CPU cycle/tick counter for profiling only; never use for game logic.
inline uint64_t CycleCounter()
{
#if defined(__x86_64__) || defined(_M_X64)
	return __rdtsc();
#elif defined(__aarch64__)
	uint64_t v; __asm__ __volatile__("mrs %0, cntvct_el0" : "=r"(v)); return v;
#else
	return (uint64_t)PerfCounter();
#endif
}

/// Ticks per second of CycleCounter(), measured once.
uint64_t CycleFrequency();

inline void SleepMs(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

} // namespace Platform

#endif

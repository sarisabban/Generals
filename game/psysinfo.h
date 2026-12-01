/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	psysinfo.h: CPU, memory and OS information.
*/
#pragma once
#ifndef PORT_PLATFORM_PSYSINFO_H
#define PORT_PLATFORM_PSYSINFO_H

#include <cstdint>
#include <string>

namespace Platform {

/// Executes CPUID on x86-64. Returns false on other architectures.
bool Cpuid(uint32_t leaf, uint32_t &eax, uint32_t &ebx, uint32_t &ecx, uint32_t &edx);

struct MemoryInfo {
	uint64_t totalPhysical = 0;
	uint64_t availablePhysical = 0;
	uint64_t totalPage = 0;		///< swap / page file
	uint64_t availablePage = 0;
	uint64_t totalVirtual = 0;		///< address space available to the process
	uint64_t availableVirtual = 0;
};
MemoryInfo GetMemoryInfo();

struct OSInfo {
	unsigned major = 0, minor = 0, build = 0;
	std::string name;		///< "Windows", "macOS", "Linux"
	std::string extra;		///< kernel/build description
};
OSInfo GetOSInfo();

/// Minutes west of UTC (the sign convention of TIME_ZONE_INFORMATION::Bias).
int TimeZoneBiasMinutes();

/// Human readable CPU brand string.
std::string CpuName();

} // namespace Platform

#endif

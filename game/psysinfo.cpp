/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
*/
#include "psysinfo.h"
#include <cstring>
#include <ctime>
#include <cstdio>
#if defined(__x86_64__) || defined(_M_X64)
#	include <cpuid.h>
#endif
#if defined(_WIN32)
#	define WIN32_LEAN_AND_MEAN
#	include <windows.h>
#else
#	include <sys/utsname.h>
#	include <unistd.h>
#	include <sys/resource.h>
#endif
#if defined(__APPLE__)
#	include <sys/sysctl.h>
#	include <mach/mach.h>
#endif
#if defined(__linux__)
#	include <sys/sysinfo.h>
#endif

namespace Platform {

bool Cpuid(uint32_t leaf, uint32_t &eax, uint32_t &ebx, uint32_t &ecx, uint32_t &edx)
{
#if defined(__x86_64__) || defined(_M_X64)
	unsigned a, b, c, d;
	__cpuid_count(leaf, 0, a, b, c, d);
	eax = a; ebx = b; ecx = c; edx = d;
	return true;
#else
	(void)leaf; eax = ebx = ecx = edx = 0;
	return false;
#endif
}

MemoryInfo GetMemoryInfo()
{
	MemoryInfo m;
#if defined(_WIN32)
	MEMORYSTATUSEX s; s.dwLength = sizeof(s);
	if (GlobalMemoryStatusEx(&s)) {
		m.totalPhysical = s.ullTotalPhys; m.availablePhysical = s.ullAvailPhys;
		m.totalPage = s.ullTotalPageFile; m.availablePage = s.ullAvailPageFile;
		m.totalVirtual = s.ullTotalVirtual; m.availableVirtual = s.ullAvailVirtual;
	}
#elif defined(__APPLE__)
	uint64_t mem = 0; size_t len = sizeof(mem);
	sysctlbyname("hw.memsize", &mem, &len, nullptr, 0);
	m.totalPhysical = mem;
	vm_statistics64_data_t vm; mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
	if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&vm, &count) == KERN_SUCCESS)
		m.availablePhysical = (uint64_t)(vm.free_count + vm.inactive_count) * (uint64_t)sysconf(_SC_PAGESIZE);
	struct xsw_usage sw; len = sizeof(sw);
	if (sysctlbyname("vm.swapusage", &sw, &len, nullptr, 0) == 0) { m.totalPage = sw.xsu_total; m.availablePage = sw.xsu_avail; }
	m.totalVirtual = m.availableVirtual = (uint64_t)1 << 47;
#elif defined(__linux__)
	struct sysinfo si;
	if (sysinfo(&si) == 0) {
		m.totalPhysical = (uint64_t)si.totalram * si.mem_unit;
		m.availablePhysical = (uint64_t)(si.freeram + si.bufferram) * si.mem_unit;
		m.totalPage = (uint64_t)si.totalswap * si.mem_unit;
		m.availablePage = (uint64_t)si.freeswap * si.mem_unit;
	}
	m.totalVirtual = m.availableVirtual = (uint64_t)1 << 47;
#endif
	return m;
}

OSInfo GetOSInfo()
{
	OSInfo o;
#if defined(_WIN32)
	o.name = "Windows";
	// GetVersionEx lies on modern Windows; RtlGetVersion does not.
	typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOW *);
	OSVERSIONINFOW v; memset(&v, 0, sizeof(v)); v.dwOSVersionInfoSize = sizeof(v);
	if (HMODULE nt = GetModuleHandleW(L"ntdll.dll"))
		if (auto fn = (RtlGetVersionFn)(void *)GetProcAddress(nt, "RtlGetVersion")) fn(&v);
	o.major = v.dwMajorVersion; o.minor = v.dwMinorVersion; o.build = v.dwBuildNumber;
#else
	struct utsname u;
	if (uname(&u) == 0) {
		unsigned a = 0, b = 0, c = 0;
		sscanf(u.release, "%u.%u.%u", &a, &b, &c);
		o.major = a; o.minor = b; o.build = c;
		o.extra = std::string(u.sysname) + " " + u.release + " " + u.machine;
	}
#	if defined(__APPLE__)
	o.name = "macOS";
	char ver[64] = { 0 }; size_t len = sizeof(ver);
	if (sysctlbyname("kern.osproductversion", ver, &len, nullptr, 0) == 0) {
		unsigned a = 0, b = 0, c = 0;
		sscanf(ver, "%u.%u.%u", &a, &b, &c);
		o.major = a; o.minor = b; o.build = c;
	}
#	else
	o.name = "Linux";
#	endif
#endif
	return o;
}

int TimeZoneBiasMinutes()
{
	time_t now = time(nullptr);
	struct tm lt, gt;
#if defined(_WIN32)
	localtime_s(&lt, &now); gmtime_s(&gt, &now);
#else
	localtime_r(&now, &lt); gmtime_r(&now, &gt);
#endif
	lt.tm_isdst = 0; gt.tm_isdst = 0;
	return (int)(difftime(mktime(&gt), mktime(&lt)) / 60.0);
}

std::string CpuName()
{
#if defined(__x86_64__) || defined(_M_X64)
	uint32_t r[12]; uint32_t a, b, c, d;
	Cpuid(0x80000000u, a, b, c, d);
	if (a >= 0x80000004u) {
		for (uint32_t i = 0; i < 3; ++i) Cpuid(0x80000002u + i, r[i * 4], r[i * 4 + 1], r[i * 4 + 2], r[i * 4 + 3]);
		char s[49]; memcpy(s, r, 48); s[48] = 0;
		std::string out(s);
		while (!out.empty() && out.front() == ' ') out.erase(out.begin());
		return out;
	}
	return "x86-64";
#elif defined(__APPLE__)
	char s[256] = { 0 }; size_t len = sizeof(s);
	if (sysctlbyname("machdep.cpu.brand_string", s, &len, nullptr, 0) == 0) return s;
	return "ARM64";
#else
	return "ARM64";
#endif
}

} // namespace Platform

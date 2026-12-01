/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
*/
#include "pdynlib.h"
#include <string>
#include <strings.h>
#if defined(_WIN32)
#	define WIN32_LEAN_AND_MEAN
#	include <windows.h>
#else
#	include <dlfcn.h>
#	include <unistd.h>
#	if defined(__APPLE__)
#		include <mach-o/dyld.h>
#	endif
#endif

namespace Platform {

static std::string nativeName(const char *name)
{
	std::string n(name ? name : "");
	for (char &c : n) if (c == '\\') c = '/';
	std::string dir, base = n;
	size_t slash = n.rfind('/');
	if (slash != std::string::npos) { dir = n.substr(0, slash + 1); base = n.substr(slash + 1); }
	size_t dot = base.rfind('.');
	if (dot != std::string::npos && strcasecmp(base.c_str() + dot, ".dll") == 0) base = base.substr(0, dot);
#if defined(_WIN32)
	return dir + base + ".dll";
#elif defined(__APPLE__)
	return dir + "lib" + base + ".dylib";
#else
	return dir + "lib" + base + ".so";
#endif
}

#if !defined(_WIN32)
static std::string exeDir()
{
	char buf[4096] = { 0 };
#	if defined(__APPLE__)
	uint32_t n = sizeof(buf);
	if (_NSGetExecutablePath(buf, &n) != 0) return std::string();
#	else
	ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
	if (n <= 0) return std::string();
	buf[n] = 0;
#	endif
	std::string e(buf);
	size_t s = e.rfind('/');
	return s == std::string::npos ? std::string() : e.substr(0, s + 1);
}
#endif

void *LoadDynamicLibrary(const char *name)
{
	std::string lib = nativeName(name);
#if defined(_WIN32)
	return (void *)LoadLibraryA(lib.c_str());
#else
	if (lib.find('/') == std::string::npos) {
		std::string full = exeDir() + lib;
		if (void *h = dlopen(full.c_str(), RTLD_NOW | RTLD_LOCAL)) return h;
	}
	return dlopen(lib.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
}

void *GetDynamicSymbol(void *library, const char *symbol)
{
	if (!library) return nullptr;
#if defined(_WIN32)
	return (void *)GetProcAddress((HMODULE)library, symbol);
#else
	return dlsym(library, symbol);
#endif
}

bool FreeDynamicLibrary(void *library)
{
	if (!library) return false;
#if defined(_WIN32)
	return FreeLibrary((HMODULE)library) != 0;
#else
	return dlclose(library) == 0;
#endif
}

} // namespace Platform

/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
*/
#include "pdebug.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <csignal>

#if defined(_WIN32)
#	define WIN32_LEAN_AND_MEAN
#	include <windows.h>
#else
#	include <dlfcn.h>
#	include <execinfo.h>
#	include <unistd.h>
#	include <spawn.h>
#	include <sys/wait.h>
#	include <cxxabi.h>
extern char **environ;
#endif
#if defined(__APPLE__)
#	include <CoreFoundation/CoreFoundation.h>
#endif

namespace Platform {

#if defined(_WIN32)
static std::wstring widen(const std::string &s)
{
	int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
	std::wstring w(n > 0 ? n : 1, L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
	return w;
}
#endif

#if defined(__linux__)
// Runs a helper (zenity/kdialog) and returns its exit status, or -1.
static int runHelper(std::vector<std::string> args)
{
	std::vector<char *> argv;
	for (auto &a : args) argv.push_back(&a[0]);
	argv.push_back(nullptr);
	pid_t pid;
	if (posix_spawnp(&pid, argv[0], nullptr, nullptr, argv.data(), environ) != 0) return -1;
	int status = 0;
	if (waitpid(pid, &status, 0) < 0) return -1;
	if (!WIFEXITED(status)) return -1;
	return WEXITSTATUS(status);
}
#endif

MsgResult (*MessageBoxOverride)(const std::string &title, const std::string &text, MsgButtons buttons, MsgIcon icon) = nullptr;

MsgResult ShowMessageBox(const std::string &title, const std::string &text, MsgButtons buttons, MsgIcon icon)
{
	if (MessageBoxOverride)
		return MessageBoxOverride(title, text, buttons, icon);
#if defined(_WIN32)
	UINT flags = MB_TASKMODAL | MB_SETFOREGROUND;
	switch (buttons) {
	case MsgButtons::Ok: flags |= MB_OK; break;
	case MsgButtons::OkCancel: flags |= MB_OKCANCEL; break;
	case MsgButtons::YesNo: flags |= MB_YESNO; break;
	case MsgButtons::YesNoCancel: flags |= MB_YESNOCANCEL; break;
	case MsgButtons::AbortRetryIgnore: flags |= MB_ABORTRETRYIGNORE; break;
	case MsgButtons::RetryCancel: flags |= MB_RETRYCANCEL; break;
	}
	switch (icon) {
	case MsgIcon::Info: flags |= MB_ICONINFORMATION; break;
	case MsgIcon::Warning: flags |= MB_ICONWARNING; break;
	case MsgIcon::Error: flags |= MB_ICONERROR; break;
	case MsgIcon::Question: flags |= MB_ICONQUESTION; break;
	default: break;
	}
	switch (MessageBoxW(nullptr, widen(text).c_str(), widen(title).c_str(), flags)) {
	case IDOK: return MsgResult::Ok;
	case IDCANCEL: return MsgResult::Cancel;
	case IDYES: return MsgResult::Yes;
	case IDNO: return MsgResult::No;
	case IDABORT: return MsgResult::Abort;
	case IDRETRY: return MsgResult::Retry;
	case IDIGNORE: return MsgResult::Ignore;
	default: return MsgResult::Cancel;
	}
#elif defined(__APPLE__)
	static const char *labels[][3] = {
		{ "OK", nullptr, nullptr }, { "OK", "Cancel", nullptr }, { "Yes", "No", nullptr },
		{ "Yes", "No", "Cancel" }, { "Abort", "Retry", "Ignore" }, { "Retry", "Cancel", nullptr },
	};
	static const MsgResult results[][3] = {
		{ MsgResult::Ok }, { MsgResult::Ok, MsgResult::Cancel }, { MsgResult::Yes, MsgResult::No },
		{ MsgResult::Yes, MsgResult::No, MsgResult::Cancel }, { MsgResult::Abort, MsgResult::Retry, MsgResult::Ignore },
		{ MsgResult::Retry, MsgResult::Cancel },
	};
	const int b = (int)buttons;
	auto cf = [](const char *s) { return s ? CFStringCreateWithCString(nullptr, s, kCFStringEncodingUTF8) : nullptr; };
	CFStringRef t = cf(title.c_str()), m = cf(text.c_str());
	CFStringRef b0 = cf(labels[b][0]), b1 = cf(labels[b][1]), b2 = cf(labels[b][2]);
	CFOptionFlags level = icon == MsgIcon::Error ? kCFUserNotificationStopAlertLevel
		: icon == MsgIcon::Warning ? kCFUserNotificationCautionAlertLevel : kCFUserNotificationNoteAlertLevel;
	CFOptionFlags response = kCFUserNotificationDefaultResponse;
	CFUserNotificationDisplayAlert(0, level, nullptr, nullptr, nullptr, t, m, b0, b1, b2, &response);
	for (CFStringRef r : { t, m, b0, b1, b2 }) if (r) CFRelease(r);
	switch (response & 3) {
	case kCFUserNotificationAlternateResponse: return results[b][1];
	case kCFUserNotificationOtherResponse: return results[b][2];
	default: return results[b][0];
	}
#else
	// Linux: zenity / kdialog if the desktop has them, else stderr.
	fprintf(stderr, "[%s] %s\n", title.c_str(), text.c_str());
	const bool question = buttons != MsgButtons::Ok;
	const char *kind = icon == MsgIcon::Error ? "--error" : icon == MsgIcon::Warning ? "--warning" : "--info";
	if (getenv("DISPLAY") || getenv("WAYLAND_DISPLAY")) {
		int r = question ? runHelper({ "zenity", "--question", "--title", title, "--text", text })
		                 : runHelper({ "zenity", kind, "--title", title, "--text", text });
		if (r < 0) r = question ? runHelper({ "kdialog", "--title", title, "--yesno", text })
		                        : runHelper({ "kdialog", "--title", title, "--msgbox", text });
		if (r >= 0 && question) {
			const bool yes = (r == 0);
			switch (buttons) {
			case MsgButtons::OkCancel: return yes ? MsgResult::Ok : MsgResult::Cancel;
			case MsgButtons::AbortRetryIgnore: return yes ? MsgResult::Retry : MsgResult::Abort;
			case MsgButtons::RetryCancel: return yes ? MsgResult::Retry : MsgResult::Cancel;
			default: return yes ? MsgResult::Yes : MsgResult::No;
			}
		}
		if (r >= 0) return MsgResult::Ok;
	}
	switch (buttons) {
	case MsgButtons::YesNo: case MsgButtons::YesNoCancel: return MsgResult::Yes;
	case MsgButtons::AbortRetryIgnore: return MsgResult::Ignore;
	case MsgButtons::RetryCancel: return MsgResult::Cancel;
	default: return MsgResult::Ok;
	}
#endif
}

size_t CaptureStackTrace(void **frames, size_t maxFrames, size_t skip)
{
#if defined(_WIN32)
	return (size_t)CaptureStackBackTrace((DWORD)(skip + 1), (DWORD)maxFrames, frames, nullptr);
#else
	std::vector<void *> tmp(maxFrames + skip + 1);
	int n = backtrace(tmp.data(), (int)tmp.size());
	size_t first = skip + 1, out = 0;
	for (size_t i = first; i < (size_t)n && out < maxFrames; ++i) frames[out++] = tmp[i];
	return out;
#endif
}

std::string DescribeAddress(void *address)
{
	char buf[1024];
#if defined(_WIN32)
	HMODULE mod = nullptr;
	char name[MAX_PATH] = "?";
	if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)address, &mod))
		GetModuleFileNameA(mod, name, sizeof(name));
	const char *base = strrchr(name, '\\');
	snprintf(buf, sizeof(buf), "%p %s+0x%llx", address, base ? base + 1 : name,
		(unsigned long long)((const char *)address - (const char *)mod));
#else
	Dl_info info;
	if (dladdr(address, &info) && info.dli_sname) {
		int status = 0;
		char *dem = abi::__cxa_demangle(info.dli_sname, nullptr, nullptr, &status);
		const char *mod = info.dli_fname ? strrchr(info.dli_fname, '/') : nullptr;
		snprintf(buf, sizeof(buf), "%p %s + %lld (%s)", address, status == 0 && dem ? dem : info.dli_sname,
			(long long)((const char *)address - (const char *)info.dli_saddr), mod ? mod + 1 : "?");
		free(dem);
	} else {
		snprintf(buf, sizeof(buf), "%p", address);
	}
#endif
	return buf;
}

void DebugBreakNow()
{
#if defined(_WIN32)
	DebugBreak();
#elif defined(__clang__)
	__builtin_debugtrap();
#else
	__builtin_trap();
#endif
}


#if defined(_WIN32)
static LONG WINAPI CrashFilter(EXCEPTION_POINTERS *ep)
{
	fprintf(stderr, "[crash] exception 0x%08lx at %p\n", ep->ExceptionRecord->ExceptionCode, ep->ExceptionRecord->ExceptionAddress);
	void *frames[64];
	size_t n = CaptureStackTrace(frames, 64, 0);
	for (size_t i = 0; i < n; ++i) fprintf(stderr, "  #%zu %s\n", i, DescribeAddress(frames[i]).c_str());
	fflush(stderr);
	return EXCEPTION_EXECUTE_HANDLER;
}
void InstallCrashHandler() { SetUnhandledExceptionFilter(CrashFilter); }
#else
static void CrashSignal(int sig, siginfo_t *si, void *)
{
	fprintf(stderr, "[crash] signal %d, fault address %p\n", sig, si ? si->si_addr : nullptr);
	Dl_info self;
	if (dladdr((void *)&InstallCrashHandler, &self)) fprintf(stderr, "[crash] image base %p\n", self.dli_fbase);
	void *frames[64];
	int n = backtrace(frames, 64);
	for (int i = 1; i < n; ++i) fprintf(stderr, "  #%d %s\n", i - 1, DescribeAddress(frames[i]).c_str());
	fflush(stderr);
	signal(sig, SIG_DFL);
	raise(sig);
}
void InstallCrashHandler()
{
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = CrashSignal;
	sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
	sigemptyset(&sa.sa_mask);
	const int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
	for (int s : sigs) sigaction(s, &sa, nullptr);
}
#endif

} // namespace Platform

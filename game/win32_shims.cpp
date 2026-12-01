/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
*/
#include "compat.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <vector>
#if defined(__APPLE__)
#	include <sys/sysctl.h>
#	include <unistd.h>
#elif defined(__linux__)
#	include <fstream>
#	include <string>
#endif

DWORD GetCurrentThreadId()
{
	// Small, stable, non-zero per-thread ids (Win32 ids are 32-bit).
	static std::atomic<DWORD> next{ 1 };
	static thread_local DWORD id = next.fetch_add(1);
	return id;
}

bool IsDebuggerPresent()
{
#if defined(__APPLE__)
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, getpid() };
	struct kinfo_proc info; memset(&info, 0, sizeof(info));
	size_t size = sizeof(info);
	if (sysctl(mib, 4, &info, &size, nullptr, 0) != 0) return false;
	return (info.kp_proc.p_flag & P_TRACED) != 0;
#elif defined(__linux__)
	std::ifstream f("/proc/self/status");
	std::string line;
	while (std::getline(f, line))
		if (line.compare(0, 10, "TracerPid:") == 0) return atoi(line.c_str() + 10) != 0;
	return false;
#else
	return false;
#endif
}

int MultiByteToWideChar(UINT, DWORD, const char *in, int inLen, char16_t *out, int outLen)
{
	std::vector<char> tmp;
	if (inLen >= 0) { tmp.assign(in, in + inLen); tmp.push_back(0); in = tmp.data(); }
	// Size query: count code units.
	if (outLen == 0 || !out) {
		std::vector<char16_t> buf(strlen(in) * 2 + 2);
		size_t n = Port_Utf8ToUtf16(in, buf.data(), buf.size());
		return (int)n + (inLen < 0 ? 1 : 0);
	}
	// Like Win32: the converted units (plus the terminator when inLen == -1) are copied as far
	// as they fit; if they do not all fit the call fails (returns 0) but the buffer is still
	// filled. (Callers such as the chat code pass a buffer one short and terminate it themselves.)
	std::vector<char16_t> buf(strlen(in) * 2 + 2);
	size_t n = Port_Utf8ToUtf16(in, buf.data(), buf.size());
	size_t need = n + (inLen < 0 ? 1 : 0);
	size_t copy = need < (size_t)outLen ? need : (size_t)outLen;
	memcpy(out, buf.data(), copy * sizeof(char16_t));
	return need <= (size_t)outLen ? (int)need : 0;
}

int WideCharToMultiByte(UINT, DWORD, const char16_t *in, int inLen, char *out, int outLen, const char *, BOOL *usedDefault)
{
	if (usedDefault) *usedDefault = FALSE;
	std::vector<char16_t> tmp;
	if (inLen >= 0) { tmp.assign(in, in + inLen); tmp.push_back(0); in = tmp.data(); }
	if (outLen == 0 || !out) {
		std::vector<char> buf(wcslen(in) * 4 + 4);
		size_t n = Port_Utf16ToUtf8(in, buf.data(), buf.size());
		return (int)n + (inLen < 0 ? 1 : 0);
	}
	std::vector<char> buf(wcslen(in) * 4 + 4);
	size_t n = Port_Utf16ToUtf8(in, buf.data(), buf.size());
	size_t need = n + (inLen < 0 ? 1 : 0);
	size_t copy = need < (size_t)outLen ? need : (size_t)outLen;	// as Win32 (see above)
	memcpy(out, buf.data(), copy);
	return need <= (size_t)outLen ? (int)need : 0;
}

// =============================================================== files
#include "pfs.h"
#include <string>
#if !defined(_WIN32)
#	include <unistd.h>
#endif
#if defined(__APPLE__)
#	include <mach-o/dyld.h>
#endif

namespace {

struct FindState {
	std::vector<Platform::DirEntry> entries;
	size_t next = 0;
};

FILETIME toFileTime(int64_t unixSeconds)
{
	// 100ns intervals since 1601-01-01
	uint64_t t = ((uint64_t)unixSeconds + 11644473600ULL) * 10000000ULL;
	FILETIME ft; ft.dwLowDateTime = (DWORD)t; ft.dwHighDateTime = (DWORD)(t >> 32);
	return ft;
}

void fill(WIN32_FIND_DATA *d, const Platform::DirEntry &e)
{
	memset(d, 0, sizeof(*d));
	d->dwFileAttributes = e.isDirectory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
	d->ftCreationTime = d->ftLastAccessTime = d->ftLastWriteTime = toFileTime(e.modifiedTime);
	d->nFileSizeHigh = (DWORD)((uint64_t)e.size >> 32);
	d->nFileSizeLow = (DWORD)e.size;
	strncpy(d->cFileName, e.name.c_str(), MAX_PATH - 1);
}

} // namespace

HANDLE FindFirstFile(const char *pattern, WIN32_FIND_DATA *data)
{
	std::string p(pattern ? pattern : "");
	for (char &c : p) if (c == '\\') c = '/';
	size_t slash = p.rfind('/');
	std::string dir = slash == std::string::npos ? std::string(".") : p.substr(0, slash);
	std::string pat = slash == std::string::npos ? p : p.substr(slash + 1);
	if (dir.empty()) dir = "/";
	FindState *st = new FindState;
	st->entries = Platform::ListDirectory(dir.c_str(), pat.c_str());
	if (st->entries.empty()) { delete st; return INVALID_HANDLE_VALUE; }
	fill(data, st->entries[0]);
	st->next = 1;
	return (HANDLE)st;
}

BOOL FindNextFile(HANDLE h, WIN32_FIND_DATA *data)
{
	if (!h || h == INVALID_HANDLE_VALUE) return FALSE;
	FindState *st = (FindState *)h;
	if (st->next >= st->entries.size()) return FALSE;
	fill(data, st->entries[st->next++]);
	return TRUE;
}

BOOL FindClose(HANDLE h)
{
	if (!h || h == INVALID_HANDLE_VALUE) return FALSE;
	delete (FindState *)h;
	return TRUE;
}

DWORD GetFileAttributes(const char *path)
{
	if (!Platform::FileExists(path)) return INVALID_FILE_ATTRIBUTES;
	return Platform::IsDirectory(path) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}

BOOL DeleteFile(const char *path) { return Platform::DeleteFile(path) ? TRUE : FALSE; }
BOOL MoveFile(const char *from, const char *to) { return Platform::MoveFile(from, to) ? TRUE : FALSE; }

BOOL CopyFile(const char *from, const char *to, BOOL failIfExists)
{
	if (failIfExists && Platform::FileExists(to)) return FALSE;
	FILE *in = Platform::OpenFile(from, "rb");
	if (!in) return FALSE;
	FILE *out = Platform::OpenFile(to, "wb");
	if (!out) { fclose(in); return FALSE; }
	char buf[65536]; size_t n; bool ok = true;
	while ((n = fread(buf, 1, sizeof(buf), in)) > 0)
		if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
	fclose(in); fclose(out);
	return ok ? TRUE : FALSE;
}

BOOL CreateDirectory(const char *path, void *) { return Platform::CreateDirectory(path) ? TRUE : FALSE; }
BOOL RemoveDirectory(const char *path) { return Platform::RemoveDirectory(path) ? TRUE : FALSE; }

DWORD GetCurrentDirectory(DWORD size, char *buf)
{
	std::string d = Platform::GetCurrentDir();
	if (!buf || size <= d.size()) return (DWORD)d.size() + 1;
	memcpy(buf, d.c_str(), d.size() + 1);
	return (DWORD)d.size();
}

BOOL SetCurrentDirectory(const char *path) { return Platform::SetCurrentDir(path) ? TRUE : FALSE; }

DWORD GetModuleFileName(HMODULE, char *buf, DWORD size)
{
	std::string exe;
#if defined(__APPLE__)
	char tmp[4096]; uint32_t n = sizeof(tmp);
	if (_NSGetExecutablePath(tmp, &n) == 0) exe = tmp;
#elif defined(__linux__)
	char tmp[4096]; ssize_t n = readlink("/proc/self/exe", tmp, sizeof(tmp) - 1);
	if (n > 0) { tmp[n] = 0; exe = tmp; }
#endif
	if (!buf || !size) return 0;
	size_t n2 = exe.size() < size - 1 ? exe.size() : size - 1;
	memcpy(buf, exe.c_str(), n2); buf[n2] = 0;
	return (DWORD)n2;
}

#if !defined(_WIN32)	// the CRT has these on Windows
void _splitpath(const char *path, char *drive, char *dir, char *fname, char *ext)
{
	// Windows semantics: drive "C:", dir with trailing separator, ext with '.'.
	const char *p = path;
	if (drive) drive[0] = 0;
	if (p[0] && p[1] == ':') {
		if (drive) { drive[0] = p[0]; drive[1] = ':'; drive[2] = 0; }
		p += 2;
	}
	const char *lastSep = nullptr;
	for (const char *q = p; *q; ++q) if (*q == '\\' || *q == '/') lastSep = q;
	const char *base = lastSep ? lastSep + 1 : p;
	if (dir) {
		size_t n = lastSep ? (size_t)(base - p) : 0;
		if (n >= _MAX_DIR) n = _MAX_DIR - 1;
		memcpy(dir, p, n); dir[n] = 0;
	}
	const char *dot = strrchr(base, '.');
	if (!dot) dot = base + strlen(base);
	if (fname) {
		size_t n = (size_t)(dot - base);
		if (n >= _MAX_FNAME) n = _MAX_FNAME - 1;
		memcpy(fname, base, n); fname[n] = 0;
	}
	if (ext) {
		size_t n = strlen(dot);
		if (n >= _MAX_EXT) n = _MAX_EXT - 1;
		memcpy(ext, dot, n); ext[n] = 0;
	}
}

void _makepath(char *path, const char *drive, const char *dir, const char *fname, const char *ext)
{
	path[0] = 0;
	if (drive && *drive) { strcat(path, drive); if (drive[1] != ':') strcat(path, ":"); }
	if (dir && *dir) {
		strcat(path, dir);
		char last = dir[strlen(dir) - 1];
		if (last != '\\' && last != '/') strcat(path, "\\");
	}
	if (fname) strcat(path, fname);
	if (ext && *ext) { if (*ext != '.') strcat(path, "."); strcat(path, ext); }
}

char *_getcwd(char *buf, int size)
{
	std::string d = Platform::GetCurrentDir();
	if (!buf) return strdup(d.c_str());
	if ((int)d.size() >= size) return nullptr;
	memcpy(buf, d.c_str(), d.size() + 1);
	return buf;
}

int _chdir(const char *path) { return Platform::SetCurrentDir(path) ? 0 : -1; }
int _mkdir(const char *path) { return Platform::CreateDirectory(path) ? 0 : -1; }
int _rmdir(const char *path) { return Platform::RemoveDirectory(path) ? 0 : -1; }
int _unlink(const char *path) { return Platform::DeleteFile(path) ? 0 : -1; }
#endif

// =============================================================== <io.h>
#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>

int _open(const char *path, int flags, int mode)
{
	std::string p = Platform::ResolvePath(path);
	int fd = ::open(p.c_str(), flags, mode);
	if (fd >= 0 && (flags & (O_CREAT | O_TRUNC))) Platform::InvalidatePathCache();
	return fd;
}
int _close(int fd) { return ::close(fd); }
int _read(int fd, void *buf, unsigned int count) { return (int)::read(fd, buf, count); }
int _write(int fd, const void *buf, unsigned int count) { return (int)::write(fd, buf, count); }
long _lseek(int fd, long offset, int origin) { return (long)::lseek(fd, offset, origin); }
long _tell(int fd) { return (long)::lseek(fd, 0, SEEK_CUR); }
long _filelength(int fd) { struct stat st; return ::fstat(fd, &st) == 0 ? (long)st.st_size : -1L; }
int _access(const char *path, int mode)
{
	std::string p = Platform::ResolvePath(path);
	return ::access(p.c_str(), mode & 6);
}

#undef fopen
FILE *Port_fopen(const char *path, const char *mode)
{
	if (!path) return nullptr;
	FILE *f = Platform::OpenFile(path, mode);
	if (f && strchr(mode, 'r') == nullptr) Platform::InvalidatePathCache();	// a new file may have been created
	return f;
}
#endif

// =============================================================== dynamic libraries
#include "pdynlib.h"

static Port_ModuleHook g_moduleHook = nullptr;
void Port_SetModuleHook(Port_ModuleHook hook) { g_moduleHook = hook; }
HMODULE LoadLibrary(const char *name)
{
	HMODULE m = (HMODULE)Platform::LoadDynamicLibrary(name);
	if (m && g_moduleHook) g_moduleHook(m, TRUE);
	return m;
}
FARPROC GetProcAddress(HMODULE module, const char *symbol) { return (FARPROC)Platform::GetDynamicSymbol((void *)module, symbol); }
BOOL FreeLibrary(HMODULE module)
{
	if (module && g_moduleHook) g_moduleHook(module, FALSE);
	return Platform::FreeDynamicLibrary((void *)module) ? TRUE : FALSE;
}

// =============================================================== message boxes
#include "pdebug.h"

// also used by win32_gamewindow.cpp (MessageBoxA / MessageBoxW of the game)
int Port_Message_Box(const std::string &text, const std::string &caption, UINT type);
int Port_Message_Box(const std::string &text, const std::string &caption, UINT type)
{
	using namespace Platform;
	MsgButtons b = MsgButtons::Ok;
	switch (type & 0xF) {
	case MB_OKCANCEL: b = MsgButtons::OkCancel; break;
	case MB_ABORTRETRYIGNORE: b = MsgButtons::AbortRetryIgnore; break;
	case MB_YESNOCANCEL: b = MsgButtons::YesNoCancel; break;
	case MB_YESNO: b = MsgButtons::YesNo; break;
	case MB_RETRYCANCEL: b = MsgButtons::RetryCancel; break;
	default: break;
	}
	MsgIcon icon = MsgIcon::None;
	switch (type & 0xF0) {
	case MB_ICONERROR: icon = MsgIcon::Error; break;
	case MB_ICONQUESTION: icon = MsgIcon::Question; break;
	case MB_ICONWARNING: icon = MsgIcon::Warning; break;
	case MB_ICONINFORMATION: icon = MsgIcon::Info; break;
	default: break;
	}
	switch (ShowMessageBox(caption, text, b, icon)) {
	case MsgResult::Ok: return IDOK;
	case MsgResult::Cancel: return IDCANCEL;
	case MsgResult::Yes: return IDYES;
	case MsgResult::No: return IDNO;
	case MsgResult::Abort: return IDABORT;
	case MsgResult::Retry: return IDRETRY;
	case MsgResult::Ignore: return IDIGNORE;
	}
	return IDCANCEL;
}

// MessageBoxA / MessageBoxW: see win32_gamewindow.cpp (the tools get Port/Win32UI's)

void DebugBreak() { Platform::DebugBreakNow(); }

// =============================================================== memory / time
#include <ctime>
namespace { const size_t kGlobalHeader = 16; }

void *GlobalAlloc(UINT flags, size_t bytes)
{
	void *raw = nullptr;
#if defined(_WIN32)
	raw = _aligned_malloc(bytes + kGlobalHeader, 16);
#else
	if (posix_memalign(&raw, 16, bytes + kGlobalHeader) != 0) raw = nullptr;
#endif
	if (!raw) return nullptr;
	*(size_t *)raw = bytes;
	char *p = (char *)raw + kGlobalHeader;
	if (flags & GMEM_ZEROINIT) memset(p, 0, bytes);
	return p;
}

size_t GlobalSize(void *p) { return p ? *(size_t *)((char *)p - kGlobalHeader) : 0; }

void *GlobalFree(void *p)
{
	if (p) {
#if defined(_WIN32)
		_aligned_free((char *)p - kGlobalHeader);
#else
		free((char *)p - kGlobalHeader);
#endif
	}
	return nullptr;
}

static void Port_Fill_System_Time(SYSTEMTIME *t, bool local)
{
	// std::chrono rather than timespec_get, which msvcrt-based MinGW runtimes lack
	const auto since = std::chrono::system_clock::now().time_since_epoch();
	const long long ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(since).count();
	time_t now = (time_t)(ms / 1000);
	struct tm tmv;
#if defined(_WIN32)
	if (local) localtime_s(&tmv, &now); else gmtime_s(&tmv, &now);
#else
	if (local) localtime_r(&now, &tmv); else gmtime_r(&now, &tmv);
#endif
	t->wYear = (WORD)(tmv.tm_year + 1900);
	t->wMonth = (WORD)(tmv.tm_mon + 1);
	t->wDayOfWeek = (WORD)tmv.tm_wday;
	t->wDay = (WORD)tmv.tm_mday;
	t->wHour = (WORD)tmv.tm_hour;
	t->wMinute = (WORD)tmv.tm_min;
	t->wSecond = (WORD)tmv.tm_sec;
	t->wMilliseconds = (WORD)(ms % 1000);
}

void GetLocalTime(SYSTEMTIME *t) { Port_Fill_System_Time(t, true); }
void GetSystemTime(SYSTEMTIME *t) { Port_Fill_System_Time(t, false); }

// =============================================================== system information
#include "psysinfo.h"
#include <cerrno>

void GlobalMemoryStatus(MEMORYSTATUS *s)
{
	Platform::MemoryInfo m = Platform::GetMemoryInfo();
	s->dwLength = sizeof(*s);
	s->dwTotalPhys = (size_t)m.totalPhysical;
	s->dwAvailPhys = (size_t)m.availablePhysical;
	s->dwTotalPageFile = (size_t)m.totalPage;
	s->dwAvailPageFile = (size_t)m.availablePage;
	s->dwTotalVirtual = (size_t)m.totalVirtual;
	s->dwAvailVirtual = (size_t)m.availableVirtual;
	s->dwMemoryLoad = m.totalPhysical ? (DWORD)(100 - (m.availablePhysical * 100 / m.totalPhysical)) : 0;
}

BOOL GetVersionEx(OSVERSIONINFO *info)
{
	Platform::OSInfo os = Platform::GetOSInfo();
	info->dwMajorVersion = os.major;
	info->dwMinorVersion = os.minor;
	info->dwBuildNumber = os.build;
	info->dwPlatformId = VER_PLATFORM_WIN32_NT;
	strncpy(info->szCSDVersion, (os.name + " " + os.extra).c_str(), sizeof(info->szCSDVersion) - 1);
	info->szCSDVersion[sizeof(info->szCSDVersion) - 1] = 0;
	return TRUE;
}

DWORD FormatMessage(DWORD, const void *, DWORD id, DWORD, char *buffer, DWORD size, void *)
{
	if (!buffer || !size) return 0;
	strncpy(buffer, strerror((int)id), size - 1);
	buffer[size - 1] = 0;
	return (DWORD)strlen(buffer);
}

DWORD FormatMessageW(DWORD, const void *, DWORD id, DWORD, char16_t *buffer, DWORD size, void *)
{
	if (!buffer || !size) return 0;
	return (DWORD)Port_Utf8ToUtf16(strerror((int)id), buffer, size);
}

// the terminal game reads its keys itself (term.cpp) and draws no fonts
SHORT GetKeyState(int) { return 0; }
SHORT GetAsyncKeyState(int) { return 0; }
UINT GetDoubleClickTime() { return 500; }
HKL GetKeyboardLayout(DWORD) { return (HKL)(uintptr_t)0x0409; }

int AddFontResource(const char *) { return 1; }
BOOL RemoveFontResource(const char *) { return TRUE; }


// =============================================================== shell folders
static std::string Port_Known_Folder(int csidl)
{
	switch (csidl) {
	case CSIDL_DESKTOP:
	case CSIDL_DESKTOPDIRECTORY: return Platform::DesktopDir();
	case CSIDL_APPDATA:
	case CSIDL_LOCAL_APPDATA: return Platform::UserDataDir("");
	default:
		// PORT: "My Documents" holds the game's user data (saves, replays, maps,
		// Options.ini). It is Platform::DataRoot() (inside the game's own
		// folder, never the user's profile); PORT_USER_DIR overrides it (tests).
		if (const char *o = getenv("PORT_USER_DIR")) { Platform::CreateDirectory(o); return o; }
		return Platform::DocumentsDir();
	}
}

BOOL SHGetSpecialFolderPath(HWND, char *path, int csidl, BOOL create)
{
	std::string d = Port_Known_Folder(csidl);
	if (create) Platform::CreateDirectory(d.c_str());
	strncpy(path, d.c_str(), MAX_PATH - 1);
	path[MAX_PATH - 1] = 0;
	return TRUE;
}

// The "item id list" is simply a heap copy of the path.
HRESULT SHGetSpecialFolderLocation(HWND, int csidl, LPITEMIDLIST *pidl)
{
	*pidl = (LPITEMIDLIST)strdup(Port_Known_Folder(csidl).c_str());
	return S_OK;
}

BOOL SHGetPathFromIDList(LPCITEMIDLIST pidl, char *path)
{
	if (!pidl) return FALSE;
	strncpy(path, (const char *)pidl, MAX_PATH - 1);
	path[MAX_PATH - 1] = 0;
	return TRUE;
}

// =============================================================== user / machine names
#if !defined(_WIN32)
#	include <pwd.h>
#endif

static BOOL Port_Copy_Name(const std::string &v, char *buffer, unsigned long *size)
{
	if (!buffer || !size || *size == 0) return FALSE;
	if (v.size() + 1 > *size) { *size = (unsigned long)v.size() + 1; return FALSE; }
	memcpy(buffer, v.c_str(), v.size() + 1);
	*size = (unsigned long)v.size() + 1;
	return TRUE;
}

BOOL GetUserName(char *buffer, unsigned long *size)
{
	std::string name;
#if !defined(_WIN32)
	if (struct passwd *pw = getpwuid(getuid())) name = pw->pw_name;
#endif
	if (name.empty()) { const char *u = getenv("USER"); if (!u) u = getenv("USERNAME"); name = u ? u : "unknown"; }
	return Port_Copy_Name(name, buffer, size);
}

BOOL GetComputerName(char *buffer, unsigned long *size)
{
	char host[256] = { 0 };
#if !defined(_WIN32)
	gethostname(host, sizeof(host) - 1);
#else
	if (const char *c = getenv("COMPUTERNAME")) strncpy(host, c, sizeof(host) - 1);
#endif
	std::string name(host);
	size_t dot = name.find('.');
	if (dot != std::string::npos) name = name.substr(0, dot);	// "mymac.local" -> "mymac"
	if (name.empty()) name = "unknown";
	for (char &c : name) c = (char)toupper((unsigned char)c);	// NetBIOS names are upper case
	if (name.size() > MAX_COMPUTERNAME_LENGTH) name = name.substr(0, MAX_COMPUTERNAME_LENGTH);
	return Port_Copy_Name(name, buffer, size);
}

// =============================================================== threads / events / waits
#include <thread>
#include <condition_variable>
#include <memory>
#include <cstdarg>

namespace {

struct PortHandle {
	enum Kind { Thread, Event, Mutex } kind;
	std::recursive_timed_mutex mutex;	// Mutex kind
	std::mutex m;
	std::condition_variable cv;
	bool signaled = false;		// event state / thread finished
	bool manualReset = true;
	DWORD exitCode = STILL_ACTIVE;
	virtual ~PortHandle() {}
};

PortHandle *asHandle(HANDLE h) { return (h && h != INVALID_HANDLE_VALUE) ? (PortHandle *)h : nullptr; }

} // namespace

HANDLE CreateThread(void *, size_t, LPTHREAD_START_ROUTINE start, void *param, DWORD, unsigned long *threadId)
{
	auto *h = new PortHandle;
	h->kind = PortHandle::Thread;
	std::thread([h, start, param]() {
		DWORD code = start(param);
		std::lock_guard<std::mutex> lock(h->m);
		h->exitCode = code;
		h->signaled = true;
		h->cv.notify_all();
	}).detach();
	if (threadId) *threadId = 0;
	return (HANDLE)h;
}

BOOL TerminateThread(HANDLE, DWORD) { return TRUE; }

BOOL GetExitCodeThread(HANDLE th, DWORD *code)
{
	PortHandle *h = asHandle(th);
	if (!h || !code) return FALSE;
	std::lock_guard<std::mutex> lock(h->m);
	*code = h->exitCode;
	return TRUE;
}

BOOL SetThreadPriority(HANDLE, int) { return TRUE; }
int GetThreadPriority(HANDLE) { return THREAD_PRIORITY_NORMAL; }
HANDLE GetCurrentThread() { return (HANDLE)(intptr_t)-2; }

HANDLE CreateEvent(void *, BOOL manualReset, BOOL initialState, const char *)
{
	auto *h = new PortHandle;
	h->kind = PortHandle::Event;
	h->manualReset = manualReset != FALSE;
	h->signaled = initialState != FALSE;
	return (HANDLE)h;
}

BOOL SetEvent(HANDLE e)
{
	PortHandle *h = asHandle(e);
	if (!h) return FALSE;
	std::lock_guard<std::mutex> lock(h->m);
	h->signaled = true;
	h->cv.notify_all();
	return TRUE;
}

BOOL ResetEvent(HANDLE e)
{
	PortHandle *h = asHandle(e);
	if (!h) return FALSE;
	std::lock_guard<std::mutex> lock(h->m);
	h->signaled = false;
	return TRUE;
}

DWORD WaitForSingleObject(HANDLE handle, DWORD ms)
{
	PortHandle *h = asHandle(handle);
	if (!h) return WAIT_FAILED;
	if (h->kind == PortHandle::Mutex) {
		if (ms == INFINITE) { h->mutex.lock(); return WAIT_OBJECT_0; }
		return h->mutex.try_lock_for(std::chrono::milliseconds(ms)) ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
	}
	std::unique_lock<std::mutex> lock(h->m);
	auto ready = [h] { return h->signaled; };
	if (ms == INFINITE) h->cv.wait(lock, ready);
	else if (!h->cv.wait_for(lock, std::chrono::milliseconds(ms), ready)) return WAIT_TIMEOUT;
	if (h->kind == PortHandle::Event && !h->manualReset) h->signaled = false;
	return WAIT_OBJECT_0;
}

BOOL CloseHandle(HANDLE handle)
{
	// Thread handles may still be referenced by a running (abandoned) thread;
	// they are small, so they are intentionally not freed.
	PortHandle *h = asHandle(handle);
	if (!h) return FALSE;
	if (h->kind == PortHandle::Event || h->kind == PortHandle::Mutex) delete h;
	return TRUE;
}

HANDLE CreateMutex(void *, BOOL initialOwner, const char *)
{
	auto *h = new PortHandle;
	h->kind = PortHandle::Mutex;
	if (initialOwner) h->mutex.lock();
	return (HANDLE)h;
}

BOOL ReleaseMutex(HANDLE m)
{
	PortHandle *h = asHandle(m);
	if (!h || h->kind != PortHandle::Mutex) return FALSE;
	h->mutex.unlock();
	return TRUE;
}

// =============================================================== processes
#if !defined(_WIN32)
#	include <spawn.h>
#	include <sys/wait.h>
extern char **environ;
#endif

#if !defined(_WIN32)
intptr_t _spawnl(int mode, const char *path, const char *arg0, ...)
{
	std::vector<std::string> args;
	if (arg0) args.push_back(arg0);
	va_list ap; va_start(ap, arg0);
	for (const char *a = va_arg(ap, const char *); a; a = va_arg(ap, const char *)) args.push_back(a);
	va_end(ap);
	std::string exe = Platform::ResolvePath(path);
	if (!Platform::FileExists(exe.c_str())) {
		// "WorldBuilder.exe" -> "WorldBuilder" next to the game executable
		std::string base = exe;
		if (base.size() > 4 && strcasecmp(base.c_str() + base.size() - 4, ".exe") == 0) base.resize(base.size() - 4);
		char self[4096];
		if (GetModuleFileName(nullptr, self, sizeof(self))) {
			std::string dir(self);
			size_t sl = dir.rfind('/');
			if (sl != std::string::npos) base = dir.substr(0, sl + 1) + base.substr(base.rfind('/') == std::string::npos ? 0 : base.rfind('/') + 1);
		}
		exe = base;
	}
	std::vector<char *> argv;
	for (auto &a : args) argv.push_back(&a[0]);
	argv.push_back(nullptr);
	pid_t pid;
	if (posix_spawn(&pid, exe.c_str(), nullptr, nullptr, argv.data(), environ) != 0) return -1;
	if (mode == _P_WAIT) { int st = 0; waitpid(pid, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : -1; }
	return (intptr_t)pid;
}
#endif	// Windows: the CRT's _spawnl

// =============================================================== date formatting
int GetDateFormat(DWORD, DWORD flags, const SYSTEMTIME *date, const char *format, char *out, int outSize)
{
	SYSTEMTIME now;
	if (!date) { GetLocalTime(&now); date = &now; }
	std::string r;
	if (!format) {
		struct tm v; memset(&v, 0, sizeof(v));
		v.tm_year = date->wYear - 1900; v.tm_mon = date->wMonth - 1; v.tm_mday = date->wDay;
		char buf[128];
		strftime(buf, sizeof(buf), (flags & DATE_LONGDATE) ? "%A, %d %B %Y" : "%x", &v);
		r = buf;
	} else {
		for (const char *p = format; *p;) {
			char tmp[16];
			if (!strncmp(p, "yyyy", 4)) { snprintf(tmp, sizeof(tmp), "%04d", date->wYear); r += tmp; p += 4; }
			else if (!strncmp(p, "yy", 2)) { snprintf(tmp, sizeof(tmp), "%02d", date->wYear % 100); r += tmp; p += 2; }
			else if (!strncmp(p, "MM", 2)) { snprintf(tmp, sizeof(tmp), "%02d", date->wMonth); r += tmp; p += 2; }
			else if (*p == 'M') { snprintf(tmp, sizeof(tmp), "%d", date->wMonth); r += tmp; p += 1; }
			else if (!strncmp(p, "dd", 2)) { snprintf(tmp, sizeof(tmp), "%02d", date->wDay); r += tmp; p += 2; }
			else if (*p == 'd') { snprintf(tmp, sizeof(tmp), "%d", date->wDay); r += tmp; p += 1; }
			else r += *p++;
		}
	}
	if (!out || outSize <= 0) return (int)r.size() + 1;
	if ((int)r.size() + 1 > outSize) return 0;
	memcpy(out, r.c_str(), r.size() + 1);
	return (int)r.size() + 1;
}

// =============================================================== window geometry
// GetClientRect / GetWindowRect / ClientToScreen / ScreenToClient: see win32_gamewindow.cpp

// =============================================================== the window (the terminal game has none)
HCURSOR LoadCursorFromFile(const char *) { return NULL; }
HCURSOR SetCursor(HCURSOR) { return NULL; }
BOOL (*Port_GetCursorPosHook)(POINT *) = nullptr;
BOOL GetCursorPos(POINT *p) { p->x = 0; p->y = 0; return TRUE; }
BOOL SetCursorPos(int, int) { return TRUE; }
BOOL ClipCursor(const RECT *) { return TRUE; }
int ShowCursor(BOOL show) { return show ? 0 : -1; }
BOOL SetWindowText(HWND, const char *) { return TRUE; }
BOOL SetWindowTextW(HWND, const char16_t *) { return TRUE; }
BOOL GetClientRect(HWND, RECT *rect) { rect->left = 0; rect->top = 0; rect->right = 800; rect->bottom = 600; return TRUE; }
BOOL GetWindowRect(HWND hwnd, RECT *rect) { return GetClientRect(hwnd, rect); }
BOOL ClientToScreen(HWND, POINT *) { return TRUE; }
BOOL ScreenToClient(HWND, POINT *) { return TRUE; }
BOOL IsIconic(HWND) { return FALSE; }
void PostQuitMessage(int) {}

int Port_Message_Box(const std::string &text, const std::string &caption, UINT type);
int MessageBoxA(HWND, const char *text, const char *caption, UINT type)
{
	return Port_Message_Box(text ? text : "", caption ? caption : "", type);
}
int MessageBoxW(HWND, const char16_t *text, const char16_t *caption, UINT type)
{
	std::vector<char> t(text ? wcslen(text) * 4 + 1 : 1), c(caption ? wcslen(caption) * 4 + 1 : 1);
	t[0] = c[0] = 0;
	if (text) Port_Utf16ToUtf8(text, t.data(), t.size());
	if (caption) Port_Utf16ToUtf8(caption, c.data(), c.size());
	return Port_Message_Box(t.data(), c.data(), type);
}



// ---------------------------------------------------------------- registry
#include "psettings.h"
#include <sys/stat.h>
namespace {
struct PortRegKey { std::string path; };
bool isRoot(HKEY k) { return (uintptr_t)k >= 0x80000000u && (uintptr_t)k <= 0x80000006u; }
std::string regPath(HKEY root, const char *sub)
{
	std::string base = (root && !isRoot(root)) ? ((PortRegKey *)root)->path : std::string();
	if (sub && *sub) { if (!base.empty()) base += "\\"; base += sub; }
	return base;
}
}

LONG RegOpenKeyEx(HKEY root, const char *subKey, DWORD, DWORD, PHKEY result)
{
	std::string p = regPath(root, subKey);
	if (!Platform::Settings::KeyExists(p.c_str())) return ERROR_FILE_NOT_FOUND;
	*result = (HKEY)new PortRegKey{ p };
	return ERROR_SUCCESS;
}

LONG RegCreateKeyEx(HKEY root, const char *subKey, DWORD, const char *, DWORD, DWORD, void *, PHKEY result, DWORD *disposition)
{
	std::string p = regPath(root, subKey);
	bool existed = Platform::Settings::KeyExists(p.c_str());
	if (!existed) Platform::Settings::CreateKey(p.c_str());
	if (disposition) *disposition = existed ? 2 : 1;	// REG_OPENED_EXISTING_KEY / REG_CREATED_NEW_KEY
	*result = (HKEY)new PortRegKey{ p };
	return ERROR_SUCCESS;
}

LONG RegCreateKey(HKEY root, const char *subKey, PHKEY result) { return RegCreateKeyEx(root, subKey, 0, nullptr, 0, KEY_ALL_ACCESS, nullptr, result, nullptr); }

LONG RegQueryValueEx(HKEY key, const char *name, DWORD *, DWORD *type, BYTE *data, DWORD *size)
{
	if (!key || isRoot(key)) return ERROR_FILE_NOT_FOUND;
	const std::string &p = ((PortRegKey *)key)->path;
	const char *n = name ? name : "";
	uint32_t dw;
	std::string str;
	std::vector<uint8_t> bin;
	DWORD t;
	const void *src;
	DWORD need;
	if (Platform::Settings::GetDword(p.c_str(), n, dw)) { t = REG_DWORD; src = &dw; need = 4; }
	else if (Platform::Settings::GetString(p.c_str(), n, str)) { t = REG_SZ; src = str.c_str(); need = (DWORD)str.size() + 1; }
	else if (Platform::Settings::GetBinary(p.c_str(), n, bin)) { t = REG_BINARY; src = bin.data(); need = (DWORD)bin.size(); }
	else return ERROR_FILE_NOT_FOUND;
	if (type) *type = t;
	if (!size) return ERROR_SUCCESS;
	if (data && *size < need) { *size = need; return ERROR_MORE_DATA; }
	if (data) memcpy(data, src, need);
	*size = need;
	return ERROR_SUCCESS;
}

LONG RegSetValueEx(HKEY key, const char *name, DWORD, DWORD type, const BYTE *data, DWORD size)
{
	if (!key || isRoot(key)) return ERROR_FILE_NOT_FOUND;
	const std::string &p = ((PortRegKey *)key)->path;
	const char *n = name ? name : "";
	if (type == REG_DWORD && size >= 4) { uint32_t v; memcpy(&v, data, 4); Platform::Settings::SetDword(p.c_str(), n, v); }
	else if (type == REG_SZ) { std::string v((const char *)data, size); while (!v.empty() && v.back() == 0) v.pop_back(); Platform::Settings::SetString(p.c_str(), n, v); }
	else Platform::Settings::SetBinary(p.c_str(), n, data, size);
	return ERROR_SUCCESS;
}

LONG RegCloseKey(HKEY key)
{
	if (key && !isRoot(key)) delete (PortRegKey *)key;
	return ERROR_SUCCESS;
}

#if !defined(_WIN32)
int _chmod(const char *path, int mode)
{
	std::string p = Platform::ResolvePath(path);
	struct stat st;
	if (stat(p.c_str(), &st) != 0) return -1;
	mode_t m = st.st_mode;
	if (mode & 0x80 /*_S_IWRITE*/) m |= S_IWUSR; else m &= ~(mode_t)(S_IWUSR | S_IWGRP | S_IWOTH);
	return chmod(p.c_str(), m);
}
#endif

#ifndef PORT_OS_WINDOWS
// ---- _findfirst family over Platform::ListDirectory
#include "pfs.h"
#include <string>
#include <vector>
namespace {
struct CrtFindState { std::string dir; std::vector<Platform::DirEntry> entries; size_t pos = 0; };
bool CrtFillFind(CrtFindState *st, struct _finddata_t *d)
{
	if (st->pos >= st->entries.size()) return false;
	const Platform::DirEntry &e = st->entries[st->pos++];
	memset(d, 0, sizeof(*d));
	snprintf(d->name, sizeof(d->name), "%s", e.name.c_str());
	std::string full = st->dir.empty() ? e.name : st->dir + "/" + e.name;
	d->attrib = e.isDirectory ? _A_SUBDIR : _A_NORMAL;
	int64_t sz = e.isDirectory ? 0 : Platform::FileSize(full.c_str());
	d->size = sz < 0 ? 0 : (unsigned long)sz;
	int64_t t = Platform::FileModifiedTime(full.c_str());
	d->time_create = d->time_access = d->time_write = (time_t)(t < 0 ? 0 : t);
	return true;
}
} // namespace

intptr_t _findfirst(const char *pattern, struct _finddata_t *data)
{
	std::string p = pattern ? pattern : "*";
	for (char &c : p) if (c == '\\') c = '/';
	size_t slash = p.rfind('/');
	CrtFindState *st = new CrtFindState;
	st->dir = slash == std::string::npos ? std::string() : p.substr(0, slash);
	std::string mask = slash == std::string::npos ? p : p.substr(slash + 1);
	if (mask == "*.*") mask = "*";
	st->entries = Platform::ListDirectory(st->dir.empty() ? "." : st->dir.c_str(), mask.c_str());
	if (!CrtFillFind(st, data)) { delete st; errno = ENOENT; return -1; }
	return (intptr_t)st;
}

int _findnext(intptr_t handle, struct _finddata_t *data)
{
	if (handle == -1 || !handle) return -1;
	return CrtFillFind((CrtFindState *)handle, data) ? 0 : -1;
}

int _findclose(intptr_t handle)
{
	if (handle == -1 || !handle) return -1;
	delete (CrtFindState *)handle;
	return 0;
}
#endif

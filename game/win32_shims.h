/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	win32_shims.h: portable implementations of the small, pervasive Win32
**	calls the engine uses (timing, debug output, sleeping, thread ids, text
**	code-page conversion). They are thin wrappers over Port/Platform so the
**	original call sites can stay untouched.
**
**	Not used by Port/Platform backends that include the real <windows.h>
**	(they define PORT_PLATFORM_BACKEND).
*/
#pragma once
#ifndef PORT_COMPAT_WIN32_SHIMS_H
#define PORT_COMPAT_WIN32_SHIMS_H

#include "ptime.h"
#include "u16string.h"
#include <cerrno>
#include <cstdio>

#ifndef TRUE
#	define TRUE 1
#endif
#ifndef FALSE
#	define FALSE 0
#endif
#ifndef INFINITE
#	define INFINITE 0xFFFFFFFFu
#endif
#ifndef ERROR_SUCCESS
#	define ERROR_SUCCESS 0L
#endif

// --------------------------------------------------------------- timing
inline DWORD timeGetTime() { return Platform::Milliseconds(); }
inline DWORD GetTickCount() { return Platform::Milliseconds(); }
inline UINT timeBeginPeriod(UINT) { return 0; }
inline UINT timeEndPeriod(UINT) { return 0; }
inline BOOL QueryPerformanceCounter(LARGE_INTEGER *v) { v->QuadPart = Platform::PerfCounter(); return TRUE; }
inline BOOL QueryPerformanceFrequency(LARGE_INTEGER *v) { v->QuadPart = Platform::PerfFrequency(); return TRUE; }
inline void Sleep(DWORD ms) { Platform::SleepMs(ms); }

// --------------------------------------------------------------- threads / errors
DWORD GetCurrentThreadId();
inline DWORD GetLastError() { return (DWORD)errno; }

// --------------------------------------------------------------- debug output
inline void OutputDebugStringA(const char *s) { fputs(s, stderr); }
inline void OutputDebugString(const char *s) { fputs(s, stderr); }
inline void OutputDebugStringW(const char16_t *s) { fwprintf(stderr, u"%s", s); }
bool IsDebuggerPresent();

// --------------------------------------------------------------- text conversion
// All narrow text is treated as UTF-8 (the original used the ANSI code page).
#define CP_ACP   0
#define CP_OEMCP 1
#define CP_UTF8  65001
int MultiByteToWideChar(UINT codePage, DWORD flags, const char *in, int inLen, char16_t *out, int outLen);
int WideCharToMultiByte(UINT codePage, DWORD flags, const char16_t *in, int inLen, char *out, int outLen,
	const char *defaultChar, BOOL *usedDefault);

// --------------------------------------------------------------- files (Port/Platform/pfs)
#define FILE_ATTRIBUTE_READONLY  0x00000001
#define FILE_ATTRIBUTE_HIDDEN    0x00000002
#define FILE_ATTRIBUTE_DIRECTORY 0x00000010
#define FILE_ATTRIBUTE_ARCHIVE   0x00000020
#define FILE_ATTRIBUTE_NORMAL    0x00000080
#define INVALID_FILE_ATTRIBUTES  ((DWORD)-1)

typedef struct _WIN32_FIND_DATAA {
	DWORD dwFileAttributes;
	FILETIME ftCreationTime;
	FILETIME ftLastAccessTime;
	FILETIME ftLastWriteTime;
	DWORD nFileSizeHigh;
	DWORD nFileSizeLow;
	DWORD dwReserved0;
	DWORD dwReserved1;
	CHAR cFileName[MAX_PATH];
	CHAR cAlternateFileName[14];
} WIN32_FIND_DATAA, WIN32_FIND_DATA, *LPWIN32_FIND_DATA;

HANDLE FindFirstFile(const char *pattern, WIN32_FIND_DATA *data);
BOOL FindNextFile(HANDLE h, WIN32_FIND_DATA *data);
BOOL FindClose(HANDLE h);
DWORD GetFileAttributes(const char *path);
BOOL DeleteFile(const char *path);
BOOL MoveFile(const char *from, const char *to);
BOOL CopyFile(const char *from, const char *to, BOOL failIfExists);
BOOL CreateDirectory(const char *path, void *security);
BOOL RemoveDirectory(const char *path);
DWORD GetCurrentDirectory(DWORD size, char *buf);
BOOL SetCurrentDirectory(const char *path);
DWORD GetModuleFileName(HMODULE module, char *buf, DWORD size);

#ifdef PORT_OS_WINDOWS
// the CRT has these (and the <io.h> / <process.h> functions below)
#	include <direct.h>
#	include <io.h>
#	include <process.h>
#	include <stdlib.h>
#	include <fcntl.h>
#	include <sys/stat.h>
#else
void _splitpath(const char *path, char *drive, char *dir, char *fname, char *ext);
void _makepath(char *path, const char *drive, const char *dir, const char *fname, const char *ext);
char *_getcwd(char *buf, int size);
int _chdir(const char *path);
int _mkdir(const char *path);
int _rmdir(const char *path);
int _unlink(const char *path);
#endif

// --------------------------------------------------------------- <io.h> low-level I/O
#ifndef PORT_OS_WINDOWS
#	include <fcntl.h>
#	include <sys/stat.h>
#	define _O_RDONLY  O_RDONLY
#	define _O_WRONLY  O_WRONLY
#	define _O_RDWR    O_RDWR
#	define _O_APPEND  O_APPEND
#	define _O_CREAT   O_CREAT
#	define _O_TRUNC   O_TRUNC
#	define _O_EXCL    O_EXCL
#	define _O_TEXT    0
#	define _O_BINARY  0
#	define O_TEXT     0
#	define O_BINARY   0
#	define _S_IREAD   S_IRUSR
#	define _S_IWRITE  S_IWUSR
int _open(const char *path, int flags, int mode = 0644);	// resolves Windows-style paths
int _close(int fd);
int _read(int fd, void *buf, unsigned int count);
int _write(int fd, const void *buf, unsigned int count);
long _lseek(int fd, long offset, int origin);
long _tell(int fd);
long _filelength(int fd);
int _access(const char *path, int mode);
// fopen with Windows-style path resolution ('\\' separators, any letter case);
// the engine builds user-data paths with backslashes and opens them with fopen.
FILE *Port_fopen(const char *path, const char *mode);
#	define fopen(path, mode) Port_fopen(path, mode)
#endif

// --------------------------------------------------------------- dynamic libraries
// "Foo.dll" is mapped to libFoo.dylib (macOS) / libFoo.so (Linux) next to the executable.
typedef intptr_t (*FARPROC)();
HMODULE LoadLibrary(const char *name);
FARPROC GetProcAddress(HMODULE module, const char *symbol);
BOOL FreeLibrary(HMODULE module);
/// PORT: called after LoadLibrary loaded a module and before FreeLibrary unloads it
/// (the game hosts tool modules' windows through this, see Port/D3D8/toolhost.h).
typedef void (*Port_ModuleHook)(HMODULE module, BOOL loaded);
void Port_SetModuleHook(Port_ModuleHook hook);

// --------------------------------------------------------------- message boxes / windows
#define MB_OK                0x00000000u
#define MB_OKCANCEL          0x00000001u
#define MB_ABORTRETRYIGNORE  0x00000002u
#define MB_YESNOCANCEL       0x00000003u
#define MB_YESNO             0x00000004u
#define MB_RETRYCANCEL       0x00000005u
#define MB_ICONHAND          0x00000010u
#define MB_ICONERROR         MB_ICONHAND
#define MB_ICONSTOP          MB_ICONHAND
#define MB_ICONQUESTION      0x00000020u
#define MB_ICONEXCLAMATION   0x00000030u
#define MB_ICONWARNING       MB_ICONEXCLAMATION
#define MB_ICONASTERISK      0x00000040u
#define MB_ICONINFORMATION   MB_ICONASTERISK
#define MB_DEFBUTTON1        0x00000000u
#define MB_DEFBUTTON2        0x00000100u
#define MB_DEFBUTTON3        0x00000200u
#define MB_APPLMODAL         0x00000000u
#define MB_SYSTEMMODAL       0x00001000u
#define MB_TASKMODAL         0x00002000u
#define MB_SETFOREGROUND     0x00010000u
#define MB_TOPMOST           0x00040000u
#define IDOK     1
#define IDCANCEL 2
#define IDABORT  3
#define IDRETRY  4
#define IDIGNORE 5
#define IDYES    6
#define IDNO     7
int MessageBoxA(HWND owner, const char *text, const char *caption, UINT type);
int MessageBoxW(HWND owner, const char16_t *text, const char16_t *caption, UINT type);
inline int MessageBox(HWND owner, const char *text, const char *caption, UINT type) { return MessageBoxA(owner, text, caption, type); }

// Window management calls made from the engine before showing a dialog; the
// platform layer owns the real window, so these are harmless no-ops here.
#define SW_HIDE        0
#define SW_SHOWNORMAL  1
#define SW_SHOW        5
#define SW_MINIMIZE    6
#define SW_RESTORE     9
#define SWP_NOSIZE     0x0001u
#define SWP_NOMOVE     0x0002u
#define SWP_NOZORDER   0x0004u
#define HWND_TOP       ((HWND)0)
#define HWND_TOPMOST   ((HWND)(intptr_t)-1)
#define HWND_NOTOPMOST ((HWND)(intptr_t)-2)
#ifndef PORT_WIN32UI	// tools: Port/Win32UI implements the real window tree
inline BOOL ShowWindow(HWND, int) { return TRUE; }
inline BOOL SetWindowPos(HWND, HWND, int, int, int, int, UINT) { return TRUE; }
#endif

void DebugBreak();
#ifndef PORT_OS_WINDOWS
extern "C" void _exit(int status);
#endif

// --------------------------------------------------------------- memory / time
#define GMEM_FIXED     0x0000u
#define GMEM_ZEROINIT  0x0040u
#define GPTR           (GMEM_FIXED | GMEM_ZEROINIT)
/// 16-byte aligned; GlobalSize returns the requested size.
void *GlobalAlloc(UINT flags, size_t bytes);
size_t GlobalSize(void *p);
void *GlobalFree(void *p);
void GetLocalTime(SYSTEMTIME *t);
void GetSystemTime(SYSTEMTIME *t);

// --------------------------------------------------------------- critical sections
// Same lifecycle as Win32: storage only; InitializeCriticalSection constructs a
// recursive mutex in place and DeleteCriticalSection destroys it.
#include <mutex>
#include <new>
struct CRITICAL_SECTION { alignas(std::recursive_mutex) unsigned char storage[sizeof(std::recursive_mutex)]; };
typedef CRITICAL_SECTION *LPCRITICAL_SECTION;
inline std::recursive_mutex &Port_CS(CRITICAL_SECTION *c) { return *reinterpret_cast<std::recursive_mutex *>(c->storage); }
inline void InitializeCriticalSection(CRITICAL_SECTION *c) { new (c->storage) std::recursive_mutex(); }
inline void DeleteCriticalSection(CRITICAL_SECTION *c) { Port_CS(c).~recursive_mutex(); }
inline void EnterCriticalSection(CRITICAL_SECTION *c) { Port_CS(c).lock(); }
inline void LeaveCriticalSection(CRITICAL_SECTION *c) { Port_CS(c).unlock(); }
inline BOOL TryEnterCriticalSection(CRITICAL_SECTION *c) { return Port_CS(c).try_lock() ? TRUE : FALSE; }

// --------------------------------------------------------------- <sys/stat.h> names
#ifndef PORT_OS_WINDOWS
#	define _stat    stat
#	define _fstat   fstat
#	define _S_IFDIR S_IFDIR
#	define _S_IFREG S_IFREG
#	define _S_IFMT  S_IFMT
#endif

// --------------------------------------------------------------- input
#define VK_BACK     0x08
#define VK_TAB      0x09
#define VK_RETURN   0x0D
#define VK_SHIFT    0x10
#define VK_CONTROL  0x11
#define VK_MENU     0x12
#define VK_PAUSE    0x13
#define VK_CAPITAL  0x14
#define VK_ESCAPE   0x1B
#define VK_SPACE    0x20
#define VK_PRIOR    0x21
#define VK_NEXT     0x22
#define VK_END      0x23
#define VK_HOME     0x24
#define VK_LEFT     0x25
#define VK_UP       0x26
#define VK_RIGHT    0x27
#define VK_DOWN     0x28
#define VK_INSERT   0x2D
#define VK_DELETE   0x2E
#define VK_F1 0x70
#define VK_F2 0x71
#define VK_F3 0x72
#define VK_F4 0x73
#define VK_F5 0x74
#define VK_F6 0x75
#define VK_F7 0x76
#define VK_F8 0x77
#define VK_F9 0x78
#define VK_F10 0x79
#define VK_F11 0x7A
#define VK_F12 0x7B
#define VK_NUMLOCK 0x90
#define VK_SCROLL  0x91
/// Implemented by the platform keyboard backend (bit 0 = toggled, bit 15 = down).
SHORT GetKeyState(int virtualKey);
SHORT GetAsyncKeyState(int virtualKey);
UINT GetDoubleClickTime();
typedef struct PortHKL__ *HKL;
HKL GetKeyboardLayout(DWORD thread);	///< low word = Windows LANGID of the user's language

// --------------------------------------------------------------- system information
typedef struct _MEMORYSTATUS {
	DWORD dwLength;
	DWORD dwMemoryLoad;
	size_t dwTotalPhys;
	size_t dwAvailPhys;
	size_t dwTotalPageFile;
	size_t dwAvailPageFile;
	size_t dwTotalVirtual;
	size_t dwAvailVirtual;
} MEMORYSTATUS, *LPMEMORYSTATUS;
void GlobalMemoryStatus(MEMORYSTATUS *status);

#define VER_PLATFORM_WIN32s        0
#define VER_PLATFORM_WIN32_WINDOWS 1
#define VER_PLATFORM_WIN32_NT      2
typedef struct _OSVERSIONINFOA {
	DWORD dwOSVersionInfoSize;
	DWORD dwMajorVersion;
	DWORD dwMinorVersion;
	DWORD dwBuildNumber;
	DWORD dwPlatformId;
	CHAR szCSDVersion[128];
} OSVERSIONINFOA, OSVERSIONINFO, *LPOSVERSIONINFO;
BOOL GetVersionEx(OSVERSIONINFO *info);	///< always reports an NT-family system

#define FORMAT_MESSAGE_ALLOCATE_BUFFER 0x00000100u
#define FORMAT_MESSAGE_IGNORE_INSERTS  0x00000200u
#define FORMAT_MESSAGE_FROM_SYSTEM     0x00001000u
#define LANG_NEUTRAL 0x00
#define SUBLANG_DEFAULT 0x01
#define MAKELANGID(p, s) ((((WORD)(s)) << 10) | (WORD)(p))
/// FORMAT_MESSAGE_FROM_SYSTEM only: the text for an errno-style error code.
DWORD FormatMessage(DWORD flags, const void *source, DWORD messageId, DWORD languageId, char *buffer, DWORD size, void *args);
DWORD FormatMessageW(DWORD flags, const void *source, DWORD messageId, DWORD languageId, char16_t *buffer, DWORD size, void *args);

// --------------------------------------------------------------- fonts
/// Registers a font file (.ttf) for the text renderer; returns the number of fonts added.
int AddFontResource(const char *file);
BOOL RemoveFontResource(const char *file);

// --------------------------------------------------------------- window title
BOOL SetWindowText(HWND window, const char *text);
BOOL SetWindowTextW(HWND window, const char16_t *text);

// --------------------------------------------------------------- shell folders
#define CSIDL_DESKTOP          0x0000
#define CSIDL_PERSONAL         0x0005
#define CSIDL_APPDATA          0x001a
#define CSIDL_DESKTOPDIRECTORY 0x0010
#define CSIDL_LOCAL_APPDATA    0x001c
typedef struct PortITEMIDLIST__ *LPITEMIDLIST;
typedef const struct PortITEMIDLIST__ *LPCITEMIDLIST;
BOOL SHGetSpecialFolderPath(HWND owner, char *path, int csidl, BOOL create);
HRESULT SHGetSpecialFolderLocation(HWND owner, int csidl, LPITEMIDLIST *pidl);
BOOL SHGetPathFromIDList(LPCITEMIDLIST pidl, char *path);

// --------------------------------------------------------------- user / machine names
#define UNLEN 256
#define MAX_COMPUTERNAME_LENGTH 15
BOOL GetUserName(char *buffer, unsigned long *size);
BOOL GetComputerName(char *buffer, unsigned long *size);	///< truncated to 15 chars like Win32

// --------------------------------------------------------------- threads / events / waits
typedef DWORD (WINAPI *LPTHREAD_START_ROUTINE)(void *param);
#define WAIT_OBJECT_0   0x00000000u
#define WAIT_ABANDONED  0x00000080u
#define WAIT_TIMEOUT    0x00000102u
#define WAIT_FAILED     0xFFFFFFFFu
#define STILL_ACTIVE    0x00000103u
#define THREAD_PRIORITY_NORMAL 0
#define THREAD_PRIORITY_ABOVE_NORMAL 1
#define THREAD_PRIORITY_HIGHEST 2
#define THREAD_PRIORITY_TIME_CRITICAL 15
#define THREAD_PRIORITY_BELOW_NORMAL -1
#define THREAD_PRIORITY_LOWEST -2
HANDLE CreateThread(void *security, size_t stackSize, LPTHREAD_START_ROUTINE start, void *param, DWORD flags, unsigned long *threadId);
/// Cannot forcibly stop a thread portably: the thread is abandoned (detached).
BOOL TerminateThread(HANDLE thread, DWORD exitCode);
BOOL GetExitCodeThread(HANDLE thread, DWORD *exitCode);
BOOL SetThreadPriority(HANDLE thread, int priority);
int GetThreadPriority(HANDLE thread);
HANDLE GetCurrentThread();
HANDLE CreateEvent(void *security, BOOL manualReset, BOOL initialState, const char *name);
BOOL SetEvent(HANDLE event);
BOOL ResetEvent(HANDLE event);
DWORD WaitForSingleObject(HANDLE handle, DWORD milliseconds);
BOOL CloseHandle(HANDLE handle);

// ---- registry API over Platform::Settings (root keys share one namespace, like the game's registry.cpp)
#define KEY_READ  0x20019
#define KEY_WRITE 0x20006
#define KEY_ALL_ACCESS 0xF003F
#define REG_NONE 0
#define REG_SZ 1
#define REG_BINARY 3
#define REG_DWORD 4
#define REG_OPTION_NON_VOLATILE 0
#ifndef ERROR_FILE_NOT_FOUND
#	define ERROR_FILE_NOT_FOUND 2L
#endif
#define ERROR_MORE_DATA 234L
typedef HKEY *PHKEY;
LONG RegOpenKeyEx(HKEY root, const char *subKey, DWORD options, DWORD access, PHKEY result);
LONG RegCreateKeyEx(HKEY root, const char *subKey, DWORD reserved, const char *cls, DWORD options, DWORD access, void *security, PHKEY result, DWORD *disposition);
LONG RegCreateKey(HKEY root, const char *subKey, PHKEY result);
LONG RegQueryValueEx(HKEY key, const char *name, DWORD *reserved, DWORD *type, BYTE *data, DWORD *size);
LONG RegSetValueEx(HKEY key, const char *name, DWORD reserved, DWORD type, const BYTE *data, DWORD size);
LONG RegCloseKey(HKEY key);
#ifndef PORT_OS_WINDOWS
int _chmod(const char *path, int mode);
#endif
/// Minimised state of the game window (Platform::Window).
BOOL IsIconic(HWND window);
#define SEM_FAILCRITICALERRORS 0x0001
#define SEM_NOOPENFILEERRORBOX 0x8000
inline UINT SetErrorMode(UINT) { return 0; }
/// Recursive mutex usable with WaitForSingleObject (names are ignored: process-local).
HANDLE CreateMutex(void *security, BOOL initialOwner, const char *name);
BOOL ReleaseMutex(HANDLE mutex);

// --------------------------------------------------------------- processes
#ifndef PORT_OS_WINDOWS
#define _P_WAIT   0
#define _P_NOWAIT 1
/// Starts another program; "Foo.exe" also matches a native "Foo" next to the executable.
intptr_t _spawnl(int mode, const char *path, const char *arg0, ...);
#endif

// --------------------------------------------------------------- locale date formatting
#define LOCALE_SYSTEM_DEFAULT 0x0800
#define LOCALE_USER_DEFAULT   0x0400
#define DATE_SHORTDATE 0x00000001u
#define DATE_LONGDATE  0x00000002u
#define TIME_NOMINUTESORSECONDS 0x00000001u
#define TIME_NOSECONDS          0x00000002u
#define TIME_NOTIMEMARKER       0x00000004u
#define TIME_FORCE24HOURFORMAT  0x00000008u
/// Supports the picture elements yyyy yy MM M dd d (and DATE_SHORTDATE when format is NULL).
int GetDateFormat(DWORD locale, DWORD flags, const SYSTEMTIME *date, const char *format, char *out, int outSize);

// --------------------------------------------------------------- window geometry
#define GWL_STYLE   (-16)
#define GWL_EXSTYLE (-20)
/// Client area of the game window (the platform window has no Win32 frame).
BOOL GetClientRect(HWND window, RECT *rect);
BOOL GetWindowRect(HWND window, RECT *rect);
#ifndef PORT_WIN32UI	// tools: Port/Win32UI implements the real window tree
inline LONG GetWindowLong(HWND, int) { return 0; }
inline LONG SetWindowLong(HWND, int, LONG) { return 0; }
inline BOOL AdjustWindowRect(RECT *, DWORD, BOOL) { return TRUE; }
inline HWND GetDesktopWindow() { return (HWND)0; }
#endif
BOOL ClientToScreen(HWND window, POINT *point);
BOOL ScreenToClient(HWND window, POINT *point);

// --------------------------------------------------------------- BMP file structures
#pragma pack(push, 2)
typedef struct tagBITMAPFILEHEADER { WORD bfType; DWORD bfSize; WORD bfReserved1; WORD bfReserved2; DWORD bfOffBits; } BITMAPFILEHEADER;
#pragma pack(pop)
typedef struct tagBITMAPINFOHEADER {
	DWORD biSize; LONG biWidth; LONG biHeight; WORD biPlanes; WORD biBitCount; DWORD biCompression;
	DWORD biSizeImage; LONG biXPelsPerMeter; LONG biYPelsPerMeter; DWORD biClrUsed; DWORD biClrImportant;
} BITMAPINFOHEADER;
typedef struct tagRGBQUAD { BYTE rgbBlue, rgbGreen, rgbRed, rgbReserved; } RGBQUAD;
typedef struct tagBITMAPINFO { BITMAPINFOHEADER bmiHeader; RGBQUAD bmiColors[1]; } BITMAPINFO;
#define BI_RGB 0L
PORT_STATIC_ASSERT_SIZE(BITMAPFILEHEADER, 14);
PORT_STATIC_ASSERT_SIZE(BITMAPINFOHEADER, 40);
typedef UINT MMRESULT;
#define TIMERR_NOERROR 0

// --------------------------------------------------------------- window messages
// Platform events are translated into these messages for the original
// window-procedure logic (Win32Mouse etc.).
#define WM_POWERBROADCAST 0x0218
#define HTCLIENT 1
#define SC_SIZE 0xF000
#define SC_MOVE 0xF010
#define SC_MAXIMIZE 0xF030
#define SC_KEYMENU 0xF100
#define SC_MONITORPOWER 0xF170
#define SIZE_RESTORED 0
#define SIZE_MINIMIZED 1
#define SIZE_MAXIMIZED 2
/// Posts a Quit event to Platform::Window.
void PostQuitMessage(int exitCode);
#ifndef PORT_WIN32UI	// tools: Port/Win32UI implements the real window tree
inline LRESULT DefWindowProc(HWND, UINT, WPARAM, LPARAM) { return 0; }
#endif
#define WM_NULL           0x0000
#define WM_CREATE         0x0001
#define WM_DESTROY        0x0002
#define WM_MOVE           0x0003
#define WM_SIZE           0x0005
#define WM_ACTIVATE       0x0006
#define WM_SETFOCUS       0x0007
#define WM_KILLFOCUS      0x0008
#define WM_ENABLE         0x000A
#define WM_PAINT          0x000F
#define WM_CLOSE          0x0010
#define WM_QUERYENDSESSION 0x0011
#define WM_QUIT           0x0012
#define WM_ERASEBKGND     0x0014
#define WM_SHOWWINDOW     0x0018
#define WM_ACTIVATEAPP    0x001C
#define WM_SETCURSOR      0x0020
#define WM_MOUSEACTIVATE  0x0021
#define WM_GETMINMAXINFO  0x0024
#define WM_WINDOWPOSCHANGING 0x0046
#define WM_WINDOWPOSCHANGED  0x0047
#define WM_NCHITTEST      0x0084
#define WM_NCACTIVATE     0x0086
#define WM_KEYFIRST       0x0100
#define WM_KEYDOWN        0x0100
#define WM_KEYUP          0x0101
#define WM_CHAR           0x0102
#define WM_DEADCHAR       0x0103
#define WM_SYSKEYDOWN     0x0104
#define WM_SYSKEYUP       0x0105
#define WM_SYSCHAR        0x0106
#define WM_KEYLAST        0x0108
#define WM_IME_STARTCOMPOSITION 0x010D
#define WM_IME_ENDCOMPOSITION   0x010E
#define WM_IME_COMPOSITION      0x010F
#define WM_SYSCOMMAND     0x0112
#define WM_TIMER          0x0113
#define WM_MOUSEFIRST     0x0200
#define WM_MOUSEMOVE      0x0200
#define WM_LBUTTONDOWN    0x0201
#define WM_LBUTTONUP      0x0202
#define WM_LBUTTONDBLCLK  0x0203
#define WM_RBUTTONDOWN    0x0204
#define WM_RBUTTONUP      0x0205
#define WM_RBUTTONDBLCLK  0x0206
#define WM_MBUTTONDOWN    0x0207
#define WM_MBUTTONUP      0x0208
#define WM_MBUTTONDBLCLK  0x0209
#define WM_MOUSEWHEEL     0x020A
#define WM_MOUSELAST      0x020A
#define WM_IME_SETCONTEXT 0x0281
#define WM_IME_NOTIFY     0x0282
#define WM_IME_CHAR       0x0286
#define WM_USER           0x0400
#define WA_INACTIVE       0
#define WA_ACTIVE         1
#define WA_CLICKACTIVE    2
#define SC_KEYMENU        0xF100
#define SC_MONITORPOWER   0xF170
#define SC_SCREENSAVE     0xF140
#define MK_LBUTTON        0x0001
#define MK_RBUTTON        0x0002
#define MK_SHIFT          0x0004
#define MK_CONTROL        0x0008
#define MK_MBUTTON        0x0010
#define WHEEL_DELTA       120
#define PM_NOREMOVE       0x0000
#define PM_REMOVE         0x0001
#ifndef MAKELPARAM
#	define MAKELPARAM(l, h) ((LPARAM)(DWORD)MAKELONG(l, h))
#	define MAKEWPARAM(l, h) ((WPARAM)(DWORD)MAKELONG(l, h))
#endif
#define GET_X_LPARAM(lp) ((int)(short)LOWORD(lp))
#define GET_Y_LPARAM(lp) ((int)(short)HIWORD(lp))
#define GET_WHEEL_DELTA_WPARAM(wp) ((short)HIWORD(wp))

// --------------------------------------------------------------- cursors (Port/Platform/pwindow.h)
HCURSOR LoadCursorFromFile(const char *path);
HCURSOR SetCursor(HCURSOR cursor);
BOOL GetCursorPos(POINT *point);	///< client coordinates of the game window
/// Set by Port/Win32UI: its desktop's cursor (real or injected) answers GetCursorPos.
extern BOOL (*Port_GetCursorPosHook)(POINT *);
BOOL SetCursorPos(int x, int y);
BOOL ClipCursor(const RECT *rect);	///< non-null confines the cursor to the window
int ShowCursor(BOOL show);

// --------------------------------------------------------------- heaps
#define HEAP_ZERO_MEMORY 0x00000008
inline HANDLE GetProcessHeap() { return (HANDLE)(intptr_t)1; }
inline void *HeapAlloc(HANDLE, DWORD flags, size_t bytes) { return (flags & HEAP_ZERO_MEMORY) ? calloc(1, bytes) : malloc(bytes); }
inline void *HeapReAlloc(HANDLE, DWORD, void *p, size_t bytes) { return realloc(p, bytes); }
inline BOOL HeapFree(HANDLE, DWORD, void *p) { free(p); return TRUE; }

// --------------------------------------------------------------- drives (no CD drives are reported)
#define DRIVE_UNKNOWN 0
#define DRIVE_NO_ROOT_DIR 1
#define DRIVE_REMOVABLE 2
#define DRIVE_FIXED 3
#define DRIVE_REMOTE 4
#define DRIVE_CDROM 5
#define DRIVE_RAMDISK 6
inline UINT GetDriveType(const char *) { return DRIVE_NO_ROOT_DIR; }
inline BOOL GetVolumeInformation(const char *, char *, DWORD, DWORD *, DWORD *, DWORD *, char *, DWORD) { return FALSE; }


// ---- <io.h> directory search (_findfirst family), portable implementation
#ifndef PORT_OS_WINDOWS
#include <cstdint>
#include <ctime>
#define _A_NORMAL 0x00
#define _A_RDONLY 0x01
#define _A_HIDDEN 0x02
#define _A_SYSTEM 0x04
#define _A_SUBDIR 0x10
#define _A_ARCH   0x20
struct _finddata_t {
	unsigned attrib;
	time_t time_create, time_access, time_write;
	unsigned long size;
	char name[260];
};
intptr_t _findfirst(const char *pattern, struct _finddata_t *data);
int _findnext(intptr_t handle, struct _finddata_t *data);
int _findclose(intptr_t handle);
#endif

#endif

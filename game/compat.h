/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	compat.h: the single header that papers over MSVC6 / Win32 isms so the
**	original sources build with clang++ and g++ on Windows, macOS and Linux.
**	It must be safe to include from any translation unit, any number of times,
**	and must NOT include <windows.h>. Only Port/Platform/win32 may do that.
*/
#pragma once
#ifndef PORT_COMPAT_H
#define PORT_COMPAT_H

#if defined(_WIN32) && !defined(_USE_MATH_DEFINES)
#	define _USE_MATH_DEFINES	/* M_PI & co. from <cmath> (MinGW hides them in strict ISO mode) */
#endif
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <cctype>
#include <cwchar>
#include <climits>
#include <cmath>
#include <strings.h>
#include "u16string.h"
#if defined(__linux__)
/* glibc has no iswascii (BSD/MSVC extension) */
inline int iswascii(wint_t c) { return (unsigned)c < 0x80; }
#endif

/* ---------------------------------------------------------------- platform */
/* The original sources use "#ifdef WIN32" to select Win32 API code paths.
   MinGW predefines WIN32, so undefine it: engine code must take the portable
   path on every OS. Use PORT_OS_WINDOWS inside Port/ instead. */
#ifdef WIN32
#	undef WIN32
#endif
#if defined(_WIN32)
#	define PORT_OS_WINDOWS 1
#elif defined(__APPLE__)
#	define PORT_OS_MACOS 1
#elif defined(__linux__)
#	define PORT_OS_LINUX 1
#else
#	error "Unsupported platform"
#endif

#if defined(__x86_64__) || defined(_M_X64)
#	define PORT_CPU_X64 1
#elif defined(__aarch64__) || defined(_M_ARM64)
#	define PORT_CPU_ARM64 1
#else
#	error "Unsupported CPU (64-bit x86 or ARM required)"
#endif

/* ---------------------------------------------------- compiler keywords */
#ifndef __forceinline
#	define __forceinline inline __attribute__((always_inline))
#endif
#ifndef _inline
#	define _inline inline
#endif
#ifndef __inline
#	define __inline inline
#endif
#if !defined(PORT_OS_WINDOWS) || !defined(_MSC_VER)
#	ifndef __cdecl
#		define __cdecl
#	endif
#	ifndef _cdecl
#		define _cdecl
#	endif
#	ifndef __stdcall
#		define __stdcall
#	endif
#	ifndef _stdcall
#		define _stdcall
#	endif
#	ifndef __fastcall
#		define __fastcall
#	endif
#	ifndef WINAPI
#		define WINAPI
#	endif
#	ifndef CALLBACK
#		define CALLBACK
#	endif
#	ifndef APIENTRY
#		define APIENTRY
#	endif
#endif
#ifndef __int64
#	define __int64 long long
#endif
#ifndef _int64
#	define _int64 long long
#endif
#ifndef __int32
#	define __int32 int
#endif
#ifndef __int16
#	define __int16 short
#endif
#ifndef __int8
#	define __int8 char
#endif

#define PORT_DEBUG_BREAK() __builtin_trap()

/* --------------------------------------------- Win32 scalar typedefs */
/* All fixed width. These are the types the original code relies on;
   their sizes must equal the 32-bit Windows sizes so on-disk structs
   keep their layout. */
#ifndef PORT_HAVE_WIN32_TYPES
#define PORT_HAVE_WIN32_TYPES 1
typedef uint32_t DWORD;
typedef uint16_t WORD;
typedef uint8_t  BYTE;
typedef int32_t  BOOL;
typedef uint16_t USHORT;
typedef uint32_t UINT;
typedef int32_t  INT;
typedef uint32_t ULONG;
typedef int32_t  LONG;
typedef int16_t  SHORT;
typedef uint8_t  UCHAR;
typedef char     CHAR;
typedef float    FLOAT;
typedef const char *LPCSTR;
typedef char *LPSTR;
typedef void *LPVOID;
typedef const void *LPCVOID;
typedef DWORD *LPDWORD;
typedef BYTE *LPBYTE;
typedef long long LONGLONG;	/* Win32 __int64 (int64_t is long on LP64 Linux) */
typedef unsigned long long ULONGLONG;
typedef long long __time64_t;
typedef intptr_t  INT_PTR;
typedef uintptr_t UINT_PTR;
typedef intptr_t  LONG_PTR;
typedef uintptr_t ULONG_PTR;
typedef uintptr_t DWORD_PTR;
typedef UINT_PTR WPARAM;
typedef LONG_PTR LPARAM;
typedef LONG_PTR LRESULT;
typedef void *HANDLE;
typedef struct PortHWND__ *HWND;
typedef struct PortHINSTANCE__ *HINSTANCE;
typedef HINSTANCE HMODULE;
typedef struct PortHDC__ *HDC;
typedef struct PortHFONT__ *HFONT;
typedef struct PortHBITMAP__ *HBITMAP;
typedef struct PortHCURSOR__ *HCURSOR;
typedef struct PortHICON__ *HICON;
typedef struct PortHKEY__ *HKEY;
#	define HKEY_CLASSES_ROOT  ((HKEY)(uintptr_t)0x80000000)
#	define HKEY_CURRENT_USER  ((HKEY)(uintptr_t)0x80000001)
#	define HKEY_LOCAL_MACHINE ((HKEY)(uintptr_t)0x80000002)
typedef struct { LONG left, top, right, bottom; } RECT, *LPRECT;
typedef struct { LONG x, y; } POINT, *LPPOINT;
typedef struct { LONG cx, cy; } SIZE;
typedef union { struct { DWORD LowPart; LONG HighPart; } u; struct { DWORD LowPart; LONG HighPart; }; LONGLONG QuadPart; } LARGE_INTEGER;
typedef struct { DWORD dwLowDateTime, dwHighDateTime; } FILETIME;
typedef struct { WORD wYear, wMonth, wDayOfWeek, wDay, wHour, wMinute, wSecond, wMilliseconds; } SYSTEMTIME;
typedef int32_t HRESULT;
struct _EXCEPTION_POINTERS;
typedef struct _EXCEPTION_POINTERS EXCEPTION_POINTERS;
typedef EXCEPTION_POINTERS *LPEXCEPTION_POINTERS;
#	define S_OK ((HRESULT)0)
#	define S_FALSE ((HRESULT)1)
#	define SEVERITY_SUCCESS 0
#	define SEVERITY_ERROR 1
#	define FACILITY_ITF 4
#	define MAKE_HRESULT(sev, fac, code) ((HRESULT)(((uint32_t)(sev) << 31) | ((uint32_t)(fac) << 16) | ((uint32_t)(code))))
#	define SUCCEEDED(hr) (((HRESULT)(hr)) >= 0)
#	define FAILED(hr) (((HRESULT)(hr)) < 0)
#	define E_FAIL ((HRESULT)0x80004005)
#	define SUCCEEDED(hr) (((HRESULT)(hr)) >= 0)
#	define FAILED(hr) (((HRESULT)(hr)) < 0)
#	define INVALID_HANDLE_VALUE ((HANDLE)(intptr_t)-1)
#	define MAKELONG(a,b) ((LONG)(((WORD)((a)&0xffff)) | ((DWORD)((WORD)((b)&0xffff))) << 16))
#	define LOWORD(l) ((WORD)(((DWORD)(l)) & 0xffff))
#	define HIWORD(l) ((WORD)((((DWORD)(l)) >> 16) & 0xffff))
#	define LOBYTE(w) ((BYTE)(((DWORD)(w)) & 0xff))
#	define HIBYTE(w) ((BYTE)((((DWORD)(w)) >> 8) & 0xff))
#	define MAKEWORD(a,b) ((WORD)(((BYTE)(a)) | ((WORD)((BYTE)(b))) << 8))
#endif

#ifndef MAX_PATH
#	define MAX_PATH 260
#endif
#ifndef _MAX_PATH
#	define _MAX_PATH MAX_PATH
#endif
#ifndef _MAX_FNAME
#	define _MAX_FNAME 256
#endif
#ifndef _MAX_EXT
#	define _MAX_EXT 256
#endif
#ifndef _MAX_DIR
#	define _MAX_DIR 256
#endif
#ifndef _MAX_DRIVE
#	define _MAX_DRIVE 3
#endif

/* ---------------------------------------------------- Win32 macros */
#ifndef CONST
#	define CONST const
#endif
#ifndef IN
#	define IN
#endif
#ifndef OUT
#	define OUT
#endif
#ifndef VOID
#	define VOID void
#endif
#ifndef FAR
#	define FAR
#endif
#ifndef NEAR
#	define NEAR
#endif
#define ZeroMemory(p, n) memset((p), 0, (n))
#define FillMemory(p, n, v) memset((p), (v), (n))
#define CopyMemory(d, s, n) memcpy((d), (s), (n))
#define MoveMemory(d, s, n) memmove((d), (s), (n))
#ifndef RGB
#	define RGB(r,g,b) ((DWORD)(((BYTE)(r) | ((WORD)((BYTE)(g)) << 8)) | (((DWORD)(BYTE)(b)) << 16)))
#	define GetRValue(rgb) ((BYTE)(rgb))
#	define GetGValue(rgb) ((BYTE)(((WORD)(rgb)) >> 8))
#	define GetBValue(rgb) ((BYTE)((rgb) >> 16))
#endif
typedef const char *LPCTSTR;
typedef char *LPTSTR;
inline char *lstrcpy(char *d, const char *s) { return strcpy(d, s); }
inline char *lstrcpyn(char *d, const char *s, int n) { if (n <= 0) return d; strncpy(d, s, (size_t)n - 1); d[n - 1] = 0; return d; }
inline char *lstrcat(char *d, const char *s) { return strcat(d, s); }
inline int lstrlen(const char *s) { return s ? (int)strlen(s) : 0; }
inline int lstrcmp(const char *a, const char *b) { return strcmp(a, b); }
inline int lstrcmpi(const char *a, const char *b) { return strcasecmp(a, b); }
inline int MulDiv(int a, int b, int c) { return c ? (int)(((long long)a * b + (c / 2)) / c) : -1; }

/* ---------------------------------------------------- CRT name shims */
#ifndef PORT_OS_WINDOWS
#	define _stricmp  strcasecmp
#	define stricmp   strcasecmp
#	define _strnicmp strncasecmp
#	define strnicmp  strncasecmp
#	define _strcmpi  strcasecmp
#	define strcmpi   strcasecmp
#	define _snprintf Port_snprintf		// MSVC %ls / %S semantics (u16string.h)
#	define _vsnprintf Port_vsnprintf
#	define _strdup   strdup
#	define _isnan    std::isnan
#	define _finite   std::isfinite
#	define _alloca   __builtin_alloca
inline char *_strupr(char *s) { for (char *p = s; *p; ++p) *p = (char)toupper((unsigned char)*p); return s; }
inline char *_strlwr(char *s) { for (char *p = s; *p; ++p) *p = (char)tolower((unsigned char)*p); return s; }
#	define strupr _strupr
#	define strlwr _strlwr
#endif

#ifdef PORT_OS_WINDOWS
#	include <malloc.h>	/* _alloca */
#	include <float.h>	/* _isnan, _finite */
#endif

inline char *port_itoa(int value, char *buf, int radix)
{
	char tmp[66]; char *p = tmp; unsigned int v;
	bool neg = (radix == 10 && value < 0);
	v = neg ? (unsigned int)(-(long long)value) : (unsigned int)value;
	do { int d = (int)(v % (unsigned)radix); *p++ = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= (unsigned)radix; } while (v);
	char *o = buf; if (neg) *o++ = '-';
	while (p != tmp) *o++ = *--p;
	*o = 0; return buf;
}
#ifndef PORT_OS_WINDOWS
#	define itoa  port_itoa
#	define _itoa port_itoa
#endif

#ifndef __max
#	define __max(a,b) (((a) > (b)) ? (a) : (b))
#endif
#ifndef __min
#	define __min(a,b) (((a) < (b)) ? (a) : (b))
#endif

/* ---------------------------------------------------- bit/atomic intrinsics */
inline uint32_t port_rotl32(uint32_t v, int s) { s &= 31; return s ? (v << s) | (v >> (32 - s)) : v; }
inline uint32_t port_rotr32(uint32_t v, int s) { s &= 31; return s ? (v >> s) | (v << (32 - s)) : v; }
#ifndef PORT_OS_WINDOWS
#	define _rotl port_rotl32
#	define _rotr port_rotr32
#endif
// Windows too: kernel32's Interlocked* are declared by <windows.h> only, which
// the compatibility layer never includes.
inline LONG InterlockedIncrement(volatile LONG *p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
inline LONG InterlockedDecrement(volatile LONG *p) { return __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST); }
inline LONG InterlockedExchange(volatile LONG *p, LONG v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
inline LONG InterlockedExchangeAdd(volatile LONG *p, LONG v) { return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST); }
inline LONG InterlockedCompareExchange(volatile LONG *p, LONG x, LONG c) { __atomic_compare_exchange_n(p, &c, x, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return c; }
// MSVC code passes "long *" (32-bit there). On LP64 long is 64-bit; operate on it natively.
inline long InterlockedIncrement(volatile long *p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
inline long InterlockedDecrement(volatile long *p) { return __atomic_sub_fetch(p, 1, __ATOMIC_SEQ_CST); }
inline long InterlockedExchange(volatile long *p, long v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
inline long InterlockedExchangeAdd(volatile long *p, long v) { return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST); }


/* ---------------------------------------------------- <tchar.h> (ANSI build) */
/* On Windows too: the ANSI mapping, without <tchar.h> (its names depend on _UNICODE). */
#ifndef PORT_TCHAR_DEFINED
#define PORT_TCHAR_DEFINED 1
typedef char TCHAR;
#	define _T(x) x
#	define _TEXT(x) x
#	define _tcslen   strlen
#	define _tcsclen  strlen
#	define _tcscmp   strcmp
#	define _tcsicmp  strcasecmp
#	define _tcsncmp  strncmp
#	define _tcsnicmp strncasecmp
#	define _tcscpy   strcpy
#	define _tcsncpy  strncpy
#	define _tcscat   strcat
#	define _tcschr   strchr
#	define _tcsrchr  strrchr
#	define _tcsstr   strstr
#	define _tcstok   strtok
#	define _stprintf sprintf
#	define _vstprintf vsprintf
#	define _vsntprintf vsnprintf
#	define _tcstol   strtol
#	define _ttoi     atoi
#	define _tcsupr   _strupr
#	define _tcslwr   _strlwr
#	define _istspace isspace
#	define _istdigit isdigit
#	define _istalpha isalpha
#endif

/* ---------------------------------------------------- misc CRT */
#ifndef PORT_OS_WINDOWS
inline uint32_t _lrotl(uint32_t v, int s) { return port_rotl32(v, s); }
inline uint32_t _lrotr(uint32_t v, int s) { return port_rotr32(v, s); }
#endif

/* ---------------------------------------------------- layout checks */
#define PORT_STATIC_ASSERT_SIZE(T, N) static_assert(sizeof(T) == (N), "on-disk/wire layout of " #T " changed")

#ifndef PORT_PLATFORM_BACKEND
#	include "win32_shims.h"
#endif

/* ---------------------------------------------------- deterministic math */
/* sin/cos/atan2/pow/... are redirected to bit-identical implementations so the
   lockstep simulation matches across OSes (last; maps the libm names by macro) */
#include "detmath.h"

#endif /* PORT_COMPAT_H */

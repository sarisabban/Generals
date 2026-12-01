/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	u16string.h: the game's wide characters are UTF-16 code units on every
**	platform (WideChar / WCHAR == char16_t) so that .csf string tables, save
**	games, replays and network packets keep the original 2-byte layout.
**
**	This header provides char16_t overloads of the <wchar.h> functions the
**	original code calls. They are overloads (not macros) so wchar_t users
**	still reach the C library.
**
**	The printf family follows MSVC semantics, which the original code relies
**	on: in a wide format string %s and %c take WIDE arguments, while %S, %hs
**	and %hc take narrow ones. %ls / %lc are wide, as in standard C.
*/
#pragma once
#ifndef PORT_COMPAT_U16STRING_H
#define PORT_COMPAT_U16STRING_H

#include <cstddef>
#include <cstdarg>
#include <cstdio>
#include <cstdint>

typedef char16_t WCHAR;
typedef WCHAR *LPWSTR;
typedef const WCHAR *LPCWSTR;

size_t   wcslen(const char16_t *s);
char16_t *wcscpy(char16_t *d, const char16_t *s);
char16_t *wcsncpy(char16_t *d, const char16_t *s, size_t n);
char16_t *wcscat(char16_t *d, const char16_t *s);
char16_t *wcsncat(char16_t *d, const char16_t *s, size_t n);
int      wcscmp(const char16_t *a, const char16_t *b);
int      wcsncmp(const char16_t *a, const char16_t *b, size_t n);
int      _wcsicmp(const char16_t *a, const char16_t *b);
int      _wcsnicmp(const char16_t *a, const char16_t *b, size_t n);
inline int wcsicmp(const char16_t *a, const char16_t *b) { return _wcsicmp(a, b); }
inline int wcsnicmp(const char16_t *a, const char16_t *b, size_t n) { return _wcsnicmp(a, b, n); }
const char16_t *wcschr(const char16_t *s, char16_t c);
char16_t       *wcschr(char16_t *s, char16_t c);
const char16_t *wcsrchr(const char16_t *s, char16_t c);
char16_t       *wcsrchr(char16_t *s, char16_t c);
const char16_t *wcsstr(const char16_t *h, const char16_t *n);
char16_t       *wcsstr(char16_t *h, const char16_t *n);
const char16_t *wcspbrk(const char16_t *s, const char16_t *set);
char16_t       *wcspbrk(char16_t *s, const char16_t *set);
size_t   wcsspn(const char16_t *s, const char16_t *set);
size_t   wcscspn(const char16_t *s, const char16_t *set);
char16_t *wcstok(char16_t *s, const char16_t *delim, char16_t **state);
char16_t *wcstok(char16_t *s, const char16_t *delim);	// MSVC 2-arg form
char16_t *wcsdup(const char16_t *s);
inline char16_t *_wcsdup(const char16_t *s) { return wcsdup(s); }
long     wcstol(const char16_t *s, char16_t **end, int base);
double   wcstod(const char16_t *s, char16_t **end);
int      _wtoi(const char16_t *s);
char16_t *_itow(int value, char16_t *buf, int radix);
char16_t *_wcsupr(char16_t *s);
char16_t *_wcslwr(char16_t *s);
char16_t towupper16(char16_t c);
char16_t towlower16(char16_t c);

// MSVC-semantics formatted output into UTF-16. Returns the number of code
// units written (excluding the terminator), or -1 if truncated (like _vsnwprintf).
int _vsnwprintf(char16_t *buf, size_t count, const char16_t *fmt, va_list ap);
int _snwprintf(char16_t *buf, size_t count, const char16_t *fmt, ...);
// swprintf/vswprintf with an explicit count (ISO form) and MSVC's legacy
// unbounded form. Unbounded callers are assumed to have large enough buffers.
int vswprintf(char16_t *buf, size_t count, const char16_t *fmt, va_list ap);
int swprintf(char16_t *buf, size_t count, const char16_t *fmt, ...);
int swprintf(char16_t *buf, const char16_t *fmt, ...);
int fwprintf(FILE *f, const char16_t *fmt, ...);
/// Numeric/narrow conversions only (input and format are converted to UTF-8).
int vswscanf(const char16_t *in, const char16_t *fmt, va_list ap);
int swscanf(const char16_t *in, const char16_t *fmt, ...);

// Conversions. UTF-8 is used for all narrow <-> wide conversion on every OS
// (the original used the Windows ANSI code page via MultiByteToWideChar).
// Return the number of units written excluding the terminator; out is always
// terminated when outCount > 0.
size_t Port_Utf8ToUtf16(const char *in, char16_t *out, size_t outCount);
size_t Port_Utf16ToUtf8(const char16_t *in, char *out, size_t outCount);
/// Narrow printf with MSVC semantics for %ls / %S / %ws (UTF-16 strings, written as UTF-8);
/// C99 return value. Used for _vsnprintf / _snprintf off Windows.
int Port_vsnprintf(char *buf, size_t count, const char *fmt, va_list ap);
int Port_snprintf(char *buf, size_t count, const char *fmt, ...);

#endif

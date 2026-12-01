/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
*/
#include <string>	// (standard headers first: u16string.h renames the wide C functions)
#include <vector>
#include <cstdarg>
#include <cstdio>
#include "u16string.h"
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <cerrno>
#include <cmath>
#include <climits>

char16_t towupper16(char16_t c)
{
	if (c < 0x80) return (c >= 'a' && c <= 'z') ? (char16_t)(c - 32) : c;
	return (char16_t)std::towupper((wint_t)c);
}

char16_t towlower16(char16_t c)
{
	if (c < 0x80) return (c >= 'A' && c <= 'Z') ? (char16_t)(c + 32) : c;
	return (char16_t)std::towlower((wint_t)c);
}

size_t wcslen(const char16_t *s) { const char16_t *p = s; while (*p) ++p; return (size_t)(p - s); }
char16_t *wcscpy(char16_t *d, const char16_t *s) { char16_t *r = d; while ((*d++ = *s++)) {} return r; }
char16_t *wcsncpy(char16_t *d, const char16_t *s, size_t n)
{
	size_t i = 0;
	for (; i < n && s[i]; ++i) d[i] = s[i];
	for (; i < n; ++i) d[i] = 0;
	return d;
}
char16_t *wcscat(char16_t *d, const char16_t *s) { wcscpy(d + wcslen(d), s); return d; }
char16_t *wcsncat(char16_t *d, const char16_t *s, size_t n)
{
	char16_t *p = d + wcslen(d);
	while (n-- && *s) *p++ = *s++;
	*p = 0;
	return d;
}
int wcscmp(const char16_t *a, const char16_t *b)
{
	while (*a && *a == *b) { ++a; ++b; }
	return (int)*a - (int)*b;
}
int wcsncmp(const char16_t *a, const char16_t *b, size_t n)
{
	for (; n; --n, ++a, ++b) {
		if (*a != *b || !*a) return (int)*a - (int)*b;
	}
	return 0;
}
int _wcsicmp(const char16_t *a, const char16_t *b)
{
	for (;; ++a, ++b) {
		int ca = towlower16(*a), cb = towlower16(*b);
		if (ca != cb || !ca) return ca - cb;
	}
}
int _wcsnicmp(const char16_t *a, const char16_t *b, size_t n)
{
	for (; n; --n, ++a, ++b) {
		int ca = towlower16(*a), cb = towlower16(*b);
		if (ca != cb || !ca) return ca - cb;
	}
	return 0;
}
const char16_t *wcschr(const char16_t *s, char16_t c)
{
	for (;; ++s) { if (*s == c) return s; if (!*s) return nullptr; }
}
char16_t *wcschr(char16_t *s, char16_t c) { return const_cast<char16_t *>(wcschr((const char16_t *)s, c)); }
const char16_t *wcsrchr(const char16_t *s, char16_t c)
{
	const char16_t *r = nullptr;
	for (;; ++s) { if (*s == c) r = s; if (!*s) return r; }
}
char16_t *wcsrchr(char16_t *s, char16_t c) { return const_cast<char16_t *>(wcsrchr((const char16_t *)s, c)); }
const char16_t *wcsstr(const char16_t *h, const char16_t *n)
{
	if (!*n) return h;
	size_t ln = wcslen(n);
	for (; *h; ++h) if (*h == *n && wcsncmp(h, n, ln) == 0) return h;
	return nullptr;
}
char16_t *wcsstr(char16_t *h, const char16_t *n) { return const_cast<char16_t *>(wcsstr((const char16_t *)h, n)); }
const char16_t *wcspbrk(const char16_t *s, const char16_t *set)
{
	for (; *s; ++s) if (wcschr(set, *s)) return s;
	return nullptr;
}
char16_t *wcspbrk(char16_t *s, const char16_t *set) { return const_cast<char16_t *>(wcspbrk((const char16_t *)s, set)); }
size_t wcsspn(const char16_t *s, const char16_t *set) { size_t i = 0; while (s[i] && wcschr(set, s[i])) ++i; return i; }
size_t wcscspn(const char16_t *s, const char16_t *set) { size_t i = 0; while (s[i] && !wcschr(set, s[i])) ++i; return i; }
char16_t *wcstok(char16_t *s, const char16_t *delim, char16_t **state)
{
	if (!s) s = *state;
	if (!s) return nullptr;
	s += wcsspn(s, delim);
	if (!*s) { *state = nullptr; return nullptr; }
	char16_t *end = s + wcscspn(s, delim);
	if (*end) { *end = 0; *state = end + 1; } else *state = nullptr;
	return s;
}
char16_t *wcstok(char16_t *s, const char16_t *delim)
{
	static thread_local char16_t *state = nullptr;
	return wcstok(s, delim, &state);
}
char16_t *wcsdup(const char16_t *s)
{
	size_t n = wcslen(s) + 1;
	char16_t *d = (char16_t *)malloc(n * sizeof(char16_t));
	if (d) memcpy(d, s, n * sizeof(char16_t));
	return d;
}

// Narrow ASCII copy of a numeric prefix, used for number parsing.
static size_t narrowNumber(const char16_t *s, char *buf, size_t cap)
{
	size_t i = 0;
	while (i + 1 < cap && s[i] && s[i] < 0x80) { buf[i] = (char)s[i]; ++i; }
	buf[i] = 0;
	return i;
}
long wcstol(const char16_t *s, char16_t **end, int base)
{
	char buf[128]; narrowNumber(s, buf, sizeof(buf));
	char *e; long v = strtol(buf, &e, base);
	if (end) *end = const_cast<char16_t *>(s) + (e - buf);
	return v;
}
double wcstod(const char16_t *s, char16_t **end)
{
	char buf[128]; narrowNumber(s, buf, sizeof(buf));
	char *e; double v = strtod(buf, &e);
	if (end) *end = const_cast<char16_t *>(s) + (e - buf);
	return v;
}
int _wtoi(const char16_t *s) { return (int)wcstol(s, nullptr, 10); }
char16_t *_itow(int value, char16_t *buf, int radix)
{
	char tmp[66];
	char *p = tmp; unsigned int v; bool neg = (radix == 10 && value < 0);
	v = neg ? (unsigned int)(-(long long)value) : (unsigned int)value;
	do { int d = (int)(v % (unsigned)radix); *p++ = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= (unsigned)radix; } while (v);
	char16_t *o = buf; if (neg) *o++ = '-';
	while (p != tmp) *o++ = (char16_t)*--p;
	*o = 0;
	return buf;
}
char16_t *_wcsupr(char16_t *s) { for (char16_t *p = s; *p; ++p) *p = towupper16(*p); return s; }
char16_t *_wcslwr(char16_t *s) { for (char16_t *p = s; *p; ++p) *p = towlower16(*p); return s; }

// ------------------------------------------------------------------ UTF conversion
size_t Port_Utf8ToUtf16(const char *in, char16_t *out, size_t outCount)
{
	if (!outCount) return 0;
	size_t o = 0;
	const unsigned char *s = (const unsigned char *)in;
	while (*s && o + 1 < outCount) {
		uint32_t cp; int extra;
		if (*s < 0x80) { cp = *s++; extra = 0; }
		else if ((*s & 0xE0) == 0xC0) { cp = *s++ & 0x1F; extra = 1; }
		else if ((*s & 0xF0) == 0xE0) { cp = *s++ & 0x0F; extra = 2; }
		else if ((*s & 0xF8) == 0xF0) { cp = *s++ & 0x07; extra = 3; }
		else { cp = 0xFFFD; ++s; extra = 0; }
		for (; extra; --extra) {
			if ((*s & 0xC0) != 0x80) { cp = 0xFFFD; break; }
			cp = (cp << 6) | (*s++ & 0x3F);
		}
		if (cp >= 0x10000) {
			if (o + 2 >= outCount) break;
			cp -= 0x10000;
			out[o++] = (char16_t)(0xD800 + (cp >> 10));
			out[o++] = (char16_t)(0xDC00 + (cp & 0x3FF));
		} else {
			out[o++] = (char16_t)cp;
		}
	}
	out[o] = 0;
	return o;
}

size_t Port_Utf16ToUtf8(const char16_t *in, char *out, size_t outCount)
{
	if (!outCount) return 0;
	size_t o = 0;
	while (*in) {
		uint32_t cp = *in++;
		if (cp >= 0xD800 && cp < 0xDC00 && *in >= 0xDC00 && *in < 0xE000)
			cp = 0x10000 + ((cp - 0xD800) << 10) + (*in++ - 0xDC00);
		char tmp[4]; int n;
		if (cp < 0x80) { tmp[0] = (char)cp; n = 1; }
		else if (cp < 0x800) { tmp[0] = (char)(0xC0 | (cp >> 6)); tmp[1] = (char)(0x80 | (cp & 0x3F)); n = 2; }
		else if (cp < 0x10000) { tmp[0] = (char)(0xE0 | (cp >> 12)); tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[2] = (char)(0x80 | (cp & 0x3F)); n = 3; }
		else { tmp[0] = (char)(0xF0 | (cp >> 18)); tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F)); tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); tmp[3] = (char)(0x80 | (cp & 0x3F)); n = 4; }
		if (o + (size_t)n >= outCount) break;
		for (int i = 0; i < n; ++i) out[o++] = tmp[i];
	}
	out[o] = 0;
	return o;
}

// ------------------------------------------------------------------ printf engine
namespace {

struct Out {
	char16_t *buf; size_t cap; size_t len; bool overflow;
	FILE *file;
	void put(char16_t c)
	{
		if (file) {
			char tmp[4]; char16_t s[2] = { c, 0 };
			size_t n = Port_Utf16ToUtf8(s, tmp, sizeof(tmp));
			fwrite(tmp, 1, n, file);
			++len;
			return;
		}
		if (len + 1 < cap) buf[len] = c; else overflow = true;
		++len;
	}
	void putNarrow(const char *s, size_t n) { for (size_t i = 0; i < n; ++i) put((char16_t)(unsigned char)s[i]); }
};

void pad(Out &o, int count, char16_t c) { while (count-- > 0) o.put(c); }

int format(Out &o, const char16_t *fmt, va_list ap)
{
	while (*fmt) {
		if (*fmt != '%') { o.put(*fmt++); continue; }
		++fmt;
		if (*fmt == '%') { o.put('%'); ++fmt; continue; }

		// flags
		char flags[8]; int nf = 0; bool left = false;
		while (*fmt == '-' || *fmt == '+' || *fmt == ' ' || *fmt == '#' || *fmt == '0') {
			if (*fmt == '-') left = true;
			if (nf < 6) flags[nf++] = (char)*fmt;
			++fmt;
		}
		flags[nf] = 0;
		int width = -1, prec = -1;
		if (*fmt == '*') { width = va_arg(ap, int); if (width < 0) { left = true; width = -width; } ++fmt; }
		else if (*fmt >= '0' && *fmt <= '9') { width = 0; while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0'); }
		if (*fmt == '.') {
			++fmt; prec = 0;
			if (*fmt == '*') { prec = va_arg(ap, int); ++fmt; }
			else while (*fmt >= '0' && *fmt <= '9') prec = prec * 10 + (*fmt++ - '0');
		}
		// length
		enum { L_NONE, L_H, L_HH, L_L, L_LL, L_Z, L_BIGL } len = L_NONE;
		for (;;) {
			if (*fmt == 'h') { len = (len == L_H) ? L_HH : L_H; ++fmt; }
			else if (*fmt == 'l') { len = (len == L_L) ? L_LL : L_L; ++fmt; }
			else if (*fmt == 'L') { len = L_BIGL; ++fmt; }
			else if (*fmt == 'w') { len = L_L; ++fmt; }	// MSVC: %ws / %wc = wide
			else if (*fmt == 'z' || *fmt == 't' || *fmt == 'j') { len = L_Z; ++fmt; }
			else if (*fmt == 'I' && fmt[1] == '6' && fmt[2] == '4') { len = L_LL; fmt += 3; }
			else if (*fmt == 'I' && fmt[1] == '3' && fmt[2] == '2') { len = L_NONE; fmt += 3; }
			else if (*fmt == 'I') { len = L_Z; ++fmt; }
			else break;
		}
		char16_t conv = *fmt ? *fmt++ : 0;

		// Build a narrow spec for numeric conversions and let the C library format.
		char spec[32]; char *sp = spec; *sp++ = '%';
		for (int i = 0; i < nf; ++i) *sp++ = flags[i];
		if (width >= 0) sp += snprintf(sp, 12, "%d", width);
		if (prec >= 0) sp += snprintf(sp, 12, ".%d", prec);

		char nbuf[512]; int n = 0;
		switch (conv) {
		case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': {
			const char *lm = "";
			if (len == L_LL) lm = "ll"; else if (len == L_L) lm = "l"; else if (len == L_Z) lm = "z";
			else if (len == L_H) lm = "h"; else if (len == L_HH) lm = "hh";
			sp += snprintf(sp, 4, "%s", lm); *sp++ = (char)conv; *sp = 0;
			if (len == L_LL) n = snprintf(nbuf, sizeof(nbuf), spec, va_arg(ap, long long));
			else if (len == L_L) n = snprintf(nbuf, sizeof(nbuf), spec, va_arg(ap, long));
			else if (len == L_Z) n = snprintf(nbuf, sizeof(nbuf), spec, va_arg(ap, size_t));
			else n = snprintf(nbuf, sizeof(nbuf), spec, va_arg(ap, int));
			o.putNarrow(nbuf, (size_t)(n < 0 ? 0 : (n < (int)sizeof(nbuf) ? n : (int)sizeof(nbuf) - 1)));
			break;
		}
		case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
			if (len == L_BIGL) { *sp++ = 'L'; }
			*sp++ = (char)conv; *sp = 0;
			if (len == L_BIGL) n = snprintf(nbuf, sizeof(nbuf), spec, va_arg(ap, long double));
			else n = snprintf(nbuf, sizeof(nbuf), spec, va_arg(ap, double));
			o.putNarrow(nbuf, (size_t)(n < 0 ? 0 : (n < (int)sizeof(nbuf) ? n : (int)sizeof(nbuf) - 1)));
			break;
		}
		case 'p': {
			n = snprintf(nbuf, sizeof(nbuf), "%p", va_arg(ap, void *));
			o.putNarrow(nbuf, (size_t)(n < 0 ? 0 : n));
			break;
		}
		case 'c': case 'C': {
			// MSVC wide printf: %c wide, %C / %hc narrow, %lc wide
			bool narrow = (conv == 'C' && len != L_L) || len == L_H;
			char16_t ch = narrow ? (char16_t)(unsigned char)va_arg(ap, int) : (char16_t)va_arg(ap, int);
			if (!left) pad(o, width - 1, ' ');
			o.put(ch);
			if (left) pad(o, width - 1, ' ');
			break;
		}
		case 's': case 'S': {
			bool narrow = (conv == 'S' && len != L_L) || len == L_H;
			if (narrow) {
				const char *s = va_arg(ap, const char *);
				if (!s) s = "(null)";
				size_t l = strlen(s); if (prec >= 0 && (size_t)prec < l) l = (size_t)prec;
				if (!left) pad(o, width - (int)l, ' ');
				o.putNarrow(s, l);
				if (left) pad(o, width - (int)l, ' ');
			} else {
				const char16_t *s = va_arg(ap, const char16_t *);
				static const char16_t nul[] = u"(null)";
				if (!s) s = nul;
				size_t l = wcslen(s); if (prec >= 0 && (size_t)prec < l) l = (size_t)prec;
				if (!left) pad(o, width - (int)l, ' ');
				for (size_t i = 0; i < l; ++i) o.put(s[i]);
				if (left) pad(o, width - (int)l, ' ');
			}
			break;
		}
		case 'n': {
			int *p = va_arg(ap, int *);
			if (p) *p = (int)o.len;
			break;
		}
		default:
			if (conv) o.put(conv);
			break;
		}
	}
	return (int)o.len;
}

} // namespace

int _vsnwprintf(char16_t *buf, size_t count, const char16_t *fmt, va_list ap)
{
	Out o{ buf, count, 0, false, nullptr };
	va_list cp; va_copy(cp, ap);
	format(o, fmt, cp);
	va_end(cp);
	if (count) buf[o.len < count ? o.len : count - 1] = 0;
	// MSVC: returns -1 if the output (without terminator) did not fit.
	if (o.len >= count) {
		// _vsnwprintf does not terminate when the output exactly fills the buffer;
		// we always terminate, which is strictly safer.
		return o.len == count ? (int)count : -1;
	}
	return (int)o.len;
}

int _snwprintf(char16_t *buf, size_t count, const char16_t *fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	int r = _vsnwprintf(buf, count, fmt, ap);
	va_end(ap);
	return r;
}

int vswprintf(char16_t *buf, size_t count, const char16_t *fmt, va_list ap)
{
	int r = _vsnwprintf(buf, count, fmt, ap);
	return (r < 0 || (size_t)r >= count) ? -1 : r;
}

int swprintf(char16_t *buf, size_t count, const char16_t *fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	int r = vswprintf(buf, count, fmt, ap);
	va_end(ap);
	return r;
}

int swprintf(char16_t *buf, const char16_t *fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	int r = _vsnwprintf(buf, (size_t)INT_MAX, fmt, ap);
	va_end(ap);
	return r;
}

int fwprintf(FILE *f, const char16_t *fmt, ...)
{
	Out o{ nullptr, 0, 0, false, f };
	va_list ap; va_start(ap, fmt);
	format(o, fmt, ap);
	va_end(ap);
	return (int)o.len;
}

int vswscanf(const char16_t *in, const char16_t *fmt, va_list ap)
{
	char inBuf[1024], fmtBuf[256];
	Port_Utf16ToUtf8(in, inBuf, sizeof(inBuf));
	Port_Utf16ToUtf8(fmt, fmtBuf, sizeof(fmtBuf));
	return vsscanf(inBuf, fmtBuf, ap);
}

int swscanf(const char16_t *in, const char16_t *fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	int r = vswscanf(in, fmt, ap);
	va_end(ap);
	return r;
}

// ------------------------------------------------------------------ narrow printf
// MSVC's narrow printf takes UTF-16 strings for %ls / %S / %ws (and %lc / %C / %wc);
// on macOS and Linux those mean 32-bit wchar_t, so the C library misreads the game's
// char16_t strings and fails. Port_vsnprintf formats like MSVC (wide text as UTF-8) and
// otherwise like vsnprintf (C99 return value: the length the full output needs).
int Port_vsnprintf(char *buf, size_t count, const char *fmt, va_list ap)
{
	std::string out;
	va_list ap2; va_copy(ap2, ap);
	const char *p = fmt;
	while (*p) {
		if (*p != '%') { out += *p++; continue; }
		const char *start = p++;
		if (*p == '%') { out += '%'; ++p; continue; }
		std::string spec = "%";
		while (*p == '-' || *p == '+' || *p == ' ' || *p == '#' || *p == '0') spec += *p++;
		int width = -1, prec = -1; bool left = spec.find('-') != std::string::npos;
		if (*p == '*') { width = va_arg(ap2, int); if (width < 0) { left = true; width = -width; } spec += std::to_string(width); ++p; }
		else while (*p >= '0' && *p <= '9') { width = (width < 0 ? 0 : width) * 10 + (*p - '0'); spec += *p++; }
		if (*p == '.') {
			spec += *p++; prec = 0;
			if (*p == '*') { prec = va_arg(ap2, int); spec += std::to_string(prec < 0 ? 0 : prec); ++p; }
			else while (*p >= '0' && *p <= '9') { prec = prec * 10 + (*p - '0'); spec += *p++; }
		}
		enum { NONE, H, HH, L, LL, Z, BIGL, W } len = NONE;
		for (;;) {
			if (*p == 'h') { len = (len == H) ? HH : H; ++p; }
			else if (*p == 'l') { len = (len == L) ? LL : L; ++p; }
			else if (*p == 'L') { len = BIGL; ++p; }
			else if (*p == 'w') { len = W; ++p; }
			else if (*p == 'z' || *p == 't' || *p == 'j') { len = Z; ++p; }
			else if (*p == 'I' && p[1] == '6' && p[2] == '4') { len = LL; p += 3; }
			else if (*p == 'I' && p[1] == '3' && p[2] == '2') { len = NONE; p += 3; }
			else if (*p == 'I') { len = Z; ++p; }
			else break;
		}
		const char conv = *p ? *p++ : 0;
		char tmp[512];
		auto emit = [&](const std::string &text) {
			size_t l = text.size();
			if (!left) for (int i = (int)l; i < width; ++i) out += ' ';
			out += text;
			if (left) for (int i = (int)l; i < width; ++i) out += ' ';
		};
		switch (conv) {
		case 's': case 'S': {
			const bool wide = (conv == 's' && (len == L || len == W)) || (conv == 'S' && len != H);
			std::string text;
			if (wide) {
				const char16_t *w = va_arg(ap2, const char16_t *);
				if (!w) text = "(null)";
				else {
					std::vector<char> u8(wcslen(w) * 4 + 4);
					Port_Utf16ToUtf8(w, u8.data(), u8.size());
					text = u8.data();
				}
			} else {
				const char *n = va_arg(ap2, const char *);
				text = n ? n : "(null)";
			}
			if (prec >= 0 && (size_t)prec < text.size()) text.resize((size_t)prec);
			emit(text);
			break;
		}
		case 'c': case 'C': {
			const bool wide = (conv == 'c' && (len == L || len == W)) || (conv == 'C' && len != H);
			int v = va_arg(ap2, int);
			std::string text;
			if (wide) { char16_t w[2] = { (char16_t)v, 0 }; char u8[8]; Port_Utf16ToUtf8(w, u8, sizeof(u8)); text = u8; }
			else text = std::string(1, (char)v);
			emit(text);
			break;
		}
		case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': {
			const char *lm = len == LL ? "ll" : len == L ? "l" : len == Z ? "z" : len == H ? "h" : len == HH ? "hh" : "";
			std::string f = spec + lm + conv;
			if (len == LL) snprintf(tmp, sizeof(tmp), f.c_str(), va_arg(ap2, long long));
			else if (len == L) snprintf(tmp, sizeof(tmp), f.c_str(), va_arg(ap2, long));
			else if (len == Z) snprintf(tmp, sizeof(tmp), f.c_str(), va_arg(ap2, size_t));
			else snprintf(tmp, sizeof(tmp), f.c_str(), va_arg(ap2, int));
			out += tmp;
			break;
		}
		case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
			std::string f = spec + (len == BIGL ? "L" : "") + conv;
			if (len == BIGL) snprintf(tmp, sizeof(tmp), f.c_str(), va_arg(ap2, long double));
			else snprintf(tmp, sizeof(tmp), f.c_str(), va_arg(ap2, double));
			out += tmp;
			break;
		}
		case 'p': snprintf(tmp, sizeof(tmp), (spec + "p").c_str(), va_arg(ap2, void *)); out += tmp; break;
		case 'n': { int *np = va_arg(ap2, int *); if (np) *np = (int)out.size(); break; }
		default: out.append(start, (size_t)(p - start)); break;	// unknown: copy as written
		}
	}
	va_end(ap2);
	if (count) {
		size_t n = out.size() < count - 1 ? out.size() : count - 1;
		memcpy(buf, out.data(), n);
		buf[n] = 0;
	}
	return (int)out.size();
}

int Port_snprintf(char *buf, size_t count, const char *fmt, ...)
{
	va_list ap; va_start(ap, fmt);
	int r = Port_vsnprintf(buf, count, fmt, ap);
	va_end(ap);
	return r;
}

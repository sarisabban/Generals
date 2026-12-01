// term.cpp: see term.h. POSIX terminals (macOS, Linux) through termios and ANSI
// escape sequences; Windows through the console API with its ANSI (virtual
// terminal) output mode, so both draw with the same sequences.

#include "term.h"

#include <algorithm>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace Term {

// ------------------------------------------------------------------------------------------------
// state
// ------------------------------------------------------------------------------------------------
static bool s_open = false;
static bool s_scripted = false;
static int s_w = 80, s_h = 25;
static unsigned s_frame = 0;
static std::vector<Cell> s_back, s_front;	// what we draw / what the terminal shows
static bool s_fullRedraw = true;
static std::vector<int> s_keys;
static std::string s_out;

#ifdef _WIN32
static HANDLE s_in = INVALID_HANDLE_VALUE, s_outH = INVALID_HANDLE_VALUE;
static DWORD s_inMode = 0, s_outMode = 0;
static UINT s_outCP = 0, s_inCP = 0;
#else
static struct termios s_saved;
static bool s_savedValid = false;
static std::string s_inBuf;
#endif

// ------------------------------------------------------------------------------------------------
// scripted input (automated runs)
// ------------------------------------------------------------------------------------------------
struct ScriptEvent { unsigned frame; int key; int w, h; };
static std::vector<ScriptEvent> s_script;
static size_t s_scriptPos = 0;
static std::vector<unsigned> s_captures;
static unsigned s_exitFrame = 0;

static int keyFromName(const char *n)
{
	static const struct { const char *name; int key; } names[] = {
		{"up", KEY_UP}, {"down", KEY_DOWN}, {"left", KEY_LEFT}, {"right", KEY_RIGHT},
		{"enter", KEY_ENTER}, {"esc", KEY_ESC}, {"tab", KEY_TAB}, {"backtab", KEY_BACKTAB},
		{"backspace", KEY_BACKSPACE}, {"delete", KEY_DELETE}, {"space", ' '},
		{"pageup", KEY_PAGEUP}, {"pagedown", KEY_PAGEDOWN}, {"home", KEY_HOME}, {"end", KEY_END},
		{"insert", KEY_INSERT}, {"ctrl-c", KEY_INTERRUPT},
		{"f1", KEY_F1}, {"f2", KEY_F2}, {"f3", KEY_F3}, {"f4", KEY_F4}, {"f5", KEY_F5}, {"f6", KEY_F6},
		{"f7", KEY_F7}, {"f8", KEY_F8}, {"f9", KEY_F9}, {"f10", KEY_F10}, {"f11", KEY_F11}, {"f12", KEY_F12},
	};
	for (auto &e : names)
		if (!strcmp(n, e.name)) return e.key;
	if (n[0] && !n[1]) return (unsigned char)n[0];
	return KEY_NONE;
}

static void loadScript(const char *path)
{
	FILE *f = fopen(path, "r");
	if (!f) return;
	char line[512];
	while (fgets(line, sizeof(line), f)) {
		unsigned fr; char cmd[32]; char arg[64] = ""; int a = 0, b = 0;
		if (line[0] == '#' || sscanf(line, "%u %31s", &fr, cmd) < 2) continue;
		if (!strcmp(cmd, "key") && sscanf(line, "%u %31s %63s", &fr, cmd, arg) == 3) {
			int k = keyFromName(arg);
			if (k) s_script.push_back({fr, k, 0, 0});
		} else if (!strcmp(cmd, "text")) {
			const char *t = strstr(line, "text") + 4;
			if (*t == ' ') ++t;
			for (; *t && *t != '\n' && *t != '\r'; ++t) s_script.push_back({fr, (unsigned char)*t, 0, 0});
		} else if (!strcmp(cmd, "resize") && sscanf(line, "%u %31s %d %d", &fr, cmd, &a, &b) == 4) {
			s_script.push_back({fr, KEY_NONE, a, b});
		} else if (!strcmp(cmd, "quit")) {
			s_script.push_back({fr, KEY_CLOSED, 0, 0});
		}
	}
	fclose(f);
	std::stable_sort(s_script.begin(), s_script.end(), [](const ScriptEvent &l, const ScriptEvent &r) { return l.frame < r.frame; });
}

// ------------------------------------------------------------------------------------------------
// output
// ------------------------------------------------------------------------------------------------
static void writeOut(const char *data, size_t len)
{
	if (s_scripted || len == 0) return;
#ifdef _WIN32
	DWORD written = 0;
	while (len > 0) {
		if (!WriteFile(s_outH, data, (DWORD)len, &written, NULL) || written == 0) return;
		data += written; len -= written;
	}
#else
	while (len > 0) {
		ssize_t n = ::write(1, data, len);
		if (n < 0) { if (errno == EINTR || errno == EAGAIN) continue; return; }
		data += n; len -= (size_t)n;
	}
#endif
}
static void writeOut(const std::string &s) { writeOut(s.data(), s.size()); }

static void appendUtf8(std::string &out, char32_t c)
{
	if (c < 0x80) out += (char)c;
	else if (c < 0x800) { out += (char)(0xC0 | (c >> 6)); out += (char)(0x80 | (c & 0x3F)); }
	else if (c < 0x10000) { out += (char)(0xE0 | (c >> 12)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
	else { out += (char)(0xF0 | (c >> 18)); out += (char)(0x80 | ((c >> 12) & 0x3F)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F)); }
}

// ------------------------------------------------------------------------------------------------
// size
// ------------------------------------------------------------------------------------------------
static void querySize(int &w, int &h)
{
#ifdef _WIN32
	CONSOLE_SCREEN_BUFFER_INFO info;
	if (GetConsoleScreenBufferInfo(s_outH, &info)) {
		w = info.srWindow.Right - info.srWindow.Left + 1;
		h = info.srWindow.Bottom - info.srWindow.Top + 1;
	}
#else
	struct winsize ws;
	if (ioctl(1, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
		w = ws.ws_col;
		h = ws.ws_row;
	}
#endif
}

static void resize(int w, int h)
{
	w = std::max(1, std::min(w, 1000));
	h = std::max(1, std::min(h, 500));
	if (w == s_w && h == s_h && (int)s_back.size() == w * h) return;
	s_w = w; s_h = h;
	s_back.assign((size_t)w * h, Cell());
	s_front.assign((size_t)w * h, Cell());
	s_fullRedraw = true;
}

// ------------------------------------------------------------------------------------------------
// open / close
// ------------------------------------------------------------------------------------------------
static const char ENTER_SEQ[] = "\x1b[?1049h\x1b[?25l\x1b[?7l\x1b[0m\x1b[2J";	// alternate screen, no cursor, no wrap
static const char LEAVE_SEQ[] = "\x1b[0m\x1b[?7h\x1b[?25h\x1b[?1049l";

#ifndef _WIN32
static void onSignal(int sig)
{
	close();
	signal(sig, SIG_DFL);
	raise(sig);
}
// a crash: give the terminal back, then the crash handler that was there before (it prints the stack)
static struct sigaction s_prevCrash[32];
static void onCrash(int sig, siginfo_t *info, void *ctx)
{
	close();
	const struct sigaction &prev = s_prevCrash[sig & 31];
	if (prev.sa_flags & SA_SIGINFO) { if (prev.sa_sigaction) prev.sa_sigaction(sig, info, ctx); }
	else if (prev.sa_handler != SIG_DFL && prev.sa_handler != SIG_IGN && prev.sa_handler) prev.sa_handler(sig);
	signal(sig, SIG_DFL);
	raise(sig);
}
#else
static LPTOP_LEVEL_EXCEPTION_FILTER s_prevFilter = NULL;
static LONG WINAPI onCrash(EXCEPTION_POINTERS *info)
{
	close();
	return s_prevFilter ? s_prevFilter(info) : EXCEPTION_CONTINUE_SEARCH;
}
static BOOL WINAPI onConsoleCtrl(DWORD type)
{
	if (type == CTRL_CLOSE_EVENT || type == CTRL_LOGOFF_EVENT || type == CTRL_SHUTDOWN_EVENT) {
		close();
		ExitProcess(0);
	}
	return TRUE;	// Ctrl+C / Ctrl+Break: delivered as keys
}
#endif

bool open()
{
	if (s_open) return true;
	const char *script = getenv("PORT_INPUT");
	if (script) {
		s_scripted = true;
		loadScript(script);
		int w = 100, h = 30;
		if (const char *sz = getenv("PORT_TERM_SIZE")) sscanf(sz, "%dx%d", &w, &h);
		resize(w, h);
		if (const char *list = getenv("PORT_CAPTURE")) {
			for (const char *p = list; *p;) {
				char *end;
				unsigned long v = strtoul(p, &end, 10);
				if (end == p) break;
				s_captures.push_back((unsigned)v);
				p = (*end == ',') ? end + 1 : end;
			}
		}
		if (const char *e = getenv("PORT_EXIT_FRAME")) s_exitFrame = (unsigned)atoi(e);
		s_open = true;
		return true;
	}
#ifdef _WIN32
	s_in = GetStdHandle(STD_INPUT_HANDLE);
	s_outH = GetStdHandle(STD_OUTPUT_HANDLE);
	if (!GetConsoleMode(s_in, &s_inMode) || !GetConsoleMode(s_outH, &s_outMode))
		return false;
	s_outCP = GetConsoleOutputCP();
	s_inCP = GetConsoleCP();
	SetConsoleOutputCP(CP_UTF8);
	SetConsoleCP(CP_UTF8);
	SetConsoleMode(s_outH, ENABLE_PROCESSED_OUTPUT | 0x0004 /*ENABLE_VIRTUAL_TERMINAL_PROCESSING*/ | 0x0008 /*DISABLE_NEWLINE_AUTO_RETURN*/);
	SetConsoleMode(s_in, ENABLE_WINDOW_INPUT | 0x0080 /*ENABLE_EXTENDED_FLAGS*/);	// no line input, echo, Ctrl+C handling or mouse selection
	SetConsoleCtrlHandler(onConsoleCtrl, TRUE);
	s_prevFilter = SetUnhandledExceptionFilter(onCrash);
#else
	if (!isatty(0) || !isatty(1)) return false;
	if (tcgetattr(0, &s_saved) != 0) return false;
	s_savedValid = true;
	struct termios raw = s_saved;
	raw.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
	raw.c_oflag &= ~(OPOST);
	raw.c_cflag |= CS8;
	raw.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
	raw.c_cc[VMIN] = 0;
	raw.c_cc[VTIME] = 0;
	tcsetattr(0, TCSAFLUSH, &raw);
	signal(SIGTERM, onSignal);
	signal(SIGHUP, onSignal);
	signal(SIGQUIT, onSignal);
	signal(SIGPIPE, SIG_IGN);
	for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT}) {
		struct sigaction sa;
		memset(&sa, 0, sizeof(sa));
		sa.sa_sigaction = onCrash;
		sa.sa_flags = SA_SIGINFO;
		sigemptyset(&sa.sa_mask);
		sigaction(sig, &sa, &s_prevCrash[sig & 31]);
	}
#endif
	s_open = true;
	atexit(close);
	writeOut(ENTER_SEQ);
	int w = 80, h = 25;
	querySize(w, h);
	resize(w, h);
	return true;
}

void close()
{
	if (!s_open) return;
	s_open = false;
	if (s_scripted) return;
	writeOut(LEAVE_SEQ, sizeof(LEAVE_SEQ) - 1);
#ifdef _WIN32
	SetConsoleMode(s_in, s_inMode);
	SetConsoleMode(s_outH, s_outMode);
	if (s_outCP) SetConsoleOutputCP(s_outCP);
	if (s_inCP) SetConsoleCP(s_inCP);
#else
	if (s_savedValid) tcsetattr(0, TCSAFLUSH, &s_saved);
#endif
}

bool isScripted() { return s_scripted; }
unsigned frame() { return s_frame; }
int width() { return s_w; }
int height() { return s_h; }

// ------------------------------------------------------------------------------------------------
// input
// ------------------------------------------------------------------------------------------------
#ifdef _WIN32
static void readConsole()
{
	DWORD n = 0;
	while (GetNumberOfConsoleInputEvents(s_in, &n) && n > 0) {
		INPUT_RECORD rec[64];
		DWORD got = 0;
		if (!ReadConsoleInputW(s_in, rec, 64, &got)) break;
		for (DWORD i = 0; i < got; ++i) {
			if (rec[i].EventType == WINDOW_BUFFER_SIZE_EVENT) { s_fullRedraw = true; continue; }
			if (rec[i].EventType != KEY_EVENT) continue;
			const KEY_EVENT_RECORD &k = rec[i].Event.KeyEvent;
			if (!k.bKeyDown) continue;
			int key = KEY_NONE;
			const bool shift = (k.dwControlKeyState & SHIFT_PRESSED) != 0;
			const bool ctrl = (k.dwControlKeyState & (LEFT_CTRL_PRESSED | RIGHT_CTRL_PRESSED)) != 0;
			switch (k.wVirtualKeyCode) {
				case VK_UP: key = KEY_UP; break;
				case VK_DOWN: key = KEY_DOWN; break;
				case VK_LEFT: key = KEY_LEFT; break;
				case VK_RIGHT: key = KEY_RIGHT; break;
				case VK_HOME: key = KEY_HOME; break;
				case VK_END: key = KEY_END; break;
				case VK_PRIOR: key = KEY_PAGEUP; break;
				case VK_NEXT: key = KEY_PAGEDOWN; break;
				case VK_INSERT: key = KEY_INSERT; break;
				case VK_DELETE: key = KEY_DELETE; break;
				case VK_RETURN: key = KEY_ENTER; break;
				case VK_ESCAPE: key = KEY_ESC; break;
				case VK_BACK: key = KEY_BACKSPACE; break;
				case VK_TAB: key = shift ? KEY_BACKTAB : KEY_TAB; break;
				default:
					if (k.wVirtualKeyCode >= VK_F1 && k.wVirtualKeyCode <= VK_F12) key = KEY_F1 + (k.wVirtualKeyCode - VK_F1);
					else if (ctrl && k.wVirtualKeyCode == 'C') key = KEY_INTERRUPT;
					else if (k.uChar.UnicodeChar >= 32) key = k.uChar.UnicodeChar;
					break;
			}
			if (key == KEY_NONE) continue;
			for (int r = 0; r < std::max<int>(1, k.wRepeatCount); ++r) s_keys.push_back(key);
		}
	}
}
#else
// one key from the front of the input buffer; returns the bytes it used (0: need more bytes)
static size_t parseKey(const std::string &b, int &key, bool final)
{
	const unsigned char c = (unsigned char)b[0];
	if (c == 0x1b) {
		if (b.size() == 1) { if (!final) return 0; key = KEY_ESC; return 1; }
		if (b[1] == '[' || b[1] == 'O') {
			size_t i = 2;
			while (i < b.size() && ((b[i] >= '0' && b[i] <= '9') || b[i] == ';')) ++i;
			if (i >= b.size()) { if (!final) return 0; key = KEY_ESC; return 1; }
			const char fin = b[i];
			const int num = atoi(b.c_str() + 2);
			key = KEY_NONE;
			switch (fin) {
				case 'A': key = KEY_UP; break;
				case 'B': key = KEY_DOWN; break;
				case 'C': key = KEY_RIGHT; break;
				case 'D': key = KEY_LEFT; break;
				case 'H': key = KEY_HOME; break;
				case 'F': key = KEY_END; break;
				case 'Z': key = KEY_BACKTAB; break;
				case 'P': key = KEY_F1; break;
				case 'Q': key = KEY_F2; break;
				case 'R': key = KEY_F3; break;
				case 'S': key = KEY_F4; break;
				case '~':
					switch (num) {
						case 1: case 7: key = KEY_HOME; break;
						case 4: case 8: key = KEY_END; break;
						case 2: key = KEY_INSERT; break;
						case 3: key = KEY_DELETE; break;
						case 5: key = KEY_PAGEUP; break;
						case 6: key = KEY_PAGEDOWN; break;
						case 15: key = KEY_F5; break;
						case 17: key = KEY_F6; break;
						case 18: key = KEY_F7; break;
						case 19: key = KEY_F8; break;
						case 20: key = KEY_F9; break;
						case 21: key = KEY_F10; break;
						case 23: key = KEY_F11; break;
						case 24: key = KEY_F12; break;
					}
					break;
			}
			return i + 1;
		}
		key = KEY_ESC;	// Esc followed by something else (Alt+key): the Esc, then the key
		return 1;
	}
	if (c == '\r' || c == '\n') { key = KEY_ENTER; return 1; }
	if (c == '\t') { key = KEY_TAB; return 1; }
	if (c == 0x7f || c == 0x08) { key = KEY_BACKSPACE; return 1; }
	if (c == 0x03) { key = KEY_INTERRUPT; return 1; }
	if (c < 0x20) { key = KEY_NONE; return 1; }
	// UTF-8
	size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
	if (b.size() < len) { if (!final) return 0; key = KEY_NONE; return b.size(); }
	char32_t cp = len == 1 ? c : len == 2 ? (c & 0x1F) : len == 3 ? (c & 0x0F) : (c & 0x07);
	for (size_t i = 1; i < len; ++i) cp = (cp << 6) | ((unsigned char)b[i] & 0x3F);
	key = (int)cp;
	return len;
}

static void readTty()
{
	char buf[256];
	for (;;) {
		ssize_t n = ::read(0, buf, sizeof(buf));
		if (n > 0) { s_inBuf.append(buf, (size_t)n); continue; }
		if (n == 0) break;
		if (errno == EINTR) continue;
		if (errno != EAGAIN && errno != EWOULDBLOCK) s_keys.push_back(KEY_CLOSED);
		break;
	}
	while (!s_inBuf.empty()) {
		int key = KEY_NONE;
		size_t used = parseKey(s_inBuf, key, true);
		if (used == 0) break;
		s_inBuf.erase(0, used);
		if (key != KEY_NONE) s_keys.push_back(key);
	}
}
#endif

static bool capturing(unsigned f)
{
	return std::find(s_captures.begin(), s_captures.end(), f) != s_captures.end();
}

static void writeCapture()
{
	const char *dir = getenv("PORT_CAPTURE_DIR");
	char path[1024];
	snprintf(path, sizeof(path), "%s%scapture_%u.txt", dir ? dir : "", dir ? "/" : "", s_frame);
	FILE *f = fopen(path, "wb");
	if (!f) return;
	std::string line;
	for (int y = 0; y < s_h; ++y) {
		line.clear();
		for (int x = 0; x < s_w; ++x) appendUtf8(line, s_back[(size_t)y * s_w + x].ch);
		while (!line.empty() && line.back() == ' ') line.pop_back();
		line += '\n';
		fwrite(line.data(), 1, line.size(), f);
	}
	fclose(f);
	// the colours too (for tests): per row, each cell's foreground and background as 4 hex digits
	snprintf(path, sizeof(path), "%s%scapture_%u.col", dir ? dir : "", dir ? "/" : "", s_frame);
	if ((f = fopen(path, "wb")) != NULL) {
		for (int y = 0; y < s_h; ++y) {
			for (int x = 0; x < s_w; ++x) {
				const Cell &c = s_back[(size_t)y * s_w + x];
				fprintf(f, "%02x%02x", c.fg, c.bg);
			}
			fputc('\n', f);
		}
		fclose(f);
	}
	fprintf(stderr, "[capture] frame %u -> %s\n", s_frame, path);
}

void beginFrame()
{
	++s_frame;
	if (s_scripted) {
		while (s_scriptPos < s_script.size() && s_script[s_scriptPos].frame <= s_frame) {
			const ScriptEvent &e = s_script[s_scriptPos++];
			if (e.w > 0) resize(e.w, e.h);
			else s_keys.push_back(e.key);
			if (getenv("PORT_TRACE")) fprintf(stderr, "[input] frame %u key %d\n", s_frame, e.key);
		}
		if (s_exitFrame && s_frame > s_exitFrame) {
			fprintf(stderr, "[capture] exit at frame %u\n", s_frame - 1);
			fflush(stderr);
			_Exit(0);
		}
		return;
	}
	if (!s_open) return;	// the terminal was given back (the game is closing): no more input
	int w = s_w, h = s_h;
	querySize(w, h);
	resize(w, h);
#ifdef _WIN32
	readConsole();
#else
	readTty();
#endif
}

int readKey()
{
	if (s_keys.empty()) return KEY_NONE;
	int k = s_keys.front();
	s_keys.erase(s_keys.begin());
	return k;
}

// ------------------------------------------------------------------------------------------------
// drawing
// ------------------------------------------------------------------------------------------------
void clear(uint8_t bg)
{
	Cell c; c.bg = bg;
	std::fill(s_back.begin(), s_back.end(), c);
}

void put(int x, int y, char32_t ch, uint8_t fg, uint8_t bg, uint8_t attr)
{
	if (x < 0 || y < 0 || x >= s_w || y >= s_h) return;
	Cell &c = s_back[(size_t)y * s_w + x];
	c.ch = ch < 32 ? U' ' : ch; c.fg = fg; c.bg = bg; c.attr = attr;
}

int text(int x, int y, const std::string &s, uint8_t fg, uint8_t bg, uint8_t attr, int maxWidth)
{
	int n = 0;
	for (size_t i = 0; i < s.size() && n < maxWidth;) {
		const unsigned char c = (unsigned char)s[i];
		size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
		char32_t cp = len == 1 ? c : len == 2 ? (c & 0x1F) : len == 3 ? (c & 0x0F) : (c & 0x07);
		for (size_t k = 1; k < len && i + k < s.size(); ++k) cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3F);
		i += len;
		put(x + n, y, cp, fg, bg, attr);
		++n;
	}
	return n;
}

void fill(int x, int y, int w, int h, char32_t ch, uint8_t fg, uint8_t bg)
{
	for (int j = 0; j < h; ++j)
		for (int i = 0; i < w; ++i) put(x + i, y + j, ch, fg, bg);
}

void box(int x, int y, int w, int h, uint8_t fg, uint8_t bg, bool dbl)
{
	if (w < 2 || h < 2) return;
	const char32_t H = dbl ? U'═' : U'─', V = dbl ? U'║' : U'│';
	for (int i = 1; i < w - 1; ++i) { put(x + i, y, H, fg, bg); put(x + i, y + h - 1, H, fg, bg); }
	for (int j = 1; j < h - 1; ++j) { put(x, y + j, V, fg, bg); put(x + w - 1, y + j, V, fg, bg); }
	put(x, y, dbl ? U'╔' : U'┌', fg, bg);
	put(x + w - 1, y, dbl ? U'╗' : U'┐', fg, bg);
	put(x, y + h - 1, dbl ? U'╚' : U'└', fg, bg);
	put(x + w - 1, y + h - 1, dbl ? U'╝' : U'┘', fg, bg);
}

const Cell *cellAt(int x, int y)
{
	if (x < 0 || y < 0 || x >= s_w || y >= s_h) return nullptr;
	return &s_back[(size_t)y * s_w + x];
}

static void appendColor(std::string &out, const Cell &c)
{
	char buf[64];
	snprintf(buf, sizeof(buf), "\x1b[0%s%s%s;38;5;%d;48;5;%dm",
		(c.attr & BOLD) ? ";1" : "", (c.attr & UNDERLINE) ? ";4" : "", (c.attr & REVERSE) ? ";7" : "", c.fg, c.bg);
	out += buf;
}

void flush()
{
	if (!s_open) return;
	if (s_scripted) {
		if (capturing(s_frame)) writeCapture();
		return;
	}
	s_out.clear();
	if (s_fullRedraw) {
		s_out += "\x1b[0m\x1b[2J";
		for (Cell &c : s_front) c.ch = 0;	// differs from everything
		s_fullRedraw = false;
	}
	Cell last; last.ch = 0; last.fg = 255; last.bg = 255; last.attr = 255;
	bool haveLast = false;
	for (int y = 0; y < s_h; ++y) {
		int cursorX = -1;
		for (int x = 0; x < s_w; ++x) {
			const size_t i = (size_t)y * s_w + x;
			const Cell &c = s_back[i];
			if (c == s_front[i]) continue;
			// the bottom-right cell is never written (some terminals scroll when it is): it is erased
			// in its background colour instead ("erase to end of line" uses the current background)
			if (y == s_h - 1 && x == s_w - 1) {
				char buf[32];
				snprintf(buf, sizeof(buf), "\x1b[%d;%dH", y + 1, x + 1);
				s_out += buf;
				if (!haveLast || c.fg != last.fg || c.bg != last.bg || c.attr != last.attr) {
					appendColor(s_out, c);
					last = c; haveLast = true;
				}
				s_out += "\x1b[K";
				s_front[i] = c;
				continue;
			}
			if (cursorX != x) {
				char buf[32];
				snprintf(buf, sizeof(buf), "\x1b[%d;%dH", y + 1, x + 1);
				s_out += buf;
			}
			if (!haveLast || c.fg != last.fg || c.bg != last.bg || c.attr != last.attr) {
				appendColor(s_out, c);
				last = c; haveLast = true;
			}
			appendUtf8(s_out, c.ch);
			s_front[i] = c;
			cursorX = x + 1;
		}
	}
	if (!s_out.empty()) writeOut(s_out);
}

// ------------------------------------------------------------------------------------------------
// helpers
// ------------------------------------------------------------------------------------------------
uint8_t nearest(int r, int g, int b)
{
	auto level = [](int v) { return v < 48 ? 0 : v < 115 ? 1 : (v - 35) / 40; };
	int ri = level(r), gi = level(g), bi = level(b);
	static const int cube[6] = {0, 95, 135, 175, 215, 255};
	int cr = cube[ri], cg = cube[gi], cb = cube[bi];
	int greyIdx = std::max(0, std::min(23, ((r + g + b) / 3 - 8) / 10));
	int gv = 8 + 10 * greyIdx;
	int dc = (cr - r) * (cr - r) + (cg - g) * (cg - g) + (cb - b) * (cb - b);
	int dg = (gv - r) * (gv - r) + (gv - g) * (gv - g) + (gv - b) * (gv - b);
	return dg < dc ? grey24(greyIdx) : rgb6(ri, gi, bi);
}

int utf8Length(const std::string &s)
{
	int n = 0;
	for (unsigned char c : s) if ((c & 0xC0) != 0x80) ++n;
	return n;
}

std::string utf8FromUnicode(const char16_t *s)
{
	std::string out;
	if (!s) return out;
	for (; *s; ++s) {
		char32_t c = *s;
		if (c >= 0xD800 && c < 0xDC00 && s[1] >= 0xDC00 && s[1] < 0xE000) {
			c = 0x10000 + ((c - 0xD800) << 10) + (s[1] - 0xDC00);
			++s;
		}
		appendUtf8(out, c);
	}
	return out;
}

}

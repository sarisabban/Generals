// term.h: the terminal the game is drawn in. Raw keyboard input and a grid of
// coloured character cells, the same on macOS, Linux and Windows.
//
// The screen is a back buffer of cells; flush() writes only the cells that
// changed since the last flush, so redrawing everything each frame is cheap.
//
// Automated runs (no terminal): PORT_INPUT=<file> feeds keys from a script
// instead of the keyboard and the game does not touch the terminal at all.
//   <frame> key <name>      up down left right enter esc tab backspace space
//                           pageup pagedown home end delete f1..f12, or one character
//   <frame> text <chars>    each character as a key press
//   <frame> resize <w> <h>  the terminal size
//   <frame> quit            like closing the terminal window
// PORT_CAPTURE=<n>[,<n>...] writes the screen of frame n to capture_<n>.txt in
// PORT_CAPTURE_DIR; PORT_EXIT_FRAME=<n> exits after frame n. Frames count calls
// of Term::beginFrame (once per game frame).

#pragma once

#include <stdint.h>
#include <string>

namespace Term {

enum Key {
	KEY_NONE = 0,
	// printable characters are their Unicode value (< 0x110000)
	KEY_ENTER = 0x110000, KEY_ESC, KEY_TAB, KEY_BACKTAB, KEY_BACKSPACE, KEY_DELETE,
	KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_PAGEUP, KEY_PAGEDOWN, KEY_INSERT,
	KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11, KEY_F12,
	KEY_INTERRUPT,	// Ctrl+C
	KEY_CLOSED		// the terminal went away (window closed, hang-up)
};

// The 16 base colours plus the 256-colour palette (16..255), as in xterm.
enum Palette : uint8_t {
	BLACK = 0, RED, GREEN, YELLOW, BLUE, MAGENTA, CYAN, WHITE,
	GREY, BRIGHT_RED, BRIGHT_GREEN, BRIGHT_YELLOW, BRIGHT_BLUE, BRIGHT_MAGENTA, BRIGHT_CYAN, BRIGHT_WHITE
};
// a colour of the 6x6x6 cube (each 0..5)
inline uint8_t rgb6(int r, int g, int b) { return (uint8_t)(16 + 36 * r + 6 * g + b); }
// a grey (0..23, dark to light)
inline uint8_t grey24(int n) { return (uint8_t)(232 + n); }
// the nearest palette colour of an 8-bit RGB colour
uint8_t nearest(int r, int g, int b);

enum Attr : uint8_t { NORMAL = 0, BOLD = 1, UNDERLINE = 2, REVERSE = 4 };

struct Cell {
	char32_t ch = U' ';
	uint8_t fg = WHITE, bg = BLACK, attr = NORMAL;
	bool operator==(const Cell &o) const { return ch == o.ch && fg == o.fg && bg == o.bg && attr == o.attr; }
	bool operator!=(const Cell &o) const { return !(*this == o); }
};

// Takes over the terminal (raw input, whole window, hidden cursor). False when there is
// no terminal and no input script.
bool open();
// Gives the terminal back exactly as it was. Safe to call more than once and from
// signal/crash handlers.
void close();
bool isScripted();

// Once per game frame: reads the terminal size and the pending input. Returns false
// after the scripted PORT_EXIT_FRAME.
void beginFrame();
unsigned frame();

int width();
int height();

// Input: the next key pressed since the last call, KEY_NONE when there are none.
int readKey();

// Drawing into the back buffer (clipped to the screen).
void clear(uint8_t bg = BLACK);
void put(int x, int y, char32_t ch, uint8_t fg, uint8_t bg, uint8_t attr = NORMAL);
// UTF-8 text; returns the number of cells written
int text(int x, int y, const std::string &utf8, uint8_t fg, uint8_t bg, uint8_t attr = NORMAL, int maxWidth = 1 << 30);
void fill(int x, int y, int w, int h, char32_t ch, uint8_t fg, uint8_t bg);
void box(int x, int y, int w, int h, uint8_t fg, uint8_t bg, bool doubleLine = false);
const Cell *cellAt(int x, int y);
// Writes the changes to the terminal (and the scripted captures).
void flush();

// UTF-8 helpers
int utf8Length(const std::string &s);	// in characters (= cells)
std::string utf8FromUnicode(const char16_t *s);

}

#include "compat.h"
#include <chrono>
// termui.cpp: the game's screens in the terminal. See termui.h.
//
// Every screen is drawn from scratch each frame into the terminal's back buffer
// (term.h writes only what changed). Keys: arrows / Tab to move, Enter to choose,
// Esc to go back; the first letter of a button also chooses it.

#include "prerts.h"

#include "gameengine.h"
#include "gameaudio.h"
#include "miscaudio.h"
#include "audioeventrts.h"
#include "audiohandlespecialvalues.h"
#include "audioaffect.h"
#include "userpreferences.h"
#include "globaldata.h"
#include "player.h"
#include "playerlist.h"
#include "recorder.h"
#include "terraintypes.h"
#include "thingtemplate.h"
#include "version.h"
#include "filesystem.h"
#include "localfilesystem.h"
#include "credits.h"
#include "update.h"
#include "objectcreationlist.h"
#include "gametext.h"
#include "maputil.h"
#include "terrainvisual.h"
#include "gamelogic.h"
#include "object.h"
#include "actionmanager.h"
#include "polygontrigger.h"
#include "terrainlogic.h"
#include "gameinfo.h"
#include "p2pnet.h"
#include "p2pengine.h"
#include "p2pgame.h"
#include "p2pcrypto.h"
#include "pfs.h"
#include "networkinterface.h"
#include "worldheightmap.h"
#include "term.h"
#include "termui.h"
#include "termstats.h"
#include "skirmishpreferences.h"
#include "quotedprintable.h"
#include "playertemplate.h"
#include "challengegenerals.h"
#include "multiplayersettings.h"
#include "money.h"
#include <set>
#include <sstream>
#include <algorithm>
#include "buildversion.h"
#include <time.h>
#include <climits>
#include "rankinfo.h"
#include "randomvalue.h"
#include "messagestream.h"
#include "productionupdate.h"
#include "buildassistant.h"
#include "controlbar.h"
#include "victoryconditions.h"
#include "partitionmanager.h"
#include "energy.h"
#include "bodymodule.h"
#include "thingfactory.h"
#include "aiupdate.h"
#include "specialpower.h"
#include "specialpowermodule.h"
#include "science.h"
#include "upgrade.h"
#include "supplytruckaiupdate.h"
#include "mapgen.h"
#include "supplywarehousedockupdate.h"
#include "containmodule.h"
#include "weapon.h"
#include "experiencetracker.h"
#include "stealthupdate.h"
#include "file.h"
#include <array>
#include "physicsupdate.h"
#include "ai.h"
#include "aipathfind.h"
#include "locomotor.h"
#include "locomotorset.h"
#include "scorekeeper.h"
#include <math.h>

#include <string>
#include <vector>
#include <functional>

using namespace Term;

namespace TermUI {

// ================================================================================================
// look: near-black, grey text, phosphor green for what is chosen, amber only for alerts
// (ANSI-256 colours)
// ================================================================================================
static const uint8_t BG = 232;			// background
static const uint8_t BAR = 234;			// top and bottom bars, dialogs
static const uint8_t TEXT = 250;
static const uint8_t DIM = 242;
static const uint8_t RULE = 238;		// separators
static const uint8_t FRAMEC = 239;		// the frame around the screen
static const uint8_t G1 = 46, G2 = 40, G3 = 34;	// phosphor greens, bright to dark
static const uint8_t AMBER = 214;

static const int MIN_W = 60, MIN_H = 20;

// ------------------------------------------------------------------------------------------------
static std::string toUtf8(const UnicodeString &u) { return utf8FromUnicode(u.str()); }
static std::string fetch(const char *label, const char *fallback)
{
	if (TheGameText) {
		Bool exists = FALSE;
		UnicodeString s = TheGameText->fetch(label, &exists);
		if (exists && !s.isEmpty()) return toUtf8(s);
	}
	return fallback;
}
static std::string upper(std::string s) { for (char &c : s) c = (char)toupper((unsigned char)c); return s; }

// the button sound of the original menus
// the game has three sounds only: under attack, a building done, a unit ready (Game::alertSound); no clicks
static void click() {}

static void centerIn(int x0, int w, int y, const std::string &s, uint8_t fg, uint8_t bg = BG)
{
	text(x0 + (w - utf8Length(s)) / 2, y, s, fg, bg);
}

static void centerText(int y, const std::string &s, uint8_t fg, uint8_t bg, uint8_t attr = NORMAL)
{
	text((width() - utf8Length(s)) / 2, y, s, fg, bg, attr);
}

static std::string clock24()
{
	time_t t = time(NULL);
	struct tm *lt = localtime(&t);
	char buf[8];
	snprintf(buf, sizeof(buf), "%02d:%02d", lt ? lt->tm_hour : 0, lt ? lt->tm_min : 0);
	return buf;
}

// the top bar: where you are, then readouts on the right (separated by thin bars)
struct Item { std::string text; uint8_t color; };
static void topBar(const std::string &where, const std::vector<Item> &right)
{
	fill(0, 0, width(), 1, U' ', TEXT, BAR);
	text(2, 0, "GENERALS", G1, BAR);
	if (!where.empty()) text(25, 0, "// " + where, DIM, BAR);
	int x = width() - 2;
	for (size_t i = right.size(); i-- > 0;) {
		x -= utf8Length(right[i].text);
		text(x, 0, right[i].text, right[i].color, BAR);
		if (i > 0) { x -= 2; put(x, 0, U'│', RULE, BAR); x -= 1; }
	}
}
static std::vector<Item> trafficItems()
{
	TermStats::Snapshot st = TermStats::get();
	std::vector<Item> r;
	if (!st.down.empty()) {
		r.push_back({"↓ " + TermStats::rate(st.down.back()), G1});
		r.push_back({"↑ " + TermStats::rate(st.up.back()), G1});
	}
	r.push_back({clock24(), TEXT});
	return r;
}

// the bottom bar: the keys, and the edition on the right
static void keyBar(const std::vector<std::pair<std::string, std::string>> &keys)
{
	const int y = height() - 1;
	fill(0, y, width(), 1, U' ', TEXT, BAR);
	int x = 2;
	for (auto &k : keys) {
		x += text(x, y, k.first, G1, BAR) + 1;
		x += text(x, y, k.second, DIM, BAR) + 3;
	}
	char v[48];
	const std::string installed = Update::installedVersion();	// (game/version.txt, written by release.sh)
	snprintf(v, sizeof(v), "VERSION %s", installed.empty() ? "DEV" : installed.c_str());
	if (x - 3 + 2 <= width() - (int)strlen(v) - 2)	// only when the keys leave room for it
		text(width() - (int)strlen(v) - 2, y, v, DIM, BAR);
}

namespace OnlineUI { static std::string ipText(); }
// the frame around the screen (rows 2 to height-3), with labels set into its top edge: the
// page's name on the left, your public address on the right (known only while online)
static void screenFrame(const std::string &left, const TermStats::Snapshot &)
{
	box(1, 2, width() - 2, height() - 4, FRAMEC, BG);
	if (!left.empty()) text(4, 2, " " + left + " ", DIM, BG);
	const std::string t = " " + OnlineUI::ipText() + " ";
	text(width() - 4 - utf8Length(t), 2, t, DIM, BG);
}

// a graph in braille dots: two samples per character, filled from the bottom (4 heights)
static std::string brailleColumns(const std::vector<float> &v, size_t chars)
{
	static const int L[4] = {0x01, 0x02, 0x04, 0x40}, R[4] = {0x08, 0x10, 0x20, 0x80};	// dot rows, top to bottom
	std::vector<float> s(v);
	while (s.size() < chars * 2) s.insert(s.begin(), 0.0f);
	s.erase(s.begin(), s.end() - chars * 2);
	std::string out;
	for (size_t i = 0; i < s.size(); i += 2) {
		int code = 0;
		for (int side = 0; side < 2; ++side) {
			const int h = std::max(1, std::min(4, (int)(s[i + side] * 4 + 0.5f)));
			for (int r = 4 - h; r < 4; ++r) code |= side ? R[r] : L[r];
		}
		const char32_t c = 0x2800 + code;
		out += (char)(0xE0 | (c >> 12)); out += (char)(0x80 | ((c >> 6) & 0x3F)); out += (char)(0x80 | (c & 0x3F));
	}
	return out;
}
static std::vector<float> scaled(const std::vector<double> &v)
{
	double top = 64 * 1024;	// at least 64 KB/s full height, so an idle line stays low
	for (double x : v) top = std::max(top, x);
	std::vector<float> r;
	for (double x : v) r.push_back((float)(x / top));
	return r;
}

// the GENERALS logo in thin line letters (3 rows)
static const char *const LOGO[][4] = {
	{"G", "┏━━━━", "┃  ━┓", "┗━━━┛"}, {"E", "┏━━━━", "┣━━━ ", "┗━━━━"}, {"N", "┏━━━┓", "┃   ┃", "╹   ╹"},
	{"R", "┏━━━┓", "┣━━┳┛", "╹  ┗━"}, {"A", "┏━━━┓", "┣━━━┫", "╹   ╹"}, {"L", "╻    ", "┃    ", "┗━━━━"},
	{"S", "┏━━━━", "┗━━━┓", "━━━━┛"},
};
static void drawLogo(int y)
{
	std::string rows[3];
	for (const char *c = "GENERALS"; *c; ++c)
		for (auto &l : LOGO)
			if (l[0][0] == *c)
				for (int r = 0; r < 3; ++r) rows[r] += std::string(l[r + 1]) + (c[1] ? " " : "");
	static const uint8_t shade[3] = {G1, G2, G3};
	for (int r = 0; r < 3; ++r) centerText(y + r, rows[r], shade[r], BG);
}
// the title block: 9 rows with spacing (7 when tight)
static int drawTitle(int y, bool tight)
{
	y += tight ? 1 : 2;
	drawLogo(y);
	y += 4;
	y += tight ? 1 : 2;
	centerText(y, "─── TERMINAL EDITION ───", DIM, BG);
	return y + 1;
}

static bool tooSmall()
{
	if (width() >= MIN_W && height() >= MIN_H) return false;
	clear(BG);
	char buf[96];
	snprintf(buf, sizeof(buf), "Please make the terminal window larger (at least %dx%d).", MIN_W, MIN_H);
	int y = height() / 2;
	std::string s = buf;
	int w = std::max(1, width() - 2);
	for (size_t i = 0; i < s.size(); i += w, ++y)
		text(1, y - 1, s.substr(i, w), TEXT, BG);
	return true;
}

// ================================================================================================
// dialogs (a question with buttons over the current screen)
// ================================================================================================
struct Dialog {
	bool open = false;
	std::string title, message;
	std::vector<std::string> buttons;
	int selected = 0;
	std::function<void(int)> done;	// gets the chosen button, -1 for Esc
};
static Dialog s_dialog;

static void ask(const std::string &title, const std::string &message, std::vector<std::string> buttons,
	std::function<void(int)> done, int selected = 0)
{
	s_dialog.open = true;
	s_dialog.title = title;
	s_dialog.message = message;
	s_dialog.buttons = std::move(buttons);
	s_dialog.selected = selected;
	s_dialog.done = std::move(done);
}

static void tell(const std::string &title, const std::string &message)
{
	ask(title, message, {"OK"}, nullptr);
}

static void dialogKey(int key)
{
	const int n = (int)s_dialog.buttons.size();
	int chosen = -2;
	if (key == KEY_LEFT || key == KEY_BACKTAB || key == KEY_UP) s_dialog.selected = (s_dialog.selected + n - 1) % n;
	else if (key == KEY_RIGHT || key == KEY_TAB || key == KEY_DOWN) s_dialog.selected = (s_dialog.selected + 1) % n;
	else if (key == KEY_ENTER || key == ' ') chosen = s_dialog.selected;
	else if (key == KEY_ESC) chosen = n == 1 ? 0 : -1;
	else if (key > 0 && key < 128) {
		for (int i = 0; i < n; ++i)
			if (tolower(s_dialog.buttons[i][0]) == tolower(key)) chosen = i;
	}
	if (chosen >= 0) click();
	if (chosen != -2) {
		s_dialog.open = false;
		auto done = s_dialog.done;
		if (done) done(chosen);
	}
}

static void drawDialog()
{
	// a question (more than one answer) is an alert, in amber; a message is green
	const bool question = s_dialog.buttons.size() > 1;
	const uint8_t accent = question ? AMBER : G1;
	const int w = std::min(width() - 4, 52);
	// word-wrap the message
	std::vector<std::string> lines;
	std::string word, line;
	auto pushLine = [&]() { lines.push_back(line); line.clear(); };
	for (size_t i = 0; i <= s_dialog.message.size(); ++i) {
		char c = i < s_dialog.message.size() ? s_dialog.message[i] : ' ';
		if (c == '\n' || c == ' ') {
			if (utf8Length(line) + (line.empty() ? 0 : 1) + utf8Length(word) > w - 6) pushLine();
			if (!word.empty()) { if (!line.empty()) line += ' '; line += word; word.clear(); }
			if (c == '\n') pushLine();
		} else word += c;
	}
	if (!line.empty()) pushLine();
	const int h = (int)lines.size() + 6;
	const int x = (width() - w) / 2, y = (height() - h) / 2;
	fill(x, y, w, h, U' ', TEXT, BAR);
	// corner marks
	put(x, y, U'┌', accent, BAR); put(x + 1, y, U'─', accent, BAR);
	put(x + w - 1, y, U'┐', accent, BAR); put(x + w - 2, y, U'─', accent, BAR);
	put(x, y + h - 1, U'└', accent, BAR); put(x + 1, y + h - 1, U'─', accent, BAR);
	put(x + w - 1, y + h - 1, U'┘', accent, BAR); put(x + w - 2, y + h - 1, U'─', accent, BAR);
	text(x + 3, y + 1, (question ? "▲ " : "") + upper(s_dialog.title), accent, BAR);
	for (size_t i = 0; i < lines.size(); ++i) text(x + 3, y + 3 + (int)i, lines[i], TEXT, BAR);
	// the answers: the chosen one in [ ] and green
	const int n = (int)s_dialog.buttons.size();
	int total = 0;
	for (auto &b : s_dialog.buttons) total += utf8Length(b) + 4 + 4;
	int bx = x + (w - total + 4) / 2;
	for (int i = 0; i < n; ++i) {
		const bool sel = i == s_dialog.selected;
		const std::string label = upper(s_dialog.buttons[i]);
		if (sel) { text(bx, y + h - 2, "[ " + label + " ]", G1, BAR); }
		else text(bx + 2, y + h - 2, label, TEXT, BAR);
		bx += utf8Length(label) + 4 + 4;
	}
}

// ================================================================================================
// screens
// ================================================================================================
enum Screen { HOME, PLAY, REPLAYS, CREDITS, WATCH, GAME };
static Screen s_screen = HOME;
static int s_homeSel = 0;

static void go(Screen s);

// ------------------------------------------------------------------------------------------------
// exit
// ------------------------------------------------------------------------------------------------
static void askExit()
{
	ask(fetch("GUI:QuitPopupTitle", "Exit"), fetch("GUI:QuitPopupMessage", "Are you sure you want to exit?"),
		{"Yes", "No"}, [](int b) { if (b == 0) TheGameEngine->setQuitting(TRUE); }, 1);
}

// ------------------------------------------------------------------------------------------------
// home
// ------------------------------------------------------------------------------------------------
static const char *const HOME_ITEMS[] = {"Play", "Load Replay", "Credits", "Exit"};
static const int HOME_COUNT = 4;

static void homeChoose(int i)
{
	click();
	switch (i) {
		case 0: go(PLAY); break;
		case 1: go(REPLAYS); break;
		case 2: go(CREDITS); break;
		case 3: askExit(); break;
	}
}

static void homeKey(int key)
{
	if (key == KEY_UP || key == KEY_BACKTAB) s_homeSel = (s_homeSel + HOME_COUNT - 1) % HOME_COUNT;
	else if (key == KEY_DOWN || key == KEY_TAB) s_homeSel = (s_homeSel + 1) % HOME_COUNT;
	else if (key == KEY_HOME) s_homeSel = 0;
	else if (key == KEY_END) s_homeSel = HOME_COUNT - 1;
	else if (key == KEY_ENTER || key == ' ') homeChoose(s_homeSel);
	else if (key == KEY_ESC) askExit();
	else if (key > 0 && key < 128) {
		for (int i = 0; i < HOME_COUNT; ++i)
			if (tolower(HOME_ITEMS[i][0]) == tolower(key)) { s_homeSel = i; homeChoose(i); }
		if (tolower(key) == 'x') { s_homeSel = 3; askExit(); }
	}
}

static void homeDraw()
{
	clear(BG);
	const TermStats::Snapshot st = TermStats::get();
	topBar("", {{clock24(), TEXT}});
	screenFrame("MAIN", st);
	// title and menu, centred in the frame
	const int top = 3, bottom = height() - 6;	// rows available
	const bool tight = bottom - top + 1 < 9 + 1 + HOME_COUNT + 2;
	const int block = (tight ? 7 : 9) + (tight ? 1 : 2) + HOME_COUNT;
	int y = top + std::max(0, (bottom - top + 1 - block) / 2);
	y = drawTitle(y, tight) + (tight ? 1 : 2);
	const int mw = 28, mx = (width() - mw) / 2;
	for (int i = 0; i < HOME_COUNT; ++i) {
		const bool sel = i == s_homeSel;
		if (sel) { put(mx, y + i, U'[', G1, BG); put(mx + mw - 1, y + i, U']', G1, BG); }
		text(mx + 2, y + i, upper(HOME_ITEMS[i]), sel ? G1 : TEXT, BG);
	}
	// the live graphs, set into the bottom edge of the frame
	struct Seg { std::string label, pic, value; uint8_t color; };
	std::vector<Seg> segs;
	const size_t n = width() >= 80 ? 10 : 6;
	char pct[16];
	snprintf(pct, sizeof(pct), "%d%%", st.cpu.empty() ? 0 : (int)(st.cpu.back() * 100 + 0.5f));
	segs.push_back({"CPU", brailleColumns(st.cpu, n), pct, G1});
	segs.push_back({"↓", brailleColumns(scaled(st.down), n), TermStats::rate(st.down.empty() ? 0 : st.down.back()), G1});
	segs.push_back({"↑", brailleColumns(scaled(st.up), n), TermStats::rate(st.up.empty() ? 0 : st.up.back()), G3});
	int total = 0;
	for (auto &sg : segs) total += utf8Length(sg.label) + (int)n + utf8Length(sg.value) + 4;
	const int gap = std::max(1, (width() - 8 - total) / ((int)segs.size() - 1));
	int x = 4;
	const int gy = height() - 3;
	for (auto &sg : segs) {
		x += text(x, gy, " " + sg.label + " ", DIM, BG);
		x += text(x, gy, sg.pic, sg.color, BG);
		x += text(x, gy, " " + sg.value + " ", TEXT, BG);
		x += gap;
	}
	keyBar({{"↑↓", "select"}, {"ENTER", "choose"}, {"ESC", "exit"}});
}

// ------------------------------------------------------------------------------------------------
// play: the game setup. Three ways to play (tabs): against the computer, on the local network
// and online. Starting the game itself comes later.
// ------------------------------------------------------------------------------------------------
enum PlayMode { MODE_AI, MODE_ONLINE };
static const char *const MODE_NAMES[] = {"SINGLE PLAYER", "PLAY ONLINE"};
static const int NUM_MODES = 2;
enum SlotType { SLOT_YOU, SLOT_OPEN, SLOT_CLOSED, SLOT_EASY, SLOT_MEDIUM, SLOT_HARD, SLOT_REMOTE };	// (SLOT_REMOTE: another player, online)
static const char *const SLOT_NAMES[] = {"", "Open", "Closed", "Easy AI", "Medium AI", "Hard AI", ""};
static const int MAX_SLOTS = 8;

// eight colours that are easy to tell apart (256-colour terminal codes)
struct PlayerColor { const char *name; uint8_t cell; };
static const PlayerColor COLORS[] = {
	{"Red", 196}, {"Blue", 33}, {"Green", 46}, {"Yellow", 226}, {"Orange", 208}, {"Cyan", 51}, {"Purple", 135}, {"Pink", 213}};
static const int NUM_COLORS = 8;

// the armies; 0 = random. (side: the engine's side name, for when the game starts)
// (tmpl: the player template)
struct Army { const char *name; const char *side; const char *tmpl; };
static const Army ARMIES[] = {{"Random", "", ""}, {"East", "East", "FactionEast"}, {"West", "West", "FactionWest"}, {"Resistance", "Resistance", "FactionResistance"}};
static const int NUM_ARMIES = 4;

// starting money, as the original game offers it
static const UnsignedInt CASH[] = {5000, 10000, 20000, 50000};
static const int NUM_CASH = 4, DEFAULT_CASH = 1;

// how long a game lasts: everything (building, earning money, moving) is slowed to fit
struct Speed { const char *name; const char *length; };
static const Speed SPEEDS[] = {{"Quick", "about 20 minutes"}, {"Standard", "about 1 hour"}, {"Epic", "about 3 hours"},
	{"Marathon", "about 12 hours"}, {"Endurance", "about 24 hours"}};
static const int NUM_SPEEDS = 5, DEFAULT_SPEED = 1;

// the ten maps (made by contentpack with mapgen.h), then a map made for each game
struct MapDef { const char *name; int players; const char *folder; };	// (the maps are made by contentpack)
static const MapDef MAPS[] = {
	{"Map 1", 2, "Map01"}, {"Map 2", 2, "Map02"}, {"Map 3", 3, "Map03"}, {"Map 4", 3, "Map04"}, {"Map 5", 4, "Map05"},
	{"Map 6", 4, "Map06"}, {"Map 7", 6, "Map07"}, {"Map 8", 6, "Map08"}, {"Map 9", 8, "Map09"}, {"Map 10", 8, "Map10"}, {"Random map", 8, ""}};
static const int NUM_MAPS = 11, RANDOM_MAP = 10;

struct Slot { int type = SLOT_CLOSED; int army = 0; int color = -1; int team = 0; int start = 0; std::string remoteName, remoteKey; };	// color -1 / start 0 = random; remote*: online players

static struct Play {
	PlayMode mode = MODE_AI;
	bool hosting = false;			// online: the setup of a game you host (else the online lobby)
	int row = 0, col = 0;				// focus: row (0 = the tabs), column within a player row
	int button = 0;					// focus on the buttons row
	std::string name;					// your player name
	Slot slots[MAX_SLOTS];
	int map = 0, cash = DEFAULT_CASH, speed = DEFAULT_SPEED;
	bool limitSuperweapons = false;
	uint32_t randomSeed = 0;			// the random map: the seed it is made from (a new one each time it is chosen, and after each game)
	int randomSize = 2400;				// the random map: its size (1200 .. 20000, both sides)
} s_play;

// sound: saved with the other sound settings in Options.ini
static struct Sound { bool loaded = false; int music = 70, effects = 70; } s_sound;	// 0 = mute

static void applySound()
{
	if (!TheAudio) return;
	const Real m = 0.0f, e = s_sound.effects / 100.0f;	// (no music)
	TheAudio->setVolume(m, (AudioAffect)(AudioAffect_Music | AudioAffect_SystemSetting));
	TheAudio->setVolume(e, (AudioAffect)(AudioAffect_Sound | AudioAffect_Sound3D | AudioAffect_Speech | AudioAffect_SystemSetting));
}

static int roundTen(Real v) { return std::max(0, std::min(100, (int)(v / 10.0f + 0.5f) * 10)); }

static void loadSound()
{
	if (s_sound.loaded || !TheAudio) return;
	s_sound.loaded = true;
	OptionPreferences prefs;
	s_sound.music = 0;
	s_sound.effects = roundTen(prefs.getSoundVolume());
	applySound();
}

static void saveSound()
{
	CreateDirectory(TheGlobalData->getPath_UserData().str(), NULL);
	OptionPreferences prefs;
	AsciiString v;
	v.format("%d", s_sound.music); prefs["MusicVolume"] = v;
	v.format("%d", s_sound.effects); prefs["SFXVolume"] = v; prefs["SFX3DVolume"] = v; prefs["VoiceVolume"] = v;
	prefs.UserPreferences::write();
}

// the rows: 0 tabs, 1..8 players, then the settings, then the buttons
enum { ROW_SPEED = MAX_SLOTS + 1, ROW_CASH, ROW_WEAPONS, ROW_EFFECTS, ROW_MAP, ROW_SIZE, ROW_BUTTONS };	// (ROW_SIZE: only for the random map)
static int setupRows() { return ROW_BUTTONS + 1; }
namespace OnlineUI { static bool inSetup(); static bool joined(); static int mySlot(); static std::vector<std::string> buttons(); static void button(const std::string &name);
	static bool key(int key); static void poll(); static void goOffline(); static void afterEdit(); static void matchFrame(); static void matchOver(); }
static bool showingSetup() { return s_play.mode == MODE_AI || (s_play.mode == MODE_ONLINE && OnlineUI::inSetup()); }
static int mapPlayers() { return MAPS[s_play.map].players; }
static bool slotUsable(int i) { return i < mapPlayers(); }	// the map has a place for it
static bool slotActive(int i) { return slotUsable(i) && s_play.slots[i].type != SLOT_CLOSED; }

static std::vector<std::string> buttonsFor()
{
	if (s_play.mode == MODE_ONLINE) return OnlineUI::buttons();
	return {"START", "BACK"};
}

// the default places: you, one Medium AI, the rest closed (online: open)
static void defaultSlots()
{
	for (int i = 0; i < MAX_SLOTS; ++i) {
		s_play.slots[i] = Slot();
		s_play.slots[i].type = i == 0 ? SLOT_YOU : (s_play.mode == MODE_ONLINE ? SLOT_OPEN : (i == 1 ? SLOT_MEDIUM : SLOT_CLOSED));
	}
}

static int randomPlayers();

// after a map change: start positions the map does not have become random
static void fitSlotsToMap()
{
	for (int i = 0; i < MAX_SLOTS; ++i) if (s_play.slots[i].start > mapPlayers()) s_play.slots[i].start = 0;
	if (s_play.row >= 1 && s_play.row <= MAX_SLOTS && !slotUsable(s_play.row - 1)) s_play.row = mapPlayers();
}

// "type,army,color,team,start" (Skirmish.ini, one per place)
static std::string slotText(const Slot &sl)
{
	char t[64];
	snprintf(t, sizeof(t), "%d,%d,%d,%d,%d", sl.type, sl.army, sl.color, sl.team, sl.start);
	return t;
}
static void slotFrom(const char *t, Slot &sl, bool you)
{
	Slot v;
	if (sscanf(t, "%d,%d,%d,%d,%d", &v.type, &v.army, &v.color, &v.team, &v.start) != 5) return;
	if (v.type < SLOT_YOU || v.type > SLOT_HARD || v.army < 0 || v.army >= NUM_ARMIES || v.color < -1 || v.color >= NUM_COLORS
		|| v.team < 0 || v.team > 4 || v.start < 0 || v.start > MAX_SLOTS) return;
	if (you) v.type = SLOT_YOU;
	else if (v.type == SLOT_YOU || v.type == SLOT_OPEN) return;
	sl = v;
}

static void playOpen()
{
	Play &p = s_play;
	p.row = 0; p.col = 0; p.button = 0; p.hosting = false;
	loadSound();
	SkirmishPreferences prefs;
	if (p.name.empty()) {
		// the saved name, or the computer's name (as the original): without the network domain, 20 letters at most
		p.name = toUtf8(prefs.getUserName());
		const size_t dot = p.name.find('.');
		if (dot != std::string::npos) p.name.resize(dot);
		if (p.name.size() > 20) p.name.resize(20);
	}
	if (p.name.empty()) p.name = "General";
	p.map = 0;
	const std::string want = prefs.getAsciiString("TermMap", AsciiString::TheEmptyString).str();
	for (int i = 0; i < NUM_MAPS; ++i) if (want == MAPS[i].name) p.map = i;
	if (const char *t = getenv("PORT_TEST_RANDOM")) {	// (tests: "seed,size": the random map made from that seed, that size)
		unsigned seed = 0; int size = 0;
		if (sscanf(t, "%u,%d", &seed, &size) == 2) { p.map = RANDOM_MAP; p.randomSeed = seed | 1; p.randomSize = size; }
	}
	const UnsignedInt cash = prefs.getStartingCash().countMoney();
	p.cash = DEFAULT_CASH;
	for (int i = 0; i < NUM_CASH; ++i) if (CASH[i] == cash) p.cash = i;
	p.speed = std::max(0, std::min(NUM_SPEEDS - 1, prefs.getInt("GameSpeed", DEFAULT_SPEED)));
	p.limitSuperweapons = prefs.getSuperweaponRestricted();
	defaultSlots();
	if (p.mode == MODE_AI)
		for (int i = 0; i < MAX_SLOTS; ++i) {
			AsciiString key;
			key.format("Slot%d", i + 1);
			AsciiString v = prefs.getAsciiString(key, AsciiString::TheEmptyString);
			if (!v.isEmpty()) slotFrom(v.str(), p.slots[i], i == 0);
		}
	fitSlotsToMap();
}

static void savePlayPrefs()
{
	CreateDirectory(TheGlobalData->getPath_UserData().str(), NULL);	// (a new player's folder may not exist yet)
	SkirmishPreferences prefs;
	UnicodeString u;
	u.translate(AsciiString(s_play.name.c_str()));
	prefs["UserName"] = UnicodeStringToQuotedPrintable(u);
	prefs["TermMap"] = MAPS[s_play.map].name;
	Money m;
	m.deposit(CASH[s_play.cash], FALSE);
	prefs.setStartingCash(m);
	prefs.setSuperweaponRestricted(s_play.limitSuperweapons);
	prefs.setInt("GameSpeed", s_play.speed);
	if (s_play.mode == MODE_AI)
		for (int i = 0; i < MAX_SLOTS; ++i) {
			AsciiString key;
			key.format("Slot%d", i + 1);
			prefs[key] = slotText(s_play.slots[i]).c_str();
		}
	prefs.UserPreferences::write();	// (SkirmishPreferences::write needs the old window-based setup screen)
	saveSound();
}

static std::string colorName(int c) { return c < 0 ? "Random" : COLORS[c].name; }
static uint8_t colorCell(int c) { return c < 0 ? TEXT : COLORS[c].cell; }

// is a colour / start position taken by another place?
static bool colorTaken(int c, int except)
{
	for (int i = 0; i < MAX_SLOTS; ++i) if (i != except && slotActive(i) && s_play.slots[i].color == c) return true;
	return false;
}
static bool startTaken(int st, int except)
{
	for (int i = 0; i < MAX_SLOTS; ++i) if (i != except && slotActive(i) && s_play.slots[i].start == st) return true;
	return false;
}

static void startSkirmish();

static void playStart()
{
	Play &p = s_play;
	int players = 0, ais = 0, open = 0;
	for (int i = 0; i < MAX_SLOTS; ++i) {
		if (!slotUsable(i)) continue;
		const Slot &sl = p.slots[i];
		if (sl.type == SLOT_YOU) ++players;
		else if (sl.type >= SLOT_EASY) ++ais;
		else if (sl.type == SLOT_OPEN) ++open;
	}
	for (int i = 0; i < MAX_SLOTS; ++i) if (slotUsable(i) && p.slots[i].type == SLOT_REMOTE) ++players;
	if (players + ais + open < 2) { tell("Start", "Add at least one opponent: set a player to an AI."); return; }
	// the teams must not all be the same
	int team = -1; bool oneTeam = true;
	for (int i = 0; i < MAX_SLOTS; ++i) {
		if (!slotActive(i)) continue;
		const Slot &sl = p.slots[i];
		if (sl.team == 0) { oneTeam = false; break; }
		if (team < 0) team = sl.team; else if (team != sl.team) oneTeam = false;
	}
	if (oneTeam) { tell("Start", "Everyone is on the same team: put someone on another team."); return; }
	savePlayPrefs();
	if (p.mode == MODE_ONLINE) {
		if (open) { tell("Start", "Wait for players to join, or close the open places."); return; }
		OnlineUI::button("START");
		return;
	}
	startSkirmish();
}

static void playButton(int b)
{
	click();
	const std::string name = buttonsFor()[(size_t)std::min(b, (int)buttonsFor().size() - 1)];
	if (s_play.mode == MODE_ONLINE) {
		if (name == "START") playStart(); else OnlineUI::button(name);
		return;
	}
	if (name == "BACK") {
		savePlayPrefs();
		go(HOME);
	} else if (name == "START") playStart();
}

static void cycle(int &v, int n, int d) { v = ((v + d) % n + n) % n; }

// the next row up or down that can take the focus (player places the map has no room for are skipped)
static int nextRow(int row, int d, int rows)
{
	for (int r = row + d; r >= 0 && r < rows; r += d)
		if (!showingSetup() || ((r < 1 || r > MAX_SLOTS || slotUsable(r - 1)) && (r != ROW_SIZE || s_play.map == RANDOM_MAP))) return r;
	return row;
}

static void typeName(int key)
{
	std::string &n = s_play.name;
	if (key == KEY_BACKSPACE || key == KEY_DELETE) { if (!n.empty()) n.pop_back(); }
	else if (((key >= 'A' && key <= 'Z') || (key >= 'a' && key <= 'z') || (key >= '0' && key <= '9') || key == ' ' || key == '.' || key == '_' || key == '-') && n.size() < 20)
		n += (char)key;	// (names: at most 20 characters, the ones the others see too: letters, digits, space . _ -)
}

static void playKeyInner(int key);

static void playKey(int key)
{
	Play &p = s_play;
	if (p.mode == MODE_ONLINE) {
		if (OnlineUI::key(key)) return;
		if (OnlineUI::inSetup() && p.row >= 1 && key != KEY_UP && key != KEY_DOWN && key != KEY_ESC && key != KEY_ENTER && p.row != ROW_BUTTONS && p.row != ROW_EFFECTS) {
			// online: the host sets everything but the other players' places; a player only their own place
			const int i = p.row - 1;
			if (OnlineUI::joined() && !(p.row <= MAX_SLOTS && i == OnlineUI::mySlot())) return;
			if (p.row <= MAX_SLOTS && p.slots[i].type == SLOT_REMOTE) return;
			if (p.row <= MAX_SLOTS && p.slots[i].type == SLOT_YOU && p.col == 0) { if (key == KEY_TAB) p.col = 1; return; }	// (the name is fixed while online)
			playKeyInner(key);
			OnlineUI::afterEdit();
			return;
		}
	}
	playKeyInner(key);
}

static void playKeyInner(int key)
{
	Play &p = s_play;
	const bool setup = showingSetup();
	const int rows = setup ? setupRows() : 3;	// lobby: tabs, name, buttons
	const int buttonsRow = setup ? ROW_BUTTONS : 2;
	const int nb = (int)buttonsFor().size();
	if (key == KEY_ESC) { playButton(nb - 1); return; }	// = Back
	if (key == KEY_UP) { p.row = nextRow(p.row, -1, rows); return; }
	if (key == KEY_DOWN || (key == KEY_ENTER && p.row == 0)) { p.row = nextRow(p.row, 1, rows); return; }
	// the tabs
	if (p.row == 0) {
		if (key == KEY_LEFT || key == KEY_RIGHT || key == KEY_TAB || key == KEY_BACKTAB) {
			int m = p.mode;
			cycle(m, NUM_MODES, (key == KEY_LEFT || key == KEY_BACKTAB) ? -1 : 1);
			if (p.mode == MODE_ONLINE && OnlineUI::inSetup()) { tell("Online", "Leave the game first (LEAVE)."); return; }
			savePlayPrefs();	// (keeps the AI setup for when you come back to it)
			p.mode = (PlayMode)m;	// (online stays online: only GO OFFLINE goes offline)
			playOpen();
		}
		return;
	}
	// the buttons
	if (p.row == buttonsRow) {
		if (key == KEY_LEFT || key == KEY_BACKTAB) cycle(p.button, nb, -1);
		else if (key == KEY_RIGHT || key == KEY_TAB) cycle(p.button, nb, 1);
		else if (key == KEY_ENTER || key == ' ') playButton(p.button);
		return;
	}
	if (key == KEY_ENTER) { p.row = buttonsRow; p.button = 0; return; }	// Enter on a setting: go to the buttons
	const int d = key == KEY_LEFT ? -1 : key == KEY_RIGHT ? 1 : 0;
	// the online lobby: your name
	if (!setup) {
		if (p.row == 1) typeName(key);
		return;
	}
	// a player row: Tab moves between its fields, left/right changes the field
	if (p.row >= 1 && p.row <= MAX_SLOTS) {
		const int i = p.row - 1;
		Slot &sl = p.slots[i];
		const int fields = sl.type == SLOT_CLOSED || sl.type == SLOT_OPEN ? 1 : 5;
		if (key == KEY_TAB) { cycle(p.col, fields, 1); return; }
		if (key == KEY_BACKTAB) { cycle(p.col, fields, -1); return; }
		if (p.col >= fields) p.col = 0;
		if (p.col == 0 && sl.type == SLOT_YOU) { typeName(key); return; }
		if (!d) return;
		if (p.col == 0) {	// who plays this place
			std::vector<int> types;
			if (p.mode == MODE_ONLINE) types.push_back(SLOT_OPEN);
			types.insert(types.end(), {SLOT_CLOSED, SLOT_EASY, SLOT_MEDIUM, SLOT_HARD});
			int k = (int)(std::find(types.begin(), types.end(), sl.type) - types.begin());
			if (k >= (int)types.size()) k = 0;
			cycle(k, (int)types.size(), d);
			sl.type = types[k];
			if (sl.type != SLOT_CLOSED && colorTaken(sl.color, i) && sl.color >= 0) sl.color = -1;	// (a colour taken meanwhile)
			if (sl.type != SLOT_CLOSED && sl.start && startTaken(sl.start, i)) sl.start = 0;
		} else if (p.col == 1) {	// colour: random or one nobody else has
			int c = sl.color + 1;	// 0 = random
			for (int n = 0; n <= NUM_COLORS; ++n) { cycle(c, NUM_COLORS + 1, d); if (c == 0 || !colorTaken(c - 1, i)) break; }
			sl.color = c - 1;
		} else if (p.col == 2) cycle(sl.army, NUM_ARMIES, d);
		else if (p.col == 3) cycle(sl.team, 5, d);
		else {	// start position: random or a free one
			int st = sl.start;
			const int starts = p.map == RANDOM_MAP ? randomPlayers() : mapPlayers();	// (a random map: one place per player)
			for (int n = 0; n <= starts; ++n) { cycle(st, starts + 1, d); if (st == 0 || !startTaken(st, i)) break; }
			sl.start = st;
		}
		return;
	}
	if (p.row == ROW_EFFECTS) {	// 0% is mute
		if (!d) return;
		int &v = s_sound.effects;
		v = std::max(0, std::min(100, v + 10 * d));
		applySound();
		if (TheAudio) { AudioEventRTS e(AsciiString("AlertUnitReady")); TheAudio->addAudioEvent(&e); }	// hear the new volume
		return;
	}
	if (!d) return;
	if (p.row == ROW_MAP) { cycle(p.map, NUM_MAPS, d); if (p.map == RANDOM_MAP) p.randomSeed = 0; fitSlotsToMap(); }
	else if (p.row == ROW_SIZE) p.randomSize = std::max(1200, std::min(20000, p.randomSize + d * (p.randomSize + (d > 0 ? 0 : -1) >= 10000 ? 1000 : 400)));	// (400 a step; 1000 above 10000)
	else if (p.row == ROW_CASH) cycle(p.cash, NUM_CASH, d);
	else if (p.row == ROW_SPEED) cycle(p.speed, NUM_SPEEDS, d);
	else if (p.row == ROW_WEAPONS) p.limitSuperweapons = !p.limitSuperweapons;
}

// one value with ‹ › around it when focused
static void field(int x, int y, int w, const std::string &value, bool focused, uint8_t color = TEXT)
{
	if (focused) {
		put(x, y, U'‹', G1, BG);
		text(x + 2, y, value, G1, BG, NORMAL, w - 4);
		put(x + w - 1, y, U'›', G1, BG);
	} else text(x + 2, y, value, color, BG, NORMAL, w - 4);
}

// start position k (1..n) of a blank map, as a fraction of its width and height: around a circle,
// the first one top left, so two players start in opposite corners
static void startSpot(int k, int n, float &fx, float &fy)
{
	const float a = 3.14159265f * (1.25f + 2.0f * (k - 1) / n);
	fx = 0.5f + 0.40f * cosf(a);
	fy = 0.5f + 0.40f * sinf(a);
}

// the map preview: the map drawn small (as the battle's radar style: thin lines of braille dots),
// the start positions in the colour of the player there
struct PreviewMap {
	int key = -1;	// the map (or the random map's seed and players)
	uint32_t seed = 0;
	int players = 0, size = 0;
	MapGen::Map m;
	std::vector<std::array<float, 4>> contours;	// height lines (world)
};
static PreviewMap s_preview;

// the players a random map is made for: everyone in the game (start positions beyond them become random)
static int randomPlayers()
{
	int n = 0;
	for (int i = 0; i < MAX_SLOTS; ++i) if (slotActive(i)) ++n;
	n = std::max(2, n);
	for (int i = 0; i < MAX_SLOTS; ++i) if (s_play.slots[i].start > n) s_play.slots[i].start = 0;
	return n;
}

static const PreviewMap &previewMap()
{
	Play &p = s_play;
	const bool random = p.map == RANDOM_MAP;
	if (random && !p.randomSeed) p.randomSeed = (uint32_t)(GetTickCount() * 2654435761u) | 1;
	const int players = random ? randomPlayers() : MAPS[p.map].players;
	if (s_preview.key == p.map && (!random || (s_preview.seed == p.randomSeed && s_preview.players == players && s_preview.size == p.randomSize))) return s_preview;
	s_preview = PreviewMap();
	s_preview.key = p.map;
	s_preview.seed = p.randomSeed;
	s_preview.size = p.randomSize;
	s_preview.players = players;
	s_preview.m = random ? MapGen::generateRandom(players, p.randomSeed, p.randomSize / (int)MapGen::CELL) : MapGen::generate(MapGen::MAPS[p.map]);
	const MapGen::Map &m = s_preview.m;
	for (int level = MapGen::GROUND + 5; level < 256; level += 8)
		for (int y = 0; y + 1 < m.h; ++y)
			for (int x = 0; x + 1 < m.w; ++x) {
				const float L = level;
				const float h00 = m.height[(size_t)y * m.w + x], h10 = m.height[(size_t)y * m.w + x + 1];
				const float h01 = m.height[(size_t)(y + 1) * m.w + x], h11 = m.height[(size_t)(y + 1) * m.w + x + 1];
				const int k = (h00 >= L) | (h10 >= L) << 1 | (h11 >= L) << 2 | (h01 >= L) << 3;
				if (k == 0 || k == 15) continue;
				auto at = [&](float a, float b) { return (L - a) / (b - a); };
				const float ex[4] = {x + at(h00, h10), (float)x + 1, x + at(h01, h11), (float)x};
				const float ey[4] = {(float)y, y + at(h10, h11), (float)y + 1, y + at(h00, h01)};
				static const int8_t SEGS[16][4] = {{-1}, {3, 0, -1}, {0, 1, -1}, {3, 1, -1}, {1, 2, -1}, {3, 0, 1, 2}, {0, 2, -1}, {3, 2, -1},
					{2, 3, -1}, {0, 2, -1}, {0, 1, 2, 3}, {1, 2, -1}, {1, 3, -1}, {0, 1, -1}, {3, 0, -1}, {-1}};
				auto wv = [&](float g) { return (g - MapGen::BORDER) * MapGen::CELL; };
				for (int s = 0; s < 4 && SEGS[k][s] >= 0; s += 2)
					s_preview.contours.push_back({wv(ex[SEGS[k][s]]), wv(ey[SEGS[k][s]]), wv(ex[SEGS[k][s + 1]]), wv(ey[SEGS[k][s + 1]])});
			}
	return s_preview;
}

static void mapPreview(int x0, int y0, int w, int h)
{
	const Play &p = s_play;
	const bool random = p.map == RANDOM_MAP;
	const PreviewMap &pm = previewMap();
	const MapGen::Map &m = pm.m;
	box(x0, y0, w, h, RULE, BG);
	for (int y = y0 + 1; y < y0 + h - 1; ++y) for (int x = x0 + 1; x < x0 + w - 1; ++x) put(x, y, U' ', TEXT, 16);
	// the map: a square of dots in the middle of the box (a cell is 2 x 4 dots)
	const int cw = w - 2, ch = h - 2, side = std::max(4, std::min(cw * 2, ch * 4) - 2);
	const int ox = (cw * 2 - side) / 2, oy = (ch * 4 - side) / 2;
	std::vector<uint8_t> bits((size_t)cw * ch, 0), col((size_t)cw * ch, 0), pri((size_t)cw * ch, 0);
	auto dot = [&](int px, int py, uint8_t c, uint8_t pr) {
		if (px < 0 || py < 0 || px >= cw * 2 || py >= ch * 4) return;
		const size_t i = (size_t)(py / 4) * cw + px / 2;
		if (pr < pri[i]) return;
		if (pr > pri[i]) { bits[i] = 0; pri[i] = pr; }
		static const uint8_t BIT[2][4] = {{0x01, 0x02, 0x04, 0x40}, {0x08, 0x10, 0x20, 0x80}};
		col[i] = c;
		bits[i] |= BIT[px & 1][py & 3];
	};
	auto toDot = [&](float wx, float wy, float &px, float &py) { px = ox + wx / m.size * side; py = oy + (1 - wy / m.size) * side; };
	auto line = [&](float ax, float ay, float bx, float by, uint8_t c, uint8_t pr, int dash) {
		float x0f, y0f, x1f, y1f;
		toDot(ax, ay, x0f, y0f); toDot(bx, by, x1f, y1f);
		const int n = (int)std::ceil(std::max(std::fabs(x1f - x0f), std::fabs(y1f - y0f)));
		for (int i = 0; i <= n; ++i) {
			if (dash > 1 && i % dash) continue;
			const float t = n ? (float)i / n : 0;
			const float px = x0f + (x1f - x0f) * t, py = y0f + (y1f - y0f) * t;
			if (px < ox || py < oy || px > ox + side || py > oy + side) continue;	// (the river runs past the edge)
			dot((int)px, (int)py, c, pr);
		}
	};
	for (const auto &s : pm.contours) line(s[0], s[1], s[2], s[3], 22, 2, 0);
	for (int py = oy; py <= oy + side; ++py)	// ridges hatched, water dotted
		for (int px = ox; px <= ox + side; ++px) {
			const float wx = (px - ox + 0.5f) / side * m.size, wy = (1 - (py - oy + 0.5f) / side) * m.size;
			const int gx = (int)(wx / MapGen::CELL) + MapGen::BORDER, gy = (int)(wy / MapGen::CELL) + MapGen::BORDER;
			if (gx < 0 || gy < 0 || gx >= m.w || gy >= m.h) continue;
			if (m.cliff[(size_t)gy * m.w + gx]) { if ((px + py) % 2 == 0) dot(px, py, 94, 3); }
			else if (m.height[(size_t)gy * m.w + gx] < MapGen::GROUND - 6 && py % 2 == 0 && px % 2 == 0) dot(px, py, 24, 3);
		}
	for (const auto &sh : m.shores) for (size_t i = 1; i < sh.size(); ++i) line(sh[i - 1].x, sh[i - 1].y, sh[i].x, sh[i].y, 31, 4, 0);
	for (const auto &r : m.roads) for (size_t i = 1; i < r.size(); ++i) line(r[i - 1].x, r[i - 1].y, r[i].x, r[i].y, 243, 5, 2);
	for (size_t i = 0; i < m.rail.size(); ++i) line(m.rail[i].x, m.rail[i].y, m.rail[(i + 1) % m.rail.size()].x, m.rail[(i + 1) % m.rail.size()].y, 137, 5, 0);	// the railway
	for (const auto &t : m.trees) { float px, py; toDot(t.x, t.y, px, py); dot((int)px, (int)py, m.look == MapGen::SNOW ? 253 : m.look == MapGen::DESERT ? 142 : 28, 4); }	// forests
	for (const auto &b : m.bridges) for (size_t i = 0; i < b.size(); ++i) line(b[i].x, b[i].y, b[(i + 1) % 4].x, b[(i + 1) % 4].y, 252, 6, 0);
	line(0, 0, m.size, 0, 255, 7, 0); line(m.size, 0, m.size, m.size, 255, 7, 0); line(m.size, m.size, 0, m.size, 255, 7, 0); line(0, m.size, 0, 0, 255, 7, 0);	// the edge
	for (int y = 0; y < ch; ++y)
		for (int x = 0; x < cw; ++x)
			if (bits[(size_t)y * cw + x]) put(x0 + 1 + x, y0 + 1 + y, (char32_t)(0x2800 + bits[(size_t)y * cw + x]), col[(size_t)y * cw + x], 16);
	auto mark = [&](MapGen::Pt pt, char32_t c, uint8_t fg) {
		float px, py;
		toDot(pt.x, pt.y, px, py);
		put(x0 + 1 + (int)px / 2, y0 + 1 + (int)py / 4, c, fg, 16, BOLD);
	};
	for (const auto &pt : m.houses) mark(pt, U'⌂', 245);
	for (const auto &pt : m.derricks) mark(pt, U'o', 136);
	for (const auto &t : m.tech) mark(t.first, U'+', 250);
	for (const auto &pt : m.supplies) mark(pt, U'$', 220);
	for (int k = 1; k <= (int)m.starts.size(); ++k) {
		uint8_t c = DIM;
		for (int i = 0; i < MAX_SLOTS; ++i)
			if (slotActive(i) && p.slots[i].start == k) c = colorCell(p.slots[i].color);
		mark(m.starts[(size_t)k - 1], U'0' + k, c);
	}
	// the name in the top edge; size, supplies and players in the bottom edge
	text(x0 + 2, y0, " " + std::string(random ? "Random map (new for each game)" : MAPS[p.map].name) + " ", TEXT, BG, NORMAL, w - 4);
	char d[96];	// (the players first: on a narrow box the rest is cut)
	snprintf(d, sizeof(d), " %d players · %d x %d · %d $%s ", (int)m.starts.size(), (int)m.size, (int)m.size, (int)m.supplies.size(), m.river.empty() ? "" : " · river");
	text(x0 + 2, y0 + h - 1, d, DIM, BG, NORMAL, w - 4);
}

static int templateFor(const struct Army &a);
namespace Game { static void note(const std::string &text, uint8_t color); static void playerLeft(const std::string &name); static void endNow(bool victory, const std::string &why); static void endNeutral(const std::string &why);
	static void setRequest(const std::string &text); static int takeRequestAnswer();
	static void endInfo(bool &started, bool &ended, bool &victory, bool &neutral, bool &surrendered); }
#include "termonline.h"

static void playDraw()
{
	Play &p = s_play;
	if (p.mode == MODE_ONLINE) OnlineUI::poll();
	clear(BG);
	const TermStats::Snapshot st = TermStats::get();
	topBar("", trafficItems());
	screenFrame("PLAY", st);
	const int W0 = width(), H0 = height();
	if (showingSetup() && (W0 < 80 || H0 < 24)) {
		centerText(H0 / 2, "Please make the terminal window at least 80x24 for the game setup.", TEXT, BG);
		keyBar({{"ESC", "back"}});
		return;
	}
	// the tabs
	int x = 4;
	for (int i = 0; i < NUM_MODES; ++i) {
		const bool sel = i == p.mode;
		const std::string t = MODE_NAMES[i];
		text(x, 3, t, sel ? G1 : (p.row == 0 ? TEXT : DIM), BG);
		if (sel) for (int k = 0; k < utf8Length(t); ++k) put(x + k, 4, U'━', p.row == 0 ? G1 : G3, BG);
		x += utf8Length(t) + 4;
	}
	for (int k = 4; k < W0 - 4; ++k) if (cellAt(k, 4)->ch == U' ') put(k, 4, U'─', RULE, BG);
	std::vector<std::string> buttons = buttonsFor();
	int y = 6;
	if (showingSetup()) {
		// the space between the tabs and the buttons: the table and the settings on the left, the map on the right
		const int left = 5, right = W0 - 5;			// columns used (inside the frame, after the ▸ column)
		const int top = 5;
		const int bottom = H0 - 6 - top + 1 >= 1 + MAX_SLOTS + 6 ? H0 - 6 : H0 - 5;	// rows used (the buttons are at H0 - 4)
		const int NSET = 6;							// settings rows (the last: the random map's size, or empty)
		int spare = (bottom - top + 1) - (1 + MAX_SLOTS + NSET);
		const int gapTop = std::min(1, std::max(0, spare)); spare -= gapTop;
		const int setStep = spare >= NSET - 1 + 1 ? 2 : 1; if (setStep == 2) spare -= NSET - 1;
		const int tableTop = top + gapTop;
		const int setTop = bottom - (NSET - 1) * setStep;	// the settings end at the bottom; the rest is between them and the table
		const int setBottom = setTop + (NSET - 1) * setStep;
		// widths: the table needs 50 columns; the map takes the rest, up to square
		const int TABLE_MIN = 50, total = right - left + 1;
		const int ph = setBottom - tableTop + 1;
		int pw = std::min(2 * ph + 2, total - TABLE_MIN - 3);
		if (pw < 14) pw = 0;
		const int tableW = total - (pw ? pw + 3 : 0);
		const int extra = std::max(0, tableW - TABLE_MIN);
		const int nameGrow = std::min(9, extra), rest = extra - nameGrow;	// (the name column first: up to 20 characters and the cursor)
		const int wName = 16 + nameGrow + rest * 25 / 100, wCol = 10 + rest * 20 / 100, wArmy = 14 + rest * 25 / 100, wTeam = 5 + rest * 10 / 100;
		const int cName = left, cCol = cName + wName, cArmy = cCol + wCol, cTeam = cArmy + wArmy, cStart = cTeam + wTeam;
		const int wStart = left + tableW - cStart;
		// players: name, colour, army, team, start position
		y = tableTop;
		text(cName + 2, y, "PLAYER", DIM, BG); text(cCol + 2, y, "COLOR", DIM, BG); text(cArmy + 2, y, "ARMY", DIM, BG);
		text(cTeam + 2, y, "TEAM", DIM, BG); text(cStart + 2, y, "START", DIM, BG);
		++y;
		for (int i = 0; i < MAX_SLOTS; ++i, ++y) {
			const Slot &sl = p.slots[i];
			const bool rowFocus = p.row == i + 1;
			if (!slotUsable(i)) { text(cName + 2, y, "-", RULE, BG); continue; }
			if (rowFocus) put(4, y, U'▸', G1, BG);
			const bool closed = sl.type == SLOT_CLOSED;
			std::string who = sl.type == SLOT_YOU ? p.name + (rowFocus && p.col == 0 && p.mode == MODE_AI && (Term::frame() / 15) % 2 ? "_" : "") :
				sl.type == SLOT_REMOTE ? sl.remoteName : SLOT_NAMES[sl.type];
			field(cName, y, wName, who, rowFocus && p.col == 0, sl.type == SLOT_YOU ? G2 : closed ? DIM : TEXT);
			if (closed || sl.type == SLOT_OPEN) continue;
			field(cCol, y, wCol, colorName(sl.color), rowFocus && p.col == 1, colorCell(sl.color));
			field(cArmy, y, wArmy, ARMIES[sl.army].name, rowFocus && p.col == 2);
			char t[8]; snprintf(t, sizeof(t), "%d", sl.team);
			field(cTeam, y, wTeam, sl.team ? t : "-", rowFocus && p.col == 3);
			snprintf(t, sizeof(t), "%d", sl.start);
			field(cStart, y, std::min(wStart, 8), sl.start ? t : "?", rowFocus && p.col == 4);
		}
		// the map preview, right of the table, as tall as the table and the settings
		if (pw) mapPreview(right - pw + 1, tableTop, pw, ph);
		// the settings, their values under the COLOR column
		y = setTop;
		const int cValue = std::max(cCol, left + 21), wValue = left + tableW - cValue;
		auto label = [&](int row, const char *name) {
			if (p.row == row) put(4, y, U'▸', G1, BG);
			text(cName + 2, y, name, DIM, BG);
		};
		auto setting = [&](int row, const char *name, const std::string &value) {
			label(row, name);
			field(cValue, y, std::min(wValue, 34), value, p.row == row);
			y += setStep;
		};
		char text1[64];
		snprintf(text1, sizeof(text1), "%s · %s", SPEEDS[p.speed].name, SPEEDS[p.speed].length);
		setting(ROW_SPEED, "GAME SPEED", text1);
		snprintf(text1, sizeof(text1), "$%u,%03u", CASH[p.cash] / 1000, CASH[p.cash] % 1000);
		setting(ROW_CASH, "STARTING CASH", text1);
		setting(ROW_WEAPONS, "LIMIT SUPERWEAPONS", p.limitSuperweapons ? "Yes" : "No");
		auto vol = [](int v) { char b[16]; if (v == 0) snprintf(b, sizeof(b), "Mute"); else snprintf(b, sizeof(b), "%d%%", v); return std::string(b); };
		setting(ROW_EFFECTS, "SOUND VOLUME", vol(s_sound.effects));
		snprintf(text1, sizeof(text1), "%s · %d players", MAPS[p.map].name, mapPlayers());
		setting(ROW_MAP, "MAP", p.map == RANDOM_MAP ? std::string("Random map (a new one)") : std::string(text1));
		if (p.map == RANDOM_MAP) {
			snprintf(text1, sizeof(text1), "%d x %d", p.randomSize, p.randomSize);
			setting(ROW_SIZE, "MAP SIZE", text1);
		}
	} else if (p.mode == MODE_ONLINE) OnlineUI::drawLobby(y, W0, H0);	// (offline or online, not in a game)
	if (p.mode == MODE_ONLINE && showingSetup()) OnlineUI::drawSetupExtras(W0, H0);
	// the buttons
	const int by = H0 - 4;
	const bool bf = p.row == (showingSetup() ? ROW_BUTTONS : OnlineUI::lobbyButtonsRow());
	int total = 0;
	for (auto &b : buttons) total += utf8Length(b) + 4 + 3;
	int bx = (W0 - total + 3) / 2;
	for (int i = 0; i < (int)buttons.size(); ++i) {
		const bool sel = bf && i == p.button;
		if (sel) text(bx, by, "[ " + buttons[i] + " ]", G1, BG);
		else text(bx + 2, by, buttons[i], bf ? TEXT : DIM, BG);
		bx += utf8Length(buttons[i]) + 4 + 3;
	}
	// the keys for what has the focus
	if (p.mode == MODE_ONLINE && OnlineUI::drawCard(W0, H0)) return;	// (a player's Service Record, over the lobby)
	if (p.mode == MODE_ONLINE && OnlineUI::drawInput(W0, H0)) return;	// (typing, or a router question)
	if (p.mode == MODE_ONLINE && OnlineUI::online() && !showingSetup() && p.row == OnlineUI::LOBBY_LISTS_ROW) keyBar({{"↑↓", "choose"}, {"←→", "games / players"}, {"ENTER", OnlineUI::s_listFocus == 1 ? "service record" : "join"}, {"B", "block"}, {"ESC", "back"}});
	else if (p.mode == MODE_ONLINE && showingSetup() && OnlineUI::hosting() && OnlineUI::hasRequests()) keyBar({{"A", "accept"}, {"D", "decline"}, {"T", "chat"}, {"↑↓", "row"}, {"ESC", "leave"}});
	else if (p.mode == MODE_ONLINE && showingSetup()) keyBar({{"↑↓", "row"}, {"TAB", "field"}, {"←→", "change"}, {"T", "chat"}, {"ESC", "leave"}});
	else if (p.row == 0) keyBar({{"←→", "single player / online"}, {"↓", "settings"}, {"ESC", "back"}});
	else if (bf) keyBar({{"←→", "button"}, {"ENTER", "choose"}, {"↑", "settings"}, {"ESC", "back"}});
	else if (showingSetup() && (p.row <= MAX_SLOTS || false))
		keyBar({{"↑↓", "row"}, {"TAB", "field"}, {"←→", "change"}, {"ENTER", "buttons"}, {"ESC", "back"}});
	else keyBar({{"↑↓", "row"}, {"←→", "change"}, {"ENTER", "buttons"}, {"ESC", "back"}});
}

// ------------------------------------------------------------------------------------------------
// replays
// ------------------------------------------------------------------------------------------------
struct ReplayEntry {
	std::string file;		// file name in the replay folder
	std::string name, date, map, version;
	bool sameVersion = true;
};
static std::vector<ReplayEntry> s_replays;
static int s_replaySel = 0, s_replayTop = 0;

static void loadReplayList()
{
	s_replays.clear();
	if (!TheRecorder || !TheMapCache) return;
	AsciiString search = "*";
	search.concat(TheRecorder->getReplayExtention());
	FilenameList files;
	TheFileSystem->getFileListInDirectory(TheRecorder->getReplayDir(), search, files, TRUE);
	const bool trace = getenv("PORT_TRACE") != NULL;
	if (trace) fprintf(stderr, "[replays] %d files in %s\n", (int)files.size(), TheRecorder->getReplayDir().str());
	TheMapCache->updateCache();
	AsciiString last = TheRecorder->getLastReplayFileName();
	last.concat(TheRecorder->getReplayExtention());
	for (FilenameListIter it = files.begin(); it != files.end(); ++it) {
		AsciiString path = *it;
		const char *slash = path.reverseFind('\\');
		const char *slash2 = path.reverseFind('/');
		if (slash2 > slash) slash = slash2;
		AsciiString file;
		file.set(slash ? slash + 1 : path.str());
		RecorderClass::ReplayHeader header;
		header.forPlayback = FALSE;
		header.filename = file;
		if (!TheRecorder->readReplayHeader(header)) { if (trace) fprintf(stderr, "[replays] %s: no header (version '%s' options '%s')\n", file.str(), toUtf8(header.versionString).c_str(), header.gameOptions.str()); continue; }
		ReplayGameInfo info;
		if (!ParseAsciiStringToGameInfo(&info, header.gameOptions)) { if (trace) fprintf(stderr, "[replays] %s: bad options %s\n", file.str(), header.gameOptions.str()); continue; }
		ReplayEntry e;
		e.file = file.str();
		std::string base = e.file.substr(0, e.file.size() - TheRecorder->getReplayExtention().getLength());
		e.name = file.compareNoCase(last) == 0 ? fetch("GUI:LastReplay", "Last Replay") : base;
		char date[64];
		snprintf(date, sizeof(date), "%04d-%02d-%02d %02d:%02d", header.timeVal.wYear, header.timeVal.wMonth,
			header.timeVal.wDay, header.timeVal.wHour, header.timeVal.wMinute);
		e.date = date;
		const MapMetaData *md = TheMapCache->findMap(info.getMap());
		if (md) {
			e.map = toUtf8(md->m_displayName);
			const size_t k = e.map.rfind(" (");	// (without the engine's " (players)")
			if (k != std::string::npos && e.map.back() == ')') e.map.resize(k);
		}
		else {
			e.map = info.getMap().str();
			size_t s = e.map.find_last_of("\\/");
			if (s != std::string::npos) e.map = e.map.substr(s + 1);
		}
		e.version = toUtf8(header.versionString);
		e.sameVersion = TheVersion && header.versionString == TheVersion->getUnicodeVersion() &&
			header.versionNumber == TheVersion->getVersionNumber() && header.exeCRC == TheGlobalData->m_exeCRC &&
			header.iniCRC == TheGlobalData->m_iniCRC;
		s_replays.push_back(e);
	}
	if (s_replaySel >= (int)s_replays.size()) s_replaySel = std::max(0, (int)s_replays.size() - 1);
}

static void startReplay(const std::string &file)
{
	AsciiString name = file.c_str();
	// loading the map takes a moment and draws nothing: say so first
	clear(BG);
	topBar("", {{clock24(), TEXT}});
	centerText(height() / 2, "Loading the replay...", G1, BG);
	flush();
	if (!TheRecorder->playbackFile(name)) {
		tell("Load Replay", "This replay could not be started.");
		return;
	}
	go(WATCH);
}

static void watchSelected()
{
	if (s_replays.empty()) return;
	const ReplayEntry &e = s_replays[s_replaySel];
	if (!e.sameVersion || TheRecorder->testVersionPlayback(AsciiString(e.file.c_str()))) {
		std::string file = e.file;
		ask(fetch("GUI:OlderReplayVersionTitle", "Different version"),
			"This replay was recorded with a different version of the game and may not play back correctly. Watch it anyway?",
			{"Watch", "Cancel"}, [file](int b) { if (b == 0) startReplay(file); }, 0);
		return;
	}
	startReplay(e.file);
}

static void deleteSelected()
{
	if (s_replays.empty()) return;
	std::string file = s_replays[s_replaySel].file;
	std::string name = s_replays[s_replaySel].name;
	ask(fetch("GUI:DeleteFile", "Delete"), "Delete the replay \"" + name + "\"?", {"Yes", "No"},
		[file](int b) {
			if (b != 0) return;
			AsciiString path = TheRecorder->getReplayDir();
			path.concat(file.c_str());
			if (DeleteFile(path.str()) == 0) tell("Delete", "The replay could not be deleted.");
			loadReplayList();
		}, 1);
}

static void replaysKey(int key)
{
	const int n = (int)s_replays.size();
	if (key == KEY_UP && s_replaySel > 0) --s_replaySel;
	else if (key == KEY_DOWN && s_replaySel < n - 1) ++s_replaySel;
	else if (key == KEY_PAGEUP) s_replaySel = std::max(0, s_replaySel - 10);
	else if (key == KEY_PAGEDOWN) s_replaySel = std::max(0, std::min(n - 1, s_replaySel + 10));
	else if (key == KEY_HOME) s_replaySel = 0;
	else if (key == KEY_END) s_replaySel = std::max(0, n - 1);
	else if (key == KEY_ENTER || key == 'w' || key == 'W') watchSelected();
	else if (key == KEY_DELETE || key == 'd' || key == 'D' || key == KEY_BACKSPACE) deleteSelected();
	else if (key == KEY_ESC || key == 'b' || key == 'B') go(HOME);
}

static void replaysDraw()
{
	clear(BG);
	const TermStats::Snapshot st = TermStats::get();
	topBar("", trafficItems());
	screenFrame("REPLAYS", st);
	char count[48];
	snprintf(count, sizeof(count), "·  %d recording%s", (int)s_replays.size(), s_replays.size() == 1 ? "" : "s");
	text(4, 3, "LOAD REPLAY", G1, BG);
	text(17, 3, count, DIM, BG);
	for (int x = 4; x < width() - 4; ++x) put(x, 4, U'─', RULE, BG);
	// columns: name, map, date, version
	const int inner = width() - 12;
	const int dateW = 16, verW = std::min(12, inner / 6);
	const int rest = inner - dateW - verW - 3;
	const int nameW = rest / 2, mapW = rest - nameW;
	const int cx[4] = {6, 6 + nameW + 1, 6 + nameW + 1 + mapW + 1, 6 + nameW + 1 + mapW + 1 + dateW + 1};
	text(cx[0], 5, "NAME", DIM, BG);
	text(cx[1], 5, "MAP", DIM, BG);
	text(cx[2], 5, "DATE", DIM, BG);
	text(cx[3], 5, "VERSION", DIM, BG, NORMAL, verW);
	const int rows = height() - 10;
	if (s_replays.empty()) {
		centerText(height() / 2, "There are no replays yet. Every game you play is saved here.", DIM, BG);
	} else {
		if (s_replaySel < s_replayTop) s_replayTop = s_replaySel;
		if (s_replaySel >= s_replayTop + rows) s_replayTop = s_replaySel - rows + 1;
		for (int r = 0; r < rows && s_replayTop + r < (int)s_replays.size(); ++r) {
			const ReplayEntry &e = s_replays[s_replayTop + r];
			const bool sel = s_replayTop + r == s_replaySel;
			const uint8_t fg = sel ? G1 : (e.sameVersion ? TEXT : DIM);
			const int y = 6 + r;
			if (sel) put(4, y, U'▸', G1, BG);
			text(cx[0], y, e.name, fg, BG, NORMAL, nameW);
			text(cx[1], y, e.map, fg, BG, NORMAL, mapW);
			text(cx[2], y, e.date, fg, BG, NORMAL, dateW);
			text(cx[3], y, e.version, fg, BG, NORMAL, verW);
		}
	}
	if (s_replays.empty()) keyBar({{"ESC", "back"}});
	else keyBar({{"↑↓", "select"}, {"ENTER", "watch"}, {"D", "delete"}, {"ESC", "back"}});
}

// ------------------------------------------------------------------------------------------------
// credits
// ------------------------------------------------------------------------------------------------
struct CreditLine { std::string a, b; int style; };
static std::vector<CreditLine> s_credits;
static int s_creditsStart = 0;

static void loadCredits()
{
	s_credits.clear();
	CreditsManager *credits = new CreditsManager;
	TheCredits = credits;	// the INI parser fills TheCredits
	try { credits->load(); } catch (...) {}
	for (CreditsLine *line : credits->getLines()) {
		CreditLine l;
		l.style = line->m_style;
		l.a = toUtf8(line->m_text);
		if (size_t at = l.a.find("{version}"); at != std::string::npos) {
			const std::string v = Update::installedVersion();
			l.a.replace(at, 9, v.empty() ? "development version" : "Version " + v);
		}
		l.b = line->m_useSecond ? toUtf8(line->m_secondText) : std::string();
		s_credits.push_back(l);
	}
	credits->reset();
	delete credits;
	TheCredits = NULL;
	s_creditsStart = Term::frame();
}

static void creditsDraw()
{
	clear(BG);
	const TermStats::Snapshot st = TermStats::get();
	topBar("", trafficItems());
	screenFrame("CREDITS", st);	// (the page's frame stays; the names scroll inside it)
	// scroll up one line every 15 frames (two lines a second): from just above the frame's bottom
	// edge to just below its top edge
	const int areaTop = 3, areaBottom = height() - 4;
	const int scroll = (int)(Term::frame() - s_creditsStart) / 15;
	const int top = areaBottom - scroll;
	// the white text: each paragraph (its lines in a row) wrapped to one width, justified, the block's left edge
	// lined up; the titles (green) centred
	const int W = std::max(20, std::min(67, width() - 9)), x0 = (width() - W) / 2;
	std::vector<CreditLine> lines;
	for (size_t i = 0; i < s_credits.size();) {
		if (s_credits[i].style != CREDIT_STYLE_NORMAL) { lines.push_back(s_credits[i++]); continue; }
		std::vector<std::string> words;
		for (; i < s_credits.size() && s_credits[i].style == CREDIT_STYLE_NORMAL; ++i) {
			std::istringstream ws(s_credits[i].a);
			for (std::string w; ws >> w;) words.push_back(w);
		}
		std::vector<std::vector<std::string>> rows(1);
		int len = 0;
		for (const std::string &w : words) {
			const int wl = utf8Length(w);
			if (!rows.back().empty() && len + 1 + wl > W) { rows.emplace_back(); len = 0; }
			len += (rows.back().empty() ? 0 : 1) + wl;
			rows.back().push_back(w);
		}
		for (size_t r = 0; r < rows.size(); ++r) {
			std::string out;
			const bool last = r + 1 == rows.size();
			int chars = 0;
			for (const std::string &w : rows[r]) chars += utf8Length(w);
			const int gaps = (int)rows[r].size() - 1, spare = W - chars;
			for (size_t k = 0; k < rows[r].size(); ++k) {
				out += rows[r][k];
				if ((int)k < gaps) out += std::string(last ? 1 : (size_t)(spare / gaps + ((int)k < spare % gaps ? 1 : 0)), ' ');
			}
			lines.push_back({out, std::string(), CREDIT_STYLE_NORMAL});
		}
	}
	for (size_t i = 0; i < lines.size(); ++i) {
		const int y = top + (int)i;
		if (y < areaTop || y > areaBottom) continue;
		const CreditLine &l = lines[i];
		switch (l.style) {
			case CREDIT_STYLE_TITLE: centerText(y, l.a, G1, BG); break;
			case CREDIT_STYLE_POSITION: centerText(y, upper(l.a), G3, BG); break;
			case CREDIT_STYLE_COLUMN: {
				const int mid = width() / 2;
				text(mid - 2 - utf8Length(l.a), y, l.a, TEXT, BG);
				text(mid + 2, y, l.b, TEXT, BG);
				break;
			}
			case CREDIT_STYLE_NORMAL: text(x0, y, l.a, TEXT, BG); break;
			default: centerText(y, l.a, TEXT, BG); break;
		}
	}
	// at the end, start again
	if (top + (int)lines.size() < areaTop) s_creditsStart = Term::frame();
	keyBar({{"ANY KEY", "back"}});
}

// ------------------------------------------------------------------------------------------------
// watching a replay: the text map
// ------------------------------------------------------------------------------------------------
struct MapView {
	Real cx = 0, cy = 0;			// world position in the middle of the screen
	Real unitsPerCol = 10;	// world units per column (rows are two columns tall)
	bool initialized = false;
	std::vector<uint8_t> terrain;	// colour of each height map cell
	int gridW = 0, gridH = 0, border = 0;
};
static MapView s_view;
static bool s_leavingReplay = false;
static bool s_replayStarted = false;	// the replay's game has begun
static unsigned s_replayStartFrame = 0;
static std::chrono::steady_clock::time_point s_lastKey = std::chrono::steady_clock::now();	// (idle: no key for 3 minutes)

static uint8_t terrainColor(TerrainClass c, int height)
{
	// base colours per terrain class
	int r = 110, g = 130, b = 70;	// grass
	switch (c) {
		case TERRAIN_DESERT_1: case TERRAIN_DESERT_2: case TERRAIN_DESERT_3: case TERRAIN_SAND:
		case TERRAIN_LIVE_DESERT: case TERRAIN_DRY_DESERT: case TERRAIN_ACCENT_SAND: case TERRAIN_TROPICAL_BEACH:
		case TERRAIN_BEACH_PARK:
			r = 190; g = 165; b = 110; break;
		case TERRAIN_SNOW_1: case TERRAIN_SNOW_2: case TERRAIN_SNOW_3: case TERRAIN_RUGGED_SNOW: case TERRAIN_FLAT_SNOW:
			r = 225; g = 230; b = 235; break;
		case TERRAIN_DIRT: case TERRAIN_FIELD: case TERRAIN_TRANSITION:
			r = 135; g = 105; b = 70; break;
		case TERRAIN_ROCK: case TERRAIN_CLIFF: case TERRAIN_RUGGED_MOUNTAIN: case TERRAIN_ACCENT_ROCK:
			r = 120; g = 115; b = 110; break;
		case TERRAIN_ASPHALT: case TERRAIN_CONCRETE: case TERRAIN_URBAN: case TERRAIN_RESIDENTIAL: case TERRAIN_EAST:
		case TERRAIN_COBBLESTONE_GRASS:
			r = 95; g = 95; b = 100; break;
		case TERRAIN_WOOD:
			r = 70; g = 100; b = 50; break;
		default: break;
	}
	// lighter on higher ground
	const float k = 0.75f + 0.5f * (height / 255.0f);
	return nearest(std::min(255, (int)(r * k)), std::min(255, (int)(g * k)), std::min(255, (int)(b * k)));
}

static void buildTerrain()
{
	s_view.terrain.clear();
	WorldHeightMap *map = TheTerrainVisual ? TheTerrainVisual->getLogicHeightMap() : NULL;
	if (!map) return;
	s_view.gridW = map->getXExtent();
	s_view.gridH = map->getYExtent();
	s_view.border = map->getBorderSizeInline();
	s_view.terrain.resize((size_t)s_view.gridW * s_view.gridH);
	for (int y = 0; y < s_view.gridH; ++y)
		for (int x = 0; x < s_view.gridW; ++x) {
			TerrainType *t = TheTerrainTypes->findTerrain(map->getTerrainNameAtIndex(x, y));
			const bool cliff = x < s_view.gridW - 1 && y < s_view.gridH - 1 && map->getCliffState(x, y);
			TerrainClass c = cliff ? TERRAIN_CLIFF : t ? t->getClass() : TERRAIN_GRASS;
			s_view.terrain[(size_t)y * s_view.gridW + x] = terrainColor(c, map->getHeight(x, y));
		}
	// water areas
	for (PolygonTrigger *p = PolygonTrigger::getFirstPolygonTrigger(); p; p = p->getNext()) {
		if (!p->isWaterArea() || p->getNumPoints() < 3) continue;
		const Real waterZ = p->getPoint(0)->z;
		for (int y = 0; y < s_view.gridH; ++y)
			for (int x = 0; x < s_view.gridW; ++x) {
				ICoord3D pt;
				pt.x = (x - s_view.border) * MAP_XY_FACTOR;
				pt.y = (y - s_view.border) * MAP_XY_FACTOR;
				pt.z = 0;
				if (map->getHeight(x, y) * MAP_HEIGHT_SCALE < waterZ && p->pointInTrigger(pt))
					s_view.terrain[(size_t)y * s_view.gridW + x] = 25;
			}
	}
}

static void fitMap()
{
	Region3D ext;
	TheTerrainLogic->getExtent(&ext);
	if (getenv("PORT_TRACE")) {
		int n = 0;
		for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) ++n;
		fprintf(stderr, "[view] grid %dx%d terrain %zu extent %g,%g-%g,%g objects %d\n", s_view.gridW, s_view.gridH,
			s_view.terrain.size(), ext.lo.x, ext.lo.y, ext.hi.x, ext.hi.y, n);
	}
	s_view.cx = (ext.lo.x + ext.hi.x) / 2;
	s_view.cy = (ext.lo.y + ext.hi.y) / 2;
	const int cols = std::max(1, width()), rows = std::max(1, height() - 2);
	const Real ux = (ext.hi.x - ext.lo.x) / cols;
	const Real uy = (ext.hi.y - ext.lo.y) / (rows * 2);
	s_view.unitsPerCol = std::max(Real(2), std::max(ux, uy));
	s_view.initialized = true;
}

static uint8_t playerColor(const Object *obj)
{
	const Player *p = obj->getControllingPlayer();
	if (!p || p == ThePlayerList->getNeutralPlayer()) return 250;
	const Color c = p->getPlayerColor();
	return nearest((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
}

static void worldToScreen(Real wx, Real wy, int &sx, int &sy)
{
	const int cols = width(), rows = height() - 2;
	sx = (int)floorf((wx - s_view.cx) / s_view.unitsPerCol + cols / 2.0f);
	sy = 1 + (int)floorf((s_view.cy - wy) / (s_view.unitsPerCol * 2) + rows / 2.0f);
}

namespace Game { void drawReplayMap(Real cx, Real cy, Real upc, bool fresh); }

static void watchDraw()
{
	clear(BG);
	if (!TheGameLogic->isInGame() || TheGameLogic->isLoadingMap()) {
		topBar("", {{clock24(), TEXT}});
		centerText(height() / 2, "Loading the replay...", G1, BG);
		return;
	}
	const bool fresh = !s_view.initialized;
	if (fresh) { buildTerrain(); fitMap(); }
	Game::drawReplayMap(s_view.cx, s_view.cy, s_view.unitsPerCol, fresh);	// (as the game's map: termgame.h)
	// the top bar: the map, the replay's time and its state
	std::vector<Item> right0;
	std::string where = P2PEngine::observing() ? "LIVE · 3 MINUTES BEHIND" : "REPLAY", mapText;
	if (TheGlobalData && TheMapCache) {
		AsciiString mapName = TheGlobalData->m_mapName;
		mapName.toLower();
		const MapMetaData *md = TheMapCache->findMap(mapName);
		if (md) mapText = upper(toUtf8(md->m_displayName));
	}
	const int watching = P2PEngine::observing() ? Online::watcherCount() : -1;	// (watching online: how many watch, left of the map)
	if (watching >= 0) { right0.push_back({where, DIM}); right0.push_back({std::to_string(watching) + " WATCHING", DIM}); where = mapText; }
	else if (!mapText.empty()) where += " · " + mapText;
	const UnsignedInt seconds = TheGameLogic->getFrame() / LOGICFRAMES_PER_SECOND;
	char t[32];
	snprintf(t, sizeof(t), "T+%02u:%02u:%02u", seconds / 3600, (seconds / 60) % 60, seconds % 60);
	std::vector<Item> right = right0;
	right.push_back({where, DIM});
	if (TheGameLogic->isGamePaused()) right.push_back({"PAUSED", AMBER});
	if (TheGlobalData->m_TiVOFastMode) right.push_back({"FAST", G1});
	right.push_back({t, TEXT});
	right.push_back({clock24(), TEXT});
	topBar("", right);
	const int left = TheGameLogic->isInGame() ? P2PEngine::observeCountdown() : -1;
	if (left >= 0) {	// watching: the match shows 3 minutes after it started; until then a countdown on the map
		char c[16];
		snprintf(c, sizeof(c), "%d:%02d", left / 60, left % 60);
		const int bw = 30, bh = 5, bx = (width() - bw) / 2, by = (height() - bh) / 2;
		fill(bx, by, bw, bh, U' ', TEXT, BAR);
		box(bx, by, bw, bh, G3, BAR);
		centerIn(bx, bw, by + 1, "live game will show in", TEXT, BAR);
		centerIn(bx, bw, by + 3, c, G1, BAR);
	}
	keyBar({{"ARROWS", "scroll"}, {"+/-", "zoom"}, {"SPACE", "pause"}, {"F", "fast"}, {"0", "whole map"}, {"ESC", "leave"}});
}

static void leaveReplay()
{
	s_leavingReplay = true;
	if (P2PEngine::observing()) P2PEngine::observeLeave();	// (still in the countdown: the logic waits for the host; not any more)
	if (TheGameLogic->isGamePaused()) TheGameLogic->setGamePaused(FALSE);
	TheWritableGlobalData->m_TiVOFastMode = FALSE;
	if (TheGameLogic->isInGame())
		TheMessageStream->appendMessage(GameMessage::MSG_CLEAR_GAME_DATA);	// (also stops the playback)
}

static void watchKey(int key)
{
	const Real step = s_view.unitsPerCol * 4;
	switch (key) {
		case KEY_LEFT: s_view.cx -= step; break;
		case KEY_RIGHT: s_view.cx += step; break;
		case KEY_UP: s_view.cy += step; break;
		case KEY_DOWN: s_view.cy -= step; break;
		case '+': case '=': s_view.unitsPerCol = std::max(Real(1), s_view.unitsPerCol / 1.5f); break;
		case '-': case '_': s_view.unitsPerCol = std::min(Real(200), s_view.unitsPerCol * 1.5f); break;
		case '0': fitMap(); break;
		case ' ': case 'p': case 'P': TheGameLogic->setGamePaused(!TheGameLogic->isGamePaused()); break;
		case 'f': case 'F': TheWritableGlobalData->m_TiVOFastMode = !TheGlobalData->m_TiVOFastMode; break;
		case KEY_ESC:
			if (P2PEngine::observing()) ask("Stop watching", "Stop watching this match?", {"Yes", "No"}, [](int b) { if (b == 0) leaveReplay(); }, 1);
			else ask("Leave replay", "Stop watching this replay?", {"Yes", "No"}, [](int b) { if (b == 0) leaveReplay(); }, 1);
			break;
	}
}

// ================================================================================================
// screen switching and the frame
// ================================================================================================
// ------------------------------------------------------------------------------------------------
// the game itself (termgame.h), started from the Play page
// ------------------------------------------------------------------------------------------------
#include "termgame.h"

static Int templateFor(const Army &a)
{
	for (Int i = 0; i < ThePlayerTemplateStore->getPlayerTemplateCount(); ++i) {	// by its name, else the first of its side
		const PlayerTemplate *t = ThePlayerTemplateStore->getNthPlayerTemplate(i);
		if (t && !t->getStartingBuilding().isEmpty() && t->getName().compareNoCase(a.tmpl) == 0) return i;
	}
	for (Int i = 0; i < ThePlayerTemplateStore->getPlayerTemplateCount(); ++i) {
		const PlayerTemplate *t = ThePlayerTemplateStore->getNthPlayerTemplate(i);
		if (t && !t->getStartingBuilding().isEmpty() && t->getSide().compareNoCase(a.side) == 0) return i;
	}
	return PLAYERTEMPLATE_RANDOM;
}

// as the original skirmish screen starts a game (skirmishgameoptionsmenu.cpp)
static void startSkirmish()
{
	Play &p = s_play;
	int players = 0;
	for (int i = 0; i < MAX_SLOTS; ++i) if (slotActive(i)) ++players;
	const int map = p.map;
	AsciiString path;
	if (map == RANDOM_MAP) {
		// a new map, made now (the one the preview shows): into the player's maps folder, kept for
		// its replays (the last ten random maps)
		const PreviewMap &pm = previewMap();
		MapGen::Bytes lighting;
		if (File *f = TheFileSystem->openFile("Maps\\Map01\\Map01.map", File::READ | File::BINARY)) {
			lighting.resize((size_t)std::max(0, f->size()));
			if (!lighting.empty()) f->read(lighting.data(), (Int)lighting.size());
			f->close();
		}
		AsciiString folder;
		folder.format("Random%u", (unsigned)(pm.seed % 10));
		AsciiString dir = TheMapCache->getUserMapDir();
		dir.concat("\\"); dir.concat(folder);
		CreateDirectory(TheMapCache->getUserMapDir().str(), NULL);
		CreateDirectory(dir.str(), NULL);
		path = dir; path.concat("\\"); path.concat(folder); path.concat(".map");
		std::string entry, error;
		const MapGen::Bytes file = MapGen::write(pm.m, path.str(), "Random map", "MAP:Random", lighting, entry, &error);
		bool ok = !file.empty();
		if (ok) {
			File *f = TheLocalFileSystem->openFile(path.str(), File::WRITE | File::CREATE | File::TRUNCATE | File::BINARY);
			ok = f && f->write(file.data(), (Int)file.size()) == (Int)file.size();
			if (f) f->close();
		}
		if (!ok) { tell("Start", "The random map could not be made" + (error.empty() ? std::string(".") : ": " + error + ".")); return; }
		p.randomSeed = 0;	// (the next game: another map)
	} else path.format("maps\\%s\\%s.map", MAPS[map].folder, MAPS[map].folder);
	path.toLower();
	TheMapCache->updateCache();
	const MapMetaData *md = TheMapCache->findMap(path);
	if (!md) {
		fprintf(stderr, "[start] no map %s in the cache (%d maps):", path.str(), (int)TheMapCache->size());
		for (auto &kv : *TheMapCache) fprintf(stderr, " %s", kv.first.str());
		fprintf(stderr, "\n");
		tell("Start", std::string("The map ") + MAPS[map].name + " is missing from the game's content."); return;
	}
	if (TheGameLogic->isInGame()) TheGameLogic->clearGameData(FALSE);
	if (!TheSkirmishGameInfo) TheSkirmishGameInfo = NEW SkirmishGameInfo;
	else if (TheSkirmishGameInfo->isInGame()) TheSkirmishGameInfo->endGame();
	TheSkirmishGameInfo->init();
	TheSkirmishGameInfo->clearSlotList();
	TheSkirmishGameInfo->reset();
	TheSkirmishGameInfo->setLocalIP(TheSkirmishGameInfo->getSlot(0)->getIP());
	TheSkirmishGameInfo->enterGame();
	for (int i = 0; i < MAX_SLOTS; ++i) {
		const Slot &sl = p.slots[i];
		GameSlot gs;
		if (!slotActive(i)) gs.setState(::SLOT_CLOSED);
		else {
			if (sl.type == SLOT_YOU) {
				UnicodeString name;
				name.translate(AsciiString(p.name.c_str()));
				gs.setName(name);
				gs.setState(::SLOT_PLAYER, name);
			} else gs.setState(sl.type == SLOT_EASY ? ::SLOT_EASY_AI : sl.type == SLOT_HARD ? ::SLOT_BRUTAL_AI : ::SLOT_MED_AI);
			gs.setColor(sl.color);
			// a random army is one of the three (the engine's own choice could pick the test factions)
			const int army = sl.army ? sl.army : 1 + (int)((GetTickCount() / 7 + i * 13) % (NUM_ARMIES - 1));
			gs.setPlayerTemplate(templateFor(ARMIES[army]));
			gs.setStartPos(sl.start > 0 ? sl.start - 1 : -1);
			if (sl.type == SLOT_YOU && getenv("PORT_TEST_OBSERVE")) { gs.setPlayerTemplate(PLAYERTEMPLATE_OBSERVER); gs.setStartPos(-1); }	// (tests: you only watch the computer players)
			gs.setTeamNumber(sl.team > 0 ? sl.team - 1 : -1);
		}
		TheSkirmishGameInfo->setSlot(i, gs);
	}
	Int seed = (Int)GetTickCount();
	if (const char *env = getenv("PORT_FIXED_SEED")) seed = atoi(env);
	TheSkirmishGameInfo->setSeed(seed);
	Money cash;
	cash.deposit(CASH[p.cash], FALSE);
	TheSkirmishGameInfo->setStartingCash(cash);
	TheSkirmishGameInfo->setSuperweaponRestriction(p.limitSuperweapons ? 1 : 0);
	static const Int ECONOMY[NUM_SPEEDS] = {1, 3, 9, 36, 72};	// GAME SPEED: how much slower building and earning are
	TheSkirmishGameInfo->setEconomyFactor(ECONOMY[p.speed]);
	TheSkirmishGameInfo->setMap(path);
	TheSkirmishGameInfo->setMapCRC(md->m_CRC);
	TheSkirmishGameInfo->setMapSize(md->m_filesize);
	TheWritableGlobalData->m_mapName = path;
	if (getenv("PORT_TEST_LIVE")) {	// (tests: this setup watched in the online observers' live mode, frames sealed as time passes)
		P2PEngine::beginObserve();
		if (TheRecorder->startLive(GameInfoToAsciiString(TheSkirmishGameInfo), seed)) go(WATCH);
		else P2PEngine::end();
		return;
	}
	TheSkirmishGameInfo->startGame(0);
	InitGameLogicRandom(TheSkirmishGameInfo->getSeed());
	GameMessage *msg = TheMessageStream->appendMessage(GameMessage::MSG_NEW_GAME);
	msg->appendIntegerArgument(GAME_SKIRMISH);
	msg->appendIntegerArgument(DIFFICULTY_NORMAL);
	msg->appendIntegerArgument(0);
	Int fps = LOGICFRAMES_PER_SECOND;	// the original pace (PORT_GAME_FPS: faster, for tests)
	if (const char *env = getenv("PORT_GAME_FPS")) fps = std::max(15, std::min(1000, atoi(env)));
	msg->appendIntegerArgument(fps);
	go(GAME);
}

static void go(Screen s)
{
	s_screen = s;	// (no music anywhere)
	if (s == PLAY) playOpen();
	if (s == GAME) Game::begin();
	if (s == REPLAYS) loadReplayList();
	if (s == CREDITS) loadCredits();
	if (s == WATCH) { s_view.initialized = false; s_leavingReplay = false; s_replayStarted = false; s_replayStartFrame = Term::frame(); }
}

static bool s_started = false;

bool start()
{
	if (!Term::open()) return false;
	s_started = true;
	Term::beginFrame();
	TermStats::start();
	if (width() >= MIN_W && height() >= MIN_H) {
		clear(BG);
		const bool tight = height() < 26;
		int y = std::max(1, (height() - 11) / 2);
		y = drawTitle(y, tight);
		centerText(y + 2, "Loading...", DIM, BG);
		flush();
	}
	return true;
}

void service()
{
	if (s_started) Term::beginFrame();
}

/// The game screen only asks the logic questions and sends orders as messages; whatever logic
/// random numbers its questions draw (a Locomotor made for a path query draws three) go back
/// (SaveGameLogicRandomState): they would be on this computer only, and not in the replay.
struct LogicRandomKept {
	UnsignedInt state[6];
	LogicRandomKept() { SaveGameLogicRandomState(state); }
	~LogicRandomKept() { RestoreGameLogicRandomState(state); }
};

void frame()
{
	if (!s_started) return;
	if (!s_sound.loaded && TheAudio) loadSound();	// (sound settings from the start: no music)
	// a replay that ended (or was left) goes back to the replay list
	if (s_screen == GAME) {
		{ LogicRandomKept kept; Game::update(); }
		OnlineUI::matchFrame();
		if (Game::g.leaving && !TheGameLogic->isInGame()) {
			Game::g.active = false;
			const std::string saveAs = Game::g.saveAs;
			OnlineUI::matchOver();
			go(PLAY);
			if (!saveAs.empty() && TheRecorder) {	// keep the replay under its own name (the last one is replaced by the next game)
				AsciiString from = TheRecorder->getReplayDir(), to = TheRecorder->getReplayDir();
				from.concat(TheRecorder->getLastReplayFileName());
				from.concat(TheRecorder->getReplayExtention());
				to.concat(saveAs.c_str());
				to.concat(TheRecorder->getReplayExtention());
				if (CopyFile(from.str(), to.str(), FALSE)) tell("Replay", "The replay is saved as \"" + saveAs + "\". Watch it from Load Replay.");
				else tell("Replay", "The replay could not be saved.");
			}
		}
		else if (!Game::g.started && Term::frame() - Game::g.startFrame > 600) {
			tell("Start", "The game could not be started.");
			Game::leave();
			OnlineUI::matchOver();
			go(PLAY);
		}
	}
	if (s_screen == WATCH && P2PEngine::observing()) {	// watching an online match
		OnlineUI::matchFrame();
		if (getenv("PORT_TEST_LIVE")) P2PEngine::observeSealForTest(Term::frame() > s_replayStartFrame + 1500 ? (Term::frame() - s_replayStartFrame - 1500) : 0);	// (the first seal comes late: as online, 3 minutes)
		if (TheGameLogic->isInGame() && !TheGameLogic->isLoadingMap()) s_replayStarted = true;
		else if (s_replayStarted || s_leavingReplay || Term::frame() - s_replayStartFrame > 1800) {
			OnlineUI::matchOver();
			go(PLAY);
		}
	} else if (s_screen == WATCH) {
		if (TheGameLogic->isInGame() && !TheGameLogic->isLoadingMap()) s_replayStarted = true;
		else if (s_replayStarted || s_leavingReplay) {
			if (!s_leavingReplay) tell("Replay", "The replay has ended.");
			go(REPLAYS);
		} else if (Term::frame() - s_replayStartFrame > 300) {	// never started
			tell("Load Replay", "This replay could not be started.");
			go(REPLAYS);
		}
	}
	for (int key; (key = readKey()) != KEY_NONE;) {
		s_lastKey = std::chrono::steady_clock::now();
		if (key == KEY_CLOSED) { TheGameEngine->setQuitting(TRUE); break; }
		if (key == KEY_INTERRUPT) {
			if (s_dialog.open) { s_dialog.open = false; continue; }
			askExit();
			continue;
		}
		if (width() < MIN_W || height() < MIN_H) continue;
		if (s_dialog.open) { dialogKey(key); continue; }
		switch (s_screen) {
			case HOME: homeKey(key); break;
			case PLAY: playKey(key); break;
			case REPLAYS: replaysKey(key); break;
			case CREDITS: go(HOME); break;
			case WATCH: { LogicRandomKept kept; watchKey(key); break; }
			case GAME: { LogicRandomKept kept; Game::key(key); break; }
		}
	}
	{	// idle: no key pressed for 3 minutes (the others see it in the players' list)
		static const long long IDLE_S = getenv("PORT_TEST_IDLE_SECONDS") ? std::max(1, atoi(getenv("PORT_TEST_IDLE_SECONDS"))) : 180;
		const bool idle = std::chrono::steady_clock::now() - s_lastKey > std::chrono::seconds(IDLE_S);
		if (idle != OnlineUI::s_userIdle) { OnlineUI::s_userIdle = idle; Online::setIdle(idle); }
	}
	if (!tooSmall()) {
		switch (s_screen) {
			case HOME: homeDraw(); break;
			case PLAY: playDraw(); break;
			case REPLAYS: replaysDraw(); break;
			case CREDITS: creditsDraw(); break;
			case WATCH: { LogicRandomKept kept; watchDraw(); break; }
			case GAME: { LogicRandomKept kept; Game::draw(); break; }
		}
		if (s_dialog.open) drawDialog();
	}
	flush();
	if (TheGameEngine->getQuitting()) Term::close();
}

}

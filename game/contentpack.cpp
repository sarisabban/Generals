// contentpack.cpp: builds the game's content archive (a separate small program; play.sh runs it).
//
//   contentpack <game folder> <output .big>
//
// Starts from <game folder>/content.big (the base: sounds, window layouts, the stand-in test
// content), then:
//   - every <game folder>/content_* text file replaces or adds the archive file named on its
//     first line ("; path: Data\INI\Object\West.ini");
//   - content_strings.txt adds or replaces labels of Data\english\Generals.csf ("LABEL: text");
//   - content_aiscripts.txt is turned into Data\Scripts\SkirmishScripts.scb;
//   - the maps Map 1 to Map 10 are generated (mapgen.h) and added to Maps\MapCache.ini;
//   - the three alert sounds are made (under attack, building done, unit ready).
// The output is the same on every system (same bytes for the same sources).
//
// No game code: only the C++ library. The file formats are the engine's (datachunk.cpp,
// worldheightmap.cpp, sideslist.cpp, scripts.cpp, gametext.cpp, inimapcache.cpp).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
#include "mapgen.h"
using namespace MapGen;

static void fail(const std::string &what)
{
	fprintf(stderr, "contentpack: %s\n", what.c_str());
	exit(1);
}

static Bytes readFile(const fs::path &p)
{
	std::ifstream f(p, std::ios::binary);
	if (!f) fail("cannot read " + p.string());
	return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// ------------------------------------------------------------------------------------------------
// .big archives: "BIGF", total size (LE), count (BE), header end (BE), then offset/size (BE) + name
// ------------------------------------------------------------------------------------------------
struct Archive {
	std::vector<std::pair<std::string, Bytes>> files;	// archive path (as written), data
	Bytes *find(const std::string &path)
	{
		for (auto &f : files) if (lower(f.first) == lower(path)) return &f.second;
		return nullptr;
	}
	void put(const std::string &path, const Bytes &data)
	{
		if (Bytes *b = find(path)) *b = data;
		else files.push_back({path, data});
	}
};

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static Archive readBig(const fs::path &p)
{
	Bytes d = readFile(p);
	if (d.size() < 16 || memcmp(d.data(), "BIGF", 4) != 0) fail("not a .big file: " + p.string());
	Archive a;
	const uint32_t n = be32(&d[8]);
	size_t q = 16;
	for (uint32_t i = 0; i < n; ++i) {
		if (q + 8 > d.size()) fail("damaged .big file");
		const uint32_t off = be32(&d[q]), size = be32(&d[q + 4]);
		q += 8;
		std::string name;
		while (q < d.size() && d[q]) name += (char)d[q++];
		++q;
		if ((size_t)off + size > d.size()) fail("damaged .big file");
		a.files.push_back({name, Bytes(d.begin() + off, d.begin() + off + size)});
	}
	return a;
}

static void writeBig(const Archive &a, const fs::path &p)
{
	size_t header = 16;
	for (auto &f : a.files) header += 8 + f.first.size() + 1;
	Bytes out;
	auto putBE = [&](uint32_t v) { for (int s = 24; s >= 0; s -= 8) out.push_back((uint8_t)(v >> s)); };
	size_t total = header;
	for (auto &f : a.files) total += f.second.size();
	out.insert(out.end(), {'B', 'I', 'G', 'F'});
	for (int s = 0; s < 32; s += 8) out.push_back((uint8_t)(total >> s));	// little endian
	putBE((uint32_t)a.files.size());
	putBE((uint32_t)header);
	size_t off = header;
	for (auto &f : a.files) {
		putBE((uint32_t)off);
		putBE((uint32_t)f.second.size());
		out.insert(out.end(), f.first.begin(), f.first.end());
		out.push_back(0);
		off += f.second.size();
	}
	for (auto &f : a.files) out.insert(out.end(), f.second.begin(), f.second.end());
	fs::path tmp = p;
	tmp += ".new";
	{
		std::ofstream o(tmp, std::ios::binary);
		if (!o) fail("cannot write " + tmp.string());
		o.write((const char *)out.data(), (std::streamsize)out.size());
		if (!o) fail("cannot write " + tmp.string());
	}
	std::error_code ec;
	fs::rename(tmp, p, ec);
	if (ec) { fs::remove(p, ec); fs::rename(tmp, p, ec); }
	if (ec) fail("cannot write " + p.string());
}

// ------------------------------------------------------------------------------------------------
// the strings (Generals.csf): labels from the base, replaced or added by content_strings.txt
// ------------------------------------------------------------------------------------------------
static Bytes makeStrings(const Bytes &base, const std::vector<std::pair<std::string, std::string>> &add)
{
	std::vector<std::pair<std::string, std::u16string>> labels;
	auto r32 = [&](size_t q) { return (uint32_t)base[q] | (uint32_t)base[q + 1] << 8 | (uint32_t)base[q + 2] << 16 | (uint32_t)base[q + 3] << 24; };
	uint32_t lang = 0;
	if (base.size() >= 24) {
		lang = r32(20);
		size_t q = 24;
		while (q + 12 <= base.size() && memcmp(&base[q], " uBu", 4) == 0) {
			const uint32_t count = r32(q + 4), len = r32(q + 8);
			q += 12;
			std::string label(base.begin() + q, base.begin() + q + len);
			q += len;
			std::u16string text;
			for (uint32_t s = 0; s < count && q + 8 <= base.size(); ++s) {
				const bool wave = memcmp(&base[q], "WRTS", 4) == 0;
				const uint32_t n = r32(q + 4);
				q += 8;
				std::u16string t;
				for (uint32_t k = 0; k < n; ++k, q += 2) t += (char16_t)~(base[q] | base[q + 1] << 8);
				if (s == 0) text = t;
				if (wave) q += 4 + r32(q);
			}
			labels.push_back({label, text});
		}
	}
	for (auto &a : add) {
		std::u16string t;
		for (size_t i = 0; i < a.second.size(); ++i) {	// UTF-8 to UTF-16 (the basic plane is enough)
			unsigned char ch = (unsigned char)a.second[i];
			if (ch < 0x80) t += (char16_t)ch;
			else if ((ch & 0xE0) == 0xC0 && i + 1 < a.second.size()) { t += (char16_t)((ch & 0x1F) << 6 | (a.second[i + 1] & 0x3F)); ++i; }
			else if ((ch & 0xF0) == 0xE0 && i + 2 < a.second.size()) { t += (char16_t)((ch & 0x0F) << 12 | (a.second[i + 1] & 0x3F) << 6 | (a.second[i + 2] & 0x3F)); i += 2; }
		}
		bool found = false;
		for (auto &l : labels) if (lower(l.first) == lower(a.first)) { l.second = t; found = true; }
		if (!found) labels.push_back({a.first, t});
	}
	Bytes out;
	auto put32 = [&](uint32_t v) { for (int s = 0; s < 32; s += 8) out.push_back((uint8_t)(v >> s)); };
	out.insert(out.end(), {' ', 'F', 'S', 'C'});	// 'CSF ' as a little-endian int
	put32(3); put32((uint32_t)labels.size()); put32((uint32_t)labels.size()); put32(0); put32(lang);
	for (auto &l : labels) {
		out.insert(out.end(), {' ', 'u', 'B', 'u'});	// the engine's label tag (gametext.cpp CSF_LABEL)
		put32(1);
		put32((uint32_t)l.first.size());
		out.insert(out.end(), l.first.begin(), l.first.end());
		out.insert(out.end(), {' ', 'R', 'T', 'S'});
		put32((uint32_t)l.second.size());
		for (char16_t ch : l.second) { const uint16_t v = (uint16_t)~ch; out.push_back((uint8_t)v); out.push_back((uint8_t)(v >> 8)); }
	}
	return out;
}

// ------------------------------------------------------------------------------------------------
// the skirmish AI scripts (SkirmishScripts.scb) from content_aiscripts.txt:
//   player <PlayerName>                         the skirmish player the next lines belong to
//   team <Name> <UnitType> <min> <max> [<UnitType> <min> <max> ...]
//   build <Team> <seconds> <easy|normal|hard|all>   build that team again and again
//   supplycenter <Building> <count>             keep this many supply buildings, each by a supply pile
//   power <SpecialPower> <seconds> [<when>]     use this power (or superweapon) on the enemy's richest place when ready
//   upgrade <Upgrade> <seconds> [<when>]        research this upgrade (asked again every <seconds>)
//                                               (<when>: easy, normal, hard, all, or two joined with +: normal+hard, the default)
//   onteam <Team> <what> [<CommandButton> [<KindOf number>]]   what a new team does first (then it attacks):
//       garrison (go into the nearest building), load (get into its transports), hunt <Button> (hijack, car bombs),
//       enemyunit <Button>, enemybuilding <Button> (abilities: capture, charges), kindof <Button> <n> (capture tech buildings)
// Every team attacks the nearest enemy group when it is complete, and again whenever it is idle.
// ------------------------------------------------------------------------------------------------
struct AIPlayer {
	std::string name;
	struct Team { std::string name; std::vector<std::pair<std::string, std::pair<int, int>>> units; };
	std::vector<Team> teams;
	struct Build { std::string team; int seconds; bool easy, normal, hard; };
	std::vector<Build> builds;
	struct Supply { std::string building; int count; };
	std::vector<Supply> supplies;
	struct Timed { std::string name; int seconds; bool easy = false, normal = true, hard = true; };
	std::vector<Timed> powers, upgrades;
	struct Start { std::string team, what, button; int kind = 0; };
	std::vector<Start> starts;
};

static Bytes makeScripts(const std::string &text)
{
	std::vector<AIPlayer> players;
	std::istringstream in(text);
	std::string line;
	int ln = 0;
	while (std::getline(in, line)) {
		++ln;
		if (!line.empty() && line.back() == '\r') line.pop_back();
		const size_t c = line.find(';');
		if (c != std::string::npos) line.resize(c);
		std::istringstream w(line);
		std::string word;
		if (!(w >> word)) continue;
		auto bad = [&]() { fail("content_aiscripts.txt line " + std::to_string(ln) + ": cannot read \"" + line + "\""); };
		if (word == "player") { AIPlayer p; if (!(w >> p.name)) bad(); players.push_back(p); continue; }
		if (players.empty()) bad();
		if (word == "team") {
			AIPlayer::Team t;
			if (!(w >> t.name)) bad();
			std::string u; int mn, mx;
			while (w >> u >> mn >> mx) t.units.push_back({u, {mn, mx}});
			if (t.units.empty() || t.units.size() > 7) bad();
			players.back().teams.push_back(t);
		} else if (word == "build") {
			AIPlayer::Build b;
			std::string when;
			if (!(w >> b.team >> b.seconds >> when)) bad();
			b.easy = when == "easy" || when == "all";
			b.normal = when == "normal" || when == "all";
			b.hard = when == "hard" || when == "all";
			if (!b.easy && !b.normal && !b.hard) bad();
			players.back().builds.push_back(b);
		} else if (word == "onteam") {
			AIPlayer::Start st;
			if (!(w >> st.team >> st.what)) bad();
			if (st.what == "hunt" || st.what == "enemyunit" || st.what == "enemybuilding" || st.what == "kindof") { if (!(w >> st.button)) bad(); }
			else if (st.what != "garrison" && st.what != "load") bad();
			if (st.what == "kindof" && !(w >> st.kind)) bad();
			players.back().starts.push_back(st);
		} else if (word == "power" || word == "upgrade") {
			AIPlayer::Timed t;
			if (!(w >> t.name >> t.seconds)) bad();
			std::string when;
			if (w >> when) {
				t.easy = when.find("easy") != std::string::npos || when == "all";
				t.normal = when.find("normal") != std::string::npos || when == "all";
				t.hard = when.find("hard") != std::string::npos || when == "all";
				if (!t.easy && !t.normal && !t.hard) bad();
			}
			(word == "power" ? players.back().powers : players.back().upgrades).push_back(t);
		} else if (word == "supplycenter") {
			AIPlayer::Supply sc;
			if (!(w >> sc.building >> sc.count) || sc.count < 1) bad();
			players.back().supplies.push_back(sc);
		} else bad();
	}
	typedef ChunkWriter CW;
	ChunkWriter c;
	std::vector<std::string> names = {"", "PlyrCivilian"};
	for (auto &p : players) names.push_back(p.name);
	// one script list per player
	// a script parameter (scripts.cpp Parameter::WriteParameter)
	struct Parm { int type; int i; std::string s; };
	enum { P_INT = 0, P_TEAM = 3, P_COMPARISON = 6, P_SIDE = 11, P_OBJECT_TYPE = 15, P_SPECIAL_POWER = 30, P_UPGRADE = 32 };
	auto parms = [&](const std::vector<Parm> &ps) {
		c.i32((int32_t)ps.size());
		for (auto &p : ps) { c.i32(p.type); c.i32(p.i); c.real(0); c.ascii(p.s); }
	};
	// a script: one condition, one action (the engine finds them by name)
	auto script = [&](const std::string &name, const std::string &comment, bool sub, bool easy, bool normal, bool hard, int delay,
		const char *condition, const std::vector<Parm> &cparms, const char *action, const std::vector<Parm> &aparms) {
		c.open("Script", 2);
		c.ascii(name); c.ascii(comment); c.ascii(""); c.ascii("");
		c.byte(1); c.byte(0); c.byte(easy); c.byte(normal); c.byte(hard); c.byte(sub);
		c.i32(delay);
		c.open("OrCondition", 1);
		c.open("Condition", 4);
		c.i32(0); c.nameKey(condition); parms(cparms);
		c.close();
		c.close();
		c.open("ScriptAction", 2);
		c.i32(0); c.nameKey(action); parms(aparms);
		c.close();
		c.close();
	};
	const std::string me = "<This Player>";
	c.open("PlayerScriptsList", 1);
	c.open("ScriptList", 1); c.close();
	c.open("ScriptList", 1); c.close();
	for (auto &p : players) {
		c.open("ScriptList", 1);
		int k = 0;
		for (auto &sc : p.supplies)	// fewer than n: build one by the nearest supplies (looked at every 60 s x n: building one takes a while)
			for (int n = 1; n <= sc.count; ++n)
				script(p.name + "_Supply" + std::to_string(++k), "Keep " + std::to_string(n) + " " + sc.building + " by supplies.", false, true, true, true, 60 * n,
					"PLAYER_HAS_OBJECT_COMPARISON", {{P_SIDE, 0, me}, {P_COMPARISON, 0 /* less than */, ""}, {P_INT, n, ""}, {P_OBJECT_TYPE, 0, sc.building}},
					"AI_PLAYER_BUILD_SUPPLY_CENTER", {{P_SIDE, 0, me}, {P_OBJECT_TYPE, 0, sc.building}, {P_INT, 500, ""}});
		k = 0;
		for (auto &pw : p.powers)
			script(p.name + "_Power" + std::to_string(++k), "Use " + pw.name + " when ready.", false, pw.easy, pw.normal, pw.hard, pw.seconds,
				"SKIRMISH_SPECIAL_POWER_READY", {{P_SIDE, 0, me}, {P_SPECIAL_POWER, 0, pw.name}},
				"SKIRMISH_FIRE_SPECIAL_POWER_AT_MOST_COST", {{P_SIDE, 0, me}, {P_SPECIAL_POWER, 0, pw.name}});
		k = 0;
		for (auto &u : p.upgrades)
			script(p.name + "_Upgrade" + std::to_string(++k), "Research " + u.name + ".", false, u.easy, u.normal, u.hard, u.seconds,
				"CONDITION_TRUE", {}, "AI_PLAYER_BUILD_UPGRADE", {{P_SIDE, 0, me}, {P_UPGRADE, 0, u.name}});
		k = 0;
		for (auto &b : p.builds)
			script(p.name + "_Build" + std::to_string(++k), "Build " + b.team + " every " + std::to_string(b.seconds) + " s.", false,
				b.easy, b.normal, b.hard, b.seconds, "CONDITION_TRUE", {}, "BUILD_TEAM", {{P_TEAM, 0, b.team}});
		// a team's first thing (abilities, garrisons, transports): then, when idle, it attacks as the others
		enum { P_KINDOF = 27, P_BUTTON = 41 };
		for (auto &st : p.starts) {
			const std::string nm = st.team + "_Start", team = "<This Team>";
			if (st.what == "garrison") script(nm, "Into the nearest building.", true, true, true, true, 0, "CONDITION_TRUE", {}, "TEAM_GARRISON_NEAREST_BUILDING", {{P_TEAM, 0, team}});
			else if (st.what == "load") script(nm, "Into the transports.", true, true, true, true, 0, "CONDITION_TRUE", {}, "TEAM_LOAD_TRANSPORTS", {{P_TEAM, 0, team}});
			else if (st.what == "hunt") script(nm, "Hunt with " + st.button + ".", true, true, true, true, 0, "CONDITION_TRUE", {}, "TEAM_HUNT_WITH_COMMAND_BUTTON", {{P_TEAM, 0, team}, {P_BUTTON, 0, st.button}});
			else if (st.what == "enemyunit") script(nm, st.button + " on the nearest enemy.", true, true, true, true, 0, "CONDITION_TRUE", {}, "TEAM_ALL_USE_COMMANDBUTTON_ON_NEAREST_ENEMY_UNIT", {{P_TEAM, 0, team}, {P_BUTTON, 0, st.button}});
			else if (st.what == "enemybuilding") script(nm, st.button + " on the nearest enemy building.", true, true, true, true, 0, "CONDITION_TRUE", {}, "TEAM_ALL_USE_COMMANDBUTTON_ON_NEAREST_ENEMY_BUILDING", {{P_TEAM, 0, team}, {P_BUTTON, 0, st.button}});
			else script(nm, st.button + " on the nearest of a kind.", true, true, true, true, 0, "CONDITION_TRUE", {}, "TEAM_ALL_USE_COMMANDBUTTON_ON_NEAREST_KINDOF", {{P_TEAM, 0, team}, {P_BUTTON, 0, st.button}, {P_KINDOF, st.kind, ""}});
		}
		// a team, when complete and whenever idle: attack-move to the nearest enemy group worth something (buildings too)
		script(p.name + "_TeamAttack", "Attack the nearest enemy group.", true, true, true, true, 0, "CONDITION_TRUE", {},
			"SKIRMISH_ATTACK_NEAREST_GROUP_WITH_VALUE", {{P_TEAM, 0, "<This Team>"}, {P_COMPARISON, 4 /* greater than */, ""}, {P_INT, 200, ""}});
		c.close();
	}
	c.close();
	c.open("ScriptsPlayers", 2);
	c.i32(0);
	c.i32((int32_t)names.size());
	for (auto &n : names) c.ascii(n);
	c.close();
	c.open("ObjectsList", 3); c.close();
	c.open("PolygonTriggers", 3); c.i32(0); c.close();
	c.open("ScriptTeams", 1);
	for (auto &p : players) {
		// (the player's own team: its idle units can be taken into new teams)
		c.dict({{"teamName", CW::S("team" + p.name)}, {"teamOwner", CW::S(p.name)}, {"teamIsSingleton", CW::B(true)}, {"teamIsAIRecruitable", CW::B(true)}});
		for (auto &t : p.teams) {
			CW::Dict d = {{"teamName", CW::S(t.name)}, {"teamOwner", CW::S(p.name)}, {"teamIsSingleton", CW::B(false)}};
			for (size_t i = 0; i < t.units.size(); ++i) {
				const std::string n = std::to_string(i + 1);
				d.push_back({"teamUnitType" + n, CW::S(t.units[i].first)});
				d.push_back({"teamUnitMinCount" + n, CW::I(t.units[i].second.first)});
				d.push_back({"teamUnitMaxCount" + n, CW::I(t.units[i].second.second)});
			}
			d.push_back({"teamMaxInstances", CW::I(10)});
			d.push_back({"teamIsAIRecruitable", CW::B(false)});
			// a team goes after 60 s with at least its minimum (else it is broken up, and its units
			// wait for the next team): new teams take the newest units, so the older ones could
			// otherwise wait for ever
			d.push_back({"teamInitialIdleFrames", CW::I(60 * 30)});
			std::string first = p.name + "_TeamAttack";
			for (auto &st : p.starts) if (st.team == t.name) first = st.team + "_Start";
			d.push_back({"teamOnCreateScript", CW::S(first)});
			d.push_back({"teamOnIdleScript", CW::S(p.name + "_TeamAttack")});	// and again whenever it has nothing to do
			d.push_back({"teamProductionPriority", CW::I(1)});	// (above the player's own team: it may take units from it)
			c.dict(d);
		}
	}
	c.close();
	c.open("WaypointsList", 1); c.i32(0); c.close();
	return c.finish();
}

// ------------------------------------------------------------------------------------------------
// the alert sounds, made here (16-bit mono, 22050 Hz, as the other sounds): under attack, a building
// done, a unit ready.
// ------------------------------------------------------------------------------------------------
static const int RATE = 22050;
static Bytes wav(const std::vector<int16_t> &pcm)
{
	Bytes b;
	auto w32 = [&](uint32_t v) { for (int i = 0; i < 4; ++i) b.push_back((uint8_t)(v >> (8 * i))); };
	auto w16 = [&](uint16_t v) { b.push_back((uint8_t)v); b.push_back((uint8_t)(v >> 8)); };
	const uint32_t data = (uint32_t)pcm.size() * 2;
	b.insert(b.end(), {'R', 'I', 'F', 'F'}); w32(36 + data); b.insert(b.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
	w32(16); w16(1); w16(1); w32(RATE); w32(RATE * 2); w16(2); w16(16);
	b.insert(b.end(), {'d', 'a', 't', 'a'}); w32(data);
	for (int16_t v : pcm) w16((uint16_t)v);
	return b;
}
// a sine table (one turn in 4096 steps, amplitude 32767)
static const std::vector<int32_t> &sineTable()
{
	static std::vector<int32_t> t;
	if (t.empty()) for (int i = 0; i < 4096; ++i) t.push_back((int32_t)std::lround(32767.0 * std::sin(6.283185307179586 * i / 4096)));
	return t;
}
// a tone: frequency (Hz), length (ms), loudness (0..1000), with a short rise and a fall over its length
static void tone(std::vector<int16_t> &out, int hz, int ms, int loud, int decay = 1)
{
	const std::vector<int32_t> &sn = sineTable();
	const int n = RATE * ms / 1000, rise = RATE / 200;
	uint32_t phase = 0;
	const uint32_t step = (uint32_t)(((uint64_t)hz << 32) / RATE);
	for (int i = 0; i < n; ++i) {
		int env = i < rise ? 1000 * i / rise : decay ? 1000 - 1000 * (i - rise) / std::max(1, n - rise) : 1000;
		if (!decay && i > n - rise) env = 1000 * (n - i) / rise;
		const int32_t v = sn[phase >> 20] + sn[(phase >> 19) & 4095] / 4;	// (a little of the octave: brighter)
		out.push_back((int16_t)std::max(-32767, std::min(32767, v * loud / 1000 * env / 1000 * 4 / 5)));
		phase += step;
	}
}
static void silence(std::vector<int16_t> &out, int ms) { out.insert(out.end(), (size_t)(RATE * ms / 1000), 0); }
static Bytes alertAttack()	// an alarm: high-low, three times
{
	std::vector<int16_t> p;
	for (int i = 0; i < 3; ++i) { tone(p, 988, 140, 900, 0); tone(p, 740, 140, 900, 0); silence(p, 40); }
	return wav(p);
}
static Bytes alertBuilding()	// a chime rising: done
{
	std::vector<int16_t> p;
	tone(p, 523, 120, 700); tone(p, 659, 120, 700); tone(p, 784, 320, 800);
	return wav(p);
}
static Bytes alertUnit()	// two quick radio blips: ready
{
	std::vector<int16_t> p;
	tone(p, 1175, 70, 700, 0); silence(p, 50); tone(p, 1568, 110, 700);
	return wav(p);
}

// ------------------------------------------------------------------------------------------------
int main(int argc, char **argv)
{
	if (argc != 3) { fprintf(stderr, "usage: contentpack <game folder> <output .big>\n"); return 2; }
	const fs::path dir = argv[1];
	Archive a = readBig(dir / "content.big");
	// the text sources, in name order (the same order on every system)
	std::vector<fs::path> sources;
	for (auto &e : fs::directory_iterator(dir)) {
		const std::string n = e.path().filename().string();
		if (n.rfind("content_", 0) == 0 && e.is_regular_file()) sources.push_back(e.path());
	}
	std::sort(sources.begin(), sources.end());
	std::vector<std::pair<std::string, std::string>> strings;
	for (auto &p : sources) {
		Bytes b = readFile(p);
		std::string text(b.begin(), b.end());
		const std::string n = p.filename().string();
		if (n == "content_strings.txt") {
			std::istringstream in(text);
			std::string line;
			while (std::getline(in, line)) {
				if (!line.empty() && line.back() == '\r') line.pop_back();
				if (line.empty() || line[0] == ';') continue;
				const size_t c = line.find(": ");
				if (c == std::string::npos) fail(n + ": no \"LABEL: text\" in \"" + line + "\"");
				std::string t = line.substr(c + 2);
				for (size_t k; (k = t.find("\\n")) != std::string::npos;) t.replace(k, 2, "\n");
				strings.push_back({line.substr(0, c), t});
			}
			continue;
		}
		if (n == "content_aiscripts.txt") { a.put("Data\\Scripts\\SkirmishScripts.scb", makeScripts(text)); continue; }
		const std::string tag = "; path: ";
		if (text.compare(0, tag.size(), tag) != 0) fail(n + ": the first line must be \"; path: <file in the archive>\"");
		std::string path = text.substr(tag.size(), text.find('\n') - tag.size());
		while (!path.empty() && (path.back() == '\r' || path.back() == ' ')) path.pop_back();
		a.put(path, b);
	}
	for (const Spec &m : MAPS) strings.push_back({std::string("MAP:") + m.folder, m.display});	// the maps' names
	strings.push_back({"MAP:Random", "Random map"});
	Bytes *csf = a.find("Data\\english\\Generals.csf");
	a.put("Data\\english\\Generals.csf", makeStrings(csf ? *csf : Bytes(), strings));
	// the maps
	Bytes *light = a.find("Maps\\TDMPCombat\\TDMPCombat.map");
	if (!light) fail("the base content has no map to copy the lighting from");
	const Bytes lighting = *light;
	Bytes *cache = a.find("Maps\\MapCache.ini");
	std::string cacheText = cache ? std::string(cache->begin(), cache->end()) : std::string();
	for (const Spec &m : MAPS) {
		std::string entry, error;
		const std::string path = std::string("Maps\\") + m.folder + "\\" + m.folder + ".map";
		Bytes map = write(generate(m), path, m.display, std::string("MAP:") + m.folder, lighting, entry, &error);
		if (map.empty()) fail(m.folder + std::string(": ") + error);
		a.put(path, map);
		cacheText += entry;
	}
	a.put("Maps\\MapCache.ini", Bytes(cacheText.begin(), cacheText.end()));
	a.put("Data\\Audio\\Sounds\\alert_attack.wav", alertAttack());
	a.put("Data\\Audio\\Sounds\\alert_building.wav", alertBuilding());
	a.put("Data\\Audio\\Sounds\\alert_unit.wav", alertUnit());
	writeBig(a, argv[2]);
	return 0;
}

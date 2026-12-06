// mapgen.h: the maps (Map 1 to Map 10, and the random maps): their ground and what is on it, and
// the .map file the engine reads. No game code: only the C++ library, so that both contentpack
// (which builds Map 1 to Map 10) and the game (which makes a random map at START, and draws the
// setup screen's preview) can use it.
//
// What a map has:
//   - hills (gentle: everything can drive over them) and ridges (steep: only infantry and
//     aircraft get over them; the engine's "cliff" cells);
//   - a river (sometimes): water the engine's ground units cannot cross, with bridges;
//   - a sea along one side (a coast), or all round (an island), and lakes;
//   - roads from every base to the bridges or to the middle (drawn only: units go anywhere);
//   - supply piles, villages of houses (infantry can go in) and oil derricks (capture them);
//   - forests (tanks crush the trees), people walking in the villages, sometimes a railway with a
//     train going round, bridges that can be knocked down and repaired, supply drops in the middle;
//   - a look (green, desert, snow or city): the colours of its hills and trees on the game screen.
// The same seed always makes the same map, on every system (own random numbers, values rounded).
//
// File formats: the engine's (datachunk.cpp, worldheightmap.cpp, sideslist.cpp, polygontrigger.cpp,
// inimapcache.cpp).

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <queue>
#include <sstream>
#include <string>
#include <vector>

namespace MapGen {

// Trigonometry made only of + - * / and sqrt, which IEEE 754 rounds exactly on every system:
// the systems' own sin, cos and atan2 differ in the last bit, and every computer must make the
// same map from the same seed (online play checks the map's hash, ONLINEPLAN section 7).
namespace Det {
inline double sinPoly(double r) { const double r2 = r * r; return r * (1 + r2 * (-1.0 / 6 + r2 * (1.0 / 120 + r2 * (-1.0 / 5040 + r2 * (1.0 / 362880 + r2 * (-1.0 / 39916800 + r2 * (1.0 / 6227020800.0))))))); }
inline double cosPoly(double r) { const double r2 = r * r; return 1 + r2 * (-0.5 + r2 * (1.0 / 24 + r2 * (-1.0 / 720 + r2 * (1.0 / 40320 + r2 * (-1.0 / 3628800 + r2 * (1.0 / 479001600 + r2 * (-1.0 / 87178291200.0))))))); }
/// x = k * pi/2 + r, |r| <= pi/4 (two-part pi/2, Cody and Waite)
inline double reduce(double x, long long &k)
{
	const double PIO2_HI = 1.5707963267341256, PIO2_LO = 6.077100506506192e-11, TWO_OVER_PI = 0.6366197723675814;
	const double q = std::floor(x * TWO_OVER_PI + 0.5);
	k = (long long)q;
	return (x - q * PIO2_HI) - q * PIO2_LO;
}
inline double sin(double x)
{
	long long k; const double r = reduce(x, k);
	switch (k & 3) { case 0: return sinPoly(r); case 1: return cosPoly(r); case 2: return -sinPoly(r); default: return -cosPoly(r); }
}
inline double cos(double x)
{
	long long k; const double r = reduce(x, k);
	switch (k & 3) { case 0: return cosPoly(r); case 1: return -sinPoly(r); case 2: return -cosPoly(r); default: return sinPoly(r); }
}
/// atan for x >= 0: halved twice (atan x = 2 atan(x / (1 + sqrt(1 + x^2)))), then its series
inline double atanPos(double x)
{
	bool inv = false;
	if (x > 1) { x = 1 / x; inv = true; }
	x = x / (1 + std::sqrt(1 + x * x));
	x = x / (1 + std::sqrt(1 + x * x));
	const double x2 = x * x;
	double s = 0;
	for (int n = 23; n >= 1; n -= 2) s = 1.0 / n - x2 * s;
	const double a = 4 * x * s;
	return inv ? 1.5707963267948966 - a : a;
}
inline double atan2(double y, double x)
{
	const double kPi = 3.141592653589793;
	if (x == 0 && y == 0) return 0;
	if (x == 0) return y > 0 ? kPi / 2 : -kPi / 2;
	const double a = atanPos(std::fabs(y / x));
	if (x > 0) return y >= 0 ? a : -a;
	return y >= 0 ? kPi - a : -(kPi - a);
}
inline float sin(float x) { return (float)sin((double)x); }
inline float cos(float x) { return (float)cos((double)x); }
inline float atan2(float y, float x) { return (float)atan2((double)y, (double)x); }
}

typedef std::vector<uint8_t> Bytes;

// ------------------------------------------------------------------------------------------------
// chunk files (.map, .scb): "CkMp", a table of names, then chunks (id, version, size, data)
// ------------------------------------------------------------------------------------------------
class ChunkWriter {
public:
	void i32(int32_t v) { for (int s = 0; s < 32; s += 8) cur().push_back((uint8_t)(v >> s)); }
	void u16(uint16_t v) { cur().push_back((uint8_t)v); cur().push_back((uint8_t)(v >> 8)); }
	void byte(uint8_t v) { cur().push_back(v); }
	void real(float f) { int32_t v; memcpy(&v, &f, 4); i32(v); }
	void bytes(const void *p, size_t n) { const uint8_t *b = (const uint8_t *)p; cur().insert(cur().end(), b, b + n); }
	void ascii(const std::string &s) { u16((uint16_t)s.size()); bytes(s.data(), s.size()); }
	void open(const char *name, uint16_t version)
	{
		i32((int32_t)id(name));
		u16(version);
		m_stack.push_back(cur().size());
		i32(0);	// size, filled in by close()
	}
	void close()
	{
		const size_t at = m_stack.back();
		m_stack.pop_back();
		const int32_t size = (int32_t)(cur().size() - at - 4);
		for (int s = 0; s < 4; ++s) cur()[at + s] = (uint8_t)(size >> (8 * s));
	}
	// a Dict: count, then (name id << 8 | type) and the value
	struct Value { int type; bool b; int32_t i; float r; std::string s; };
	typedef std::vector<std::pair<std::string, Value>> Dict;
	static Value B(bool v) { Value x{0}; x.b = v; return x; }
	static Value I(int32_t v) { Value x{1}; x.i = v; return x; }
	static Value R(float v) { Value x{2}; x.r = v; return x; }
	static Value S(const std::string &v) { Value x{3}; x.s = v; return x; }
	void dict(const Dict &d)
	{
		u16((uint16_t)d.size());
		for (auto &kv : d) {
			i32((int32_t)(id(kv.first) << 8 | kv.second.type));
			switch (kv.second.type) {
				case 0: byte(kv.second.b ? 1 : 0); break;
				case 1: i32(kv.second.i); break;
				case 2: real(kv.second.r); break;
				case 3: ascii(kv.second.s); break;
			}
		}
	}
	void nameKey(const char *name) { i32((int32_t)(id(name) << 8 | 3)); }
	Bytes finish() const
	{
		Bytes out = {'C', 'k', 'M', 'p'};
		auto put32 = [&](uint32_t v) { for (int s = 0; s < 32; s += 8) out.push_back((uint8_t)(v >> s)); };
		put32((uint32_t)m_names.size());
		for (auto &n : m_names) {
			out.push_back((uint8_t)n.first.size());
			out.insert(out.end(), n.first.begin(), n.first.end());
			put32(n.second);
		}
		out.insert(out.end(), m_data.begin(), m_data.end());
		return out;
	}
private:
	Bytes &cur() { return m_data; }
	uint32_t id(const std::string &name)
	{
		for (auto &n : m_names) if (n.first == name) return n.second;
		m_names.push_back({name, (uint32_t)m_names.size() + 1});
		return (uint32_t)m_names.size();
	}
	std::vector<std::pair<std::string, uint32_t>> m_names;
	Bytes m_data;
	std::vector<size_t> m_stack;
};

// reads the chunks of a chunk file (one level), to borrow a chunk from an existing map
inline bool findChunk(const Bytes &d, const std::string &want, uint16_t &version, Bytes &data)
{
	if (d.size() < 8 || memcmp(d.data(), "CkMp", 4) != 0) return false;
	auto r32 = [&](size_t q) { return (uint32_t)d[q] | (uint32_t)d[q + 1] << 8 | (uint32_t)d[q + 2] << 16 | (uint32_t)d[q + 3] << 24; };
	const uint32_t n = r32(4);
	size_t q = 8;
	std::map<uint32_t, std::string> names;
	for (uint32_t i = 0; i < n && q < d.size(); ++i) {
		const size_t len = d[q++];
		if (q + len + 4 > d.size()) return false;
		std::string s(d.begin() + q, d.begin() + q + len);
		q += len;
		names[r32(q)] = s;
		q += 4;
	}
	while (q + 10 <= d.size()) {
		const uint32_t cid = r32(q);
		const uint16_t ver = (uint16_t)(d[q + 4] | d[q + 5] << 8);
		const uint32_t size = r32(q + 6);
		if (names[cid] == want && q + 10 + size <= d.size()) {
			version = ver;
			data.assign(d.begin() + q + 10, d.begin() + q + 10 + size);
			return true;
		}
		q += 10 + size;
	}
	return false;
}

// the engine's CRC (crc.h)
inline uint32_t crcOf(const Bytes &b)
{
	uint32_t c = 0;
	for (uint8_t v : b) c = (c << 1) + v + (c >> 31);
	return c;
}

// UserPreferences-style quoted printable: letters and digits as they are, other bytes as _XX
inline std::string quoted(const Bytes &raw)
{
	std::string s;
	char buf[4];
	for (uint8_t c : raw) {
		if (isalnum(c)) s += (char)c;
		else { snprintf(buf, sizeof(buf), "_%02X", c); s += buf; }
	}
	return s;
}
inline std::string quotedAscii(const std::string &a) { return quoted(Bytes(a.begin(), a.end())); }
inline std::string quotedUnicode(const std::string &a)
{
	Bytes b;
	for (char c : a) { b.push_back((uint8_t)c); b.push_back(0); }
	return quoted(b);
}
inline std::string lower(std::string s)
{
	for (char &c : s) c = (char)tolower((unsigned char)c);
	return s;
}

// ------------------------------------------------------------------------------------------------
// the maps
// ------------------------------------------------------------------------------------------------
static const int BORDER = 20;			// cells around the playable area (as the original maps)
static const float CELL = 10.0f;		// world units per cell (MAP_XY_FACTOR)
static const int GROUND = 32;			// height of the flat ground (x 0.625 = 20 world units)
static const float GROUND_Z = GROUND * CELL / 16.0f;
static const int BED = 18;				// height of a river's bed
static const int WATER_Z = 17;			// the water's surface (world units: above the bed, below the ground)

struct Pt { float x, y; };

enum Style { LAND = 0, COAST = 1, ISLAND = 2 };
enum Look { GREEN = 0, DESERT = 1, SNOW = 2, CITY = 3 };	// the game screen's colours (and what grows there)
enum Weather { CLEAR = 0, RAIN = 1, SNOWFALL = 2 };	// LAND: inland (maybe a river); COAST: a sea along one side; ISLAND: sea all round
struct Spec { const char *folder, *display; int players, cells; uint32_t seed; bool river; int style, lakes, look, weather; bool rail; bool simple; };	// simple: only the ground, the bases, two supply piles and an oil derrick
static const Spec MAPS[] = {
	{"Map01", "Map 1", 2, 120, 111, false, LAND, 0, GREEN, CLEAR, false, true}, {"Map02", "Map 2", 2, 120, 101, true, LAND, 0, GREEN, CLEAR, false},
	{"Map03", "Map 3", 3, 170, 303, false, ISLAND, 0, DESERT, CLEAR, false}, {"Map04", "Map 4", 3, 170, 404, true, LAND, 0, DESERT, CLEAR, false},
	{"Map05", "Map 5", 4, 170, 505, true, LAND, 0, SNOW, CLEAR, false}, {"Map06", "Map 6", 4, 220, 606, false, LAND, 0, CITY, CLEAR, true},
	{"Map07", "Map 7", 6, 210, 707, true, LAND, 1, GREEN, CLEAR, false}, {"Map08", "Map 8", 6, 230, 808, false, LAND, 2, SNOW, CLEAR, true},
	{"Map09", "Map 9", 8, 240, 909, true, LAND, 0, DESERT, CLEAR, true}, {"Map10", "Map 10", 8, 340, 1010, false, ISLAND, 1, GREEN, CLEAR, false}};
static const int NUM_MAPS = 10;

// own random numbers (the same on every system)
struct Rng {
	uint32_t s;
	explicit Rng(uint32_t seed) : s(seed * 2654435761u + 0x9e3779b9u) { if (!s) s = 1; for (int i = 0; i < 4; ++i) next(); }
	uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
	float f() { return (float)(next() >> 8) / 16777216.0f; }	// 0 .. 1
	float range(float a, float b) { return a + (b - a) * f(); }
	int below(int n) { return (int)(next() % (uint32_t)n); }
};

inline float rnd(float v) { return std::round(v); }
inline float dist(Pt a, Pt b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y)); }
// distance from p to the segment a-b
inline float segDist(Pt p, Pt a, Pt b)
{
	const float dx = b.x - a.x, dy = b.y - a.y, l2 = dx * dx + dy * dy;
	float t = l2 > 0 ? ((p.x - a.x) * dx + (p.y - a.y) * dy) / l2 : 0;
	t = std::max(0.0f, std::min(1.0f, t));
	return dist(p, {a.x + t * dx, a.y + t * dy});
}
inline float lineDist(Pt p, const std::vector<Pt> &l)
{
	float d = 1e30f;
	for (size_t i = 1; i < l.size(); ++i) d = std::min(d, segDist(p, l[i - 1], l[i]));
	if (l.size() == 1) d = dist(p, l[0]);
	return d;
}
inline float smooth(float e0, float e1, float x)	// 0 at e0, 1 at e1
{
	float t = std::max(0.0f, std::min(1.0f, (x - e0) / (e1 - e0)));
	return t * t * (3 - 2 * t);
}

// everything a map has (world units: 0 .. size on both axes, north is +y)
struct Map {
	int players = 2, cells = 120, w = 0, h = 0;
	float size = 1200;
	uint32_t seed = 0;
	std::vector<uint8_t> height;	// w x h, the border included
	std::vector<uint8_t> cliff;		// w x h: 1 = a ridge cell (ground vehicles cannot go there)
	std::vector<Pt> starts, supplies, houses, derricks, cars;	// (cars: civilian cars on the roads by the villages)
	std::vector<std::pair<Pt, int>> tech;	// neutral tech buildings: where, which (TECH_NAMES)
	std::vector<Pt> river;			// the river's middle line (empty: no river)
	float riverHalf = 0;
	std::vector<std::vector<Pt>> water;	// the water areas (the river between its bridges, the sea in pieces, the lakes)
	std::vector<std::vector<Pt>> shores;	// for drawing: the river's banks, the coast, the lakes' shores (closed when first == last)
	int style = LAND, look = GREEN, weather = CLEAR;
	std::vector<Pt> trees, people;		// forests' trees; people walking in the villages
	std::vector<std::pair<Pt, float>> bridgeAt;	// each bridge's middle, and its angle (along it, across the water)
	std::vector<Pt> rail;				// the railway: a loop (empty: none); the train starts at its first point
	std::vector<std::vector<Pt>> roads;	// lines
	std::vector<std::vector<Pt>> bridges;	// 4 corners each
	std::vector<std::vector<Pt>> ridges;	// lines
};

// start position k (1..n): around a circle, the first one top left (north is up), as the setup
// screen's preview draws them; turn: a random map's circle turned
static const char *const TECH_NAMES[5] = {"TechHospital", "TechRepairBay", "TechArtillery", "TechReinforcementPad", "TechOilRefinery"};

inline Pt startPos(int k, int n, float size, float turn = 0, double rad = 0)
{
	const double a = 3.14159265358979 * (1.25 + 2.0 * (k - 1) / n) + turn;
	if (rad <= 0) rad = turn != 0 ? 0.40 : 0.38;	// (a random map: a little nearer the edges)
	return {rnd((float)(size / 2 + rad * size * Det::cos(a))), rnd((float)(size / 2 - rad * size * Det::sin(a)))};
}

// how a random map differs from the next (the ten fixed maps use the defaults)
struct Variety {
	int layout = 0;			// the bases: 0 evenly round, 1 round but uneven, 2 two sides facing, 3 scattered
	float hillScale = 16;	// cells between the hills' bumps (small: many small hills; large: broad ones)
	float hillCut = 0.2f;	// how much of the land is hills (0: most of it, 0.45: little)
	float hillAmp = 26;		// how high they are
	float ridgeMul = 1;		// how many ridges
	float ridgeLen = 1;		// how long
	bool chain = false;		// a long mountain chain across the map, with passes
	float forestMul = 1;	// how much forest
	// (random maps only; all off for the ten fixed maps, so they stay as they are)
	bool centralLake = false;	// a great lake in the middle, the bases round it (on an island: an atoll)
	int craters = 0;		// rings of cliffs with a few gates (the first round the middle: a fortress to take)
	int mesas = 0;			// plateaus: cliffs all round but a ramp or two, something worth having on top
	int peaks = 0;			// mountains: a steep core nothing gets over
	int mazes = 0;			// canyon lands: a maze of cliff walls
	int spirals = 0;		// arms of cliffs spiralling out of the middle
	int boulders = 0;		// fields of short cliff walls
	bool repair = false;	// make sure every base, supply pile, derrick and tech building can be reached by ground
};

inline Map generate(int players, int cells, uint32_t seed, bool river, bool turned, int style = LAND, int lakes = 0, int look = GREEN, int weather = CLEAR, bool rail = false, const Variety &var = Variety())
{
	Map m;
	m.players = players; m.cells = cells; m.seed = seed; m.style = style; m.look = look; m.weather = weather;
	m.size = cells * CELL;
	m.w = m.h = cells + 2 * BORDER;
	const float size = m.size, pi = 3.14159265f;
	Rng r(seed);
	if (style != LAND) river = false;
	// the sea: ISLAND: the coast at radius isle(angle) round the middle; COAST: along side seaSide (0 south,
	// 1 east, 2 north, 3 west), coastAt(u) deep from that edge (u: 0..1 along it)
	const int NA = 64;
	std::vector<float> coastTab(NA + 1, 0);
	int seaSide = 0;
	if (style == ISLAND) { const float ph = r.range(0, 6.28f), ph2 = r.range(0, 6.28f); for (int k = 0; k <= NA; ++k) { const float a = 2 * pi * k / NA; coastTab[k] = size * (0.445f + 0.022f * Det::sin(3 * a + ph) + 0.012f * Det::sin(7 * a + ph2)); } coastTab[NA] = coastTab[0]; }
	if (style == COAST) { seaSide = r.below(4); const float ph = r.range(0, 6.28f), ph2 = r.range(0, 6.28f); for (int k = 0; k <= NA; ++k) { const float u = (float)k / NA; coastTab[k] = size * (0.15f + 0.03f * Det::sin(2 * pi * 1.5f * u + ph) + 0.012f * Det::sin(2 * pi * 4.0f * u + ph2)); } }
	auto tab = [&](float t) { t = std::max(0.0f, std::min(1.0f, t)) * NA; const int i = std::min(NA - 1, (int)t); const float f = t - i; return coastTab[i] * (1 - f) + coastTab[i + 1] * f; };
	// (coast: u along the sea's edge, v inland from it)
	auto toUV = [&](Pt p, float &u, float &v) { switch (seaSide) { case 0: u = p.x; v = p.y; break; case 1: u = p.y; v = size - p.x; break; case 2: u = p.x; v = size - p.y; break; default: u = p.y; v = p.x; } };
	auto fromUV = [&](float u, float v) { switch (seaSide) { case 0: return Pt{u, v}; case 1: return Pt{size - v, u}; case 2: return Pt{u, size - v}; default: return Pt{v, u}; } };
	const Pt centre = {size / 2, size / 2};
	// how far p is inside the land from the sea (negative: in the sea)
	auto seaLand = [&](Pt p) -> float {
		if (style == ISLAND) { float a = Det::atan2(p.y - centre.y, p.x - centre.x); if (a < 0) a += 2 * pi; return tab(a / (2 * pi)) - dist(p, centre); }
		if (style == COAST) { float u, v; toUV(p, u, v); return v - tab(u / size); }
		return 1e9f;
	};
	// the middle of the land (a coast: away from the sea)
	const Pt mid = style == COAST ? fromUV(size / 2, size * 0.60f) : centre;
	// the bases as far apart as they can be: evenly round the map (two or four: in the corners)
	const float turn = !turned ? 0 : (players == 2 || players == 4) ? 1.5707963f * r.below(4) : r.range(0, 6.2831853f);
	const double baseRad = style == ISLAND ? (players > 4 ? 0.32 : 0.29) : 0;
	for (int k = 1; k <= players; ++k) {
		Pt p = startPos(k, players, size, turn, baseRad);
		if (var.layout == 1) {	// round, but uneven: each a little round the circle, and nearer or further out
			const double a = 3.14159265358979 * (1.25 + 2.0 * (k - 1) / players) + turn + r.range(-0.3f, 0.3f) * 3.14159265f / players;
			const double rad = (baseRad > 0 ? baseRad : 0.40) * r.range(0.82f, 1.0f);
			p = {rnd((float)(size / 2 + rad * size * Det::cos(a))), rnd((float)(size / 2 - rad * size * Det::sin(a)))};
		} else if (var.layout == 2) {	// two sides facing: half along one edge, half along the other
			const int half = (players + 1) / 2, side = (k - 1) < half ? 0 : 1, i = side ? (k - 1 - half) : (k - 1), n = side ? players - half : half;
			const float u = size * (0.5f + (n > 1 ? (i / (float)(n - 1) - 0.5f) * (baseRad > 0 ? 0.42f : 0.66f) : 0.0f)) + r.range(-0.03f, 0.03f) * size;
			const float v = size * (side ? (baseRad > 0 ? 0.74f : 0.86f) : (baseRad > 0 ? 0.26f : 0.14f));
			const float a = turn;
			const float x = u - size / 2, y = v - size / 2;
			p = {rnd(size / 2 + x * Det::cos(a) - y * Det::sin(a)), rnd(size / 2 + x * Det::sin(a) + y * Det::cos(a))};
		} else if (var.layout == 4 && players >= 4) {	// in pairs: two bases side by side, the pairs evenly round
			const int pairs = (players + 1) / 2, j = (k - 1) / 2;
			const bool alone = (k - 1) % 2 == 0 && k == players;	// (an odd one out: on its own)
			const double a = 3.14159265358979 * (1.25 + 2.0 * j / pairs) + turn;
			const double rad = baseRad > 0 ? baseRad : 0.39;
			const float cx = (float)(size / 2 + rad * size * Det::cos(a)), cy = (float)(size / 2 - rad * size * Det::sin(a));
			const float off = alone ? 0 : ((k - 1) % 2 ? 1.0f : -1.0f) * 0.10f * size;
			p = {rnd(cx + off * (float)Det::sin(a)), rnd(cy + off * (float)Det::cos(a))};
		} else if (var.layout == 3) {	// scattered: anywhere, but well apart
			const float lim = baseRad > 0 ? (float)baseRad * size : 0.38f * size;
			for (int tries = 0; tries < 400; ++tries) {
				const Pt q = {rnd(size / 2 + r.range(-lim, lim)), rnd(size / 2 + r.range(-lim, lim))};
				if (baseRad > 0 && dist(q, {size / 2, size / 2}) > lim) continue;
				bool ok = true;
				const float need = size * (tries < 200 ? 0.62f : 0.45f) / std::sqrt((float)players);
				for (const Pt &o : m.starts) if (dist(o, q) < need) ok = false;
				if (ok) { p = q; break; }
			}
		}
		if (style == COAST) { float u, v; toUV(p, u, v); p = fromUV(u, size * 0.25f + v * 0.75f); p = {rnd(p.x), rnd(p.y)}; }	// (squeezed away from the sea)
		m.starts.push_back(p);
	}
	auto inside = [&](Pt p, float margin) { return p.x > margin && p.y > margin && p.x < size - margin && p.y < size - margin; };
	// lakes: round-ish, away from the bases, the middle and the ways between them
	struct Lake { Pt c; float rad[33]; };
	std::vector<Lake> lakeList;
	float lakeR = 0;	// the great lake's radius (0: none)
	if (var.centralLake) {
		float nearest = 1e9f;
		for (const Pt &s : m.starts) nearest = std::min(nearest, dist(s, mid));
		const float R0 = std::min(r.range(0.10f, style == ISLAND ? 0.13f : 0.17f) * size, nearest - 0.16f * size), ph = r.range(0, 6.28f), ph2 = r.range(0, 6.28f);
		if (R0 > 0.05f * size) {
			Lake L;
			L.c = mid;
			for (int k = 0; k <= 32; ++k) L.rad[k] = R0 * (1 + 0.12f * Det::sin(2 * pi * k / 32 * 2 + ph) + 0.07f * Det::sin(2 * pi * k / 32 * 5 + ph2));
			L.rad[32] = L.rad[0];
			lakeList.push_back(L);
			lakeR = R0 * 1.2f;
			river = false;
		}
	}
	for (int tries = 0; tries < 300 && (int)lakeList.size() < lakes; ++tries) {
		Lake L;
		L.c = {r.range(0.12f * size, 0.88f * size), r.range(0.12f * size, 0.88f * size)};
		const float R0 = r.range(0.045f, 0.07f) * size, ph = r.range(0, 6.28f);
		for (int k = 0; k <= 32; ++k) L.rad[k] = R0 * (1 + 0.18f * Det::sin(2 * pi * k / 32 * 3 + ph));
		L.rad[32] = L.rad[0];
		bool ok = seaLand(L.c) > R0 * 1.3f + 120;
		for (const Pt &s : m.starts) if (dist(s, L.c) < 0.24f * size + R0 || segDist(L.c, s, mid) < R0 * 1.3f + 70) ok = false;
		if (dist(L.c, mid) < 0.14f * size + R0) ok = false;
		for (const Lake &o : lakeList) if (dist(o.c, L.c) < R0 * 3 + (lakeR > 0 && &o == &lakeList[0] ? lakeR : 0)) ok = false;
		if (ok) lakeList.push_back(L);
	}
	auto lakeRad = [&](const Lake &L, Pt p) { float a = Det::atan2(p.y - L.c.y, p.x - L.c.x); if (a < 0) a += 2 * pi; const float t = a / (2 * pi) * 32; const int i = std::min(31, (int)t); const float f = t - i; return L.rad[i] * (1 - f) + L.rad[i + 1] * f; };
	// how far p is from all standing water (sea, lakes; negative: in it)
	auto landDist = [&](Pt p) -> float {
		float d = seaLand(p);
		for (const Lake &L : lakeList) d = std::min(d, dist(p, L.c) - lakeRad(L, p));
		return d;
	};

	// the river: in at a gap between two bases, past the middle, out at the gap most across from it
	if (river) {
		const float pi = 3.14159265f;
		auto startAngle = [&](int k) { return pi * (1.25f + 2.0f * (k - 1) / players) + turn; };
		float g1 = startAngle(1) + pi / players;	// (in the world, angle a points to (cos a, -sin a))
		float best = -1, g2 = g1 + pi;
		for (int k = 1; k <= players; ++k) {
			const float g = startAngle(k) + pi / players;
			const float d = std::fabs(std::remainder(g - g1, 2 * pi));
			if (d > best + 0.01f) { best = d; g2 = g; }
		}
		if (var.layout != 0) { g1 = r.range(0, 2 * pi); g2 = g1 + pi + r.range(-0.7f, 0.7f); }	// (bases not evenly round: a river from anywhere across)
		const Pt p0 = {mid.x + 0.75f * size * Det::cos(g1), mid.y - 0.75f * size * Det::sin(g1)};
		const Pt p2 = {mid.x + 0.75f * size * Det::cos(g2), mid.y - 0.75f * size * Det::sin(g2)};
		const float amp = 0.035f * size, waves = r.range(2.0f, 3.5f), phase = r.range(0, 6.28f);
		const int N = 48;
		for (int i = 0; i <= N; ++i) {
			const float t = (float)i / N, u = 1 - t;
			Pt p = {u * u * p0.x + 2 * u * t * mid.x + t * t * p2.x, u * u * p0.y + 2 * u * t * mid.y + t * t * p2.y};
			const float tx = 2 * u * (mid.x - p0.x) + 2 * t * (p2.x - mid.x), ty = 2 * u * (mid.y - p0.y) + 2 * t * (p2.y - mid.y);
			const float tl = std::max(1.0f, std::sqrt(tx * tx + ty * ty));
			const float off = amp * Det::sin(phase + t * waves * 2 * pi);
			p.x += -ty / tl * off; p.y += tx / tl * off;
			m.river.push_back({rnd(p.x), rnd(p.y)});
		}
		m.riverHalf = rnd(r.range(22, 30));
		// keep the bases well away from it: else no river
		for (const Pt &s : m.starts) if (lineDist(s, m.river) < 0.2f * size) { m.river.clear(); break; }
	}
	// bridges: spread along the part of the river inside the map
	struct BridgeAt { size_t i; Pt c, n; };	// at river point i: its middle, and the direction across
	std::vector<BridgeAt> bridgeAt;
	if (!m.river.empty()) {
		std::vector<size_t> in;
		for (size_t i = 1; i + 1 < m.river.size(); ++i) if (inside(m.river[i], 0.12f * size)) in.push_back(i);
		const int count = std::min((int)in.size(), 2 + players / 3);
		for (int b = 0; b < count; ++b) {
			const size_t i = in[(size_t)((b + 0.5f) * in.size() / count)];
			const Pt a = m.river[i - 1], c = m.river[i + 1];
			const float tx = c.x - a.x, ty = c.y - a.y, tl = std::max(1.0f, std::sqrt(tx * tx + ty * ty));
			bridgeAt.push_back({i, m.river[i], {-ty / tl, tx / tl}});
		}
		// the water: the river cut at each bridge (a gap the width of the bridge)
		const float gap = 24;
		std::vector<Pt> left, right;
		auto flush = [&]() {
			if (left.size() >= 2) {
				std::vector<Pt> poly = left;
				for (size_t k = right.size(); k-- > 0;) poly.push_back(right[k]);
				m.water.push_back(poly);
				poly.push_back(poly[0]);
				m.shores.push_back(poly);
			}
			left.clear(); right.clear();
		};
		auto add = [&](Pt p, Pt n) {
			left.push_back({rnd(p.x + n.x * m.riverHalf), rnd(p.y + n.y * m.riverHalf)});
			right.push_back({rnd(p.x - n.x * m.riverHalf), rnd(p.y - n.y * m.riverHalf)});
		};
		size_t nb = 0;
		for (size_t i = 0; i < m.river.size(); ++i) {
			const Pt a = m.river[i ? i - 1 : i], c = m.river[std::min(i + 1, m.river.size() - 1)];
			const float tx = c.x - a.x, ty = c.y - a.y, tl = std::max(1.0f, std::sqrt(tx * tx + ty * ty));
			const Pt n = {-ty / tl, tx / tl}, t = {tx / tl, ty / tl};
			if (nb < bridgeAt.size() && bridgeAt[nb].i == i) {
				add({m.river[i].x - t.x * gap, m.river[i].y - t.y * gap}, n);
				flush();
				add({m.river[i].x + t.x * gap, m.river[i].y + t.y * gap}, n);
				// the bridge: across the river, a little wider than it
				const float half = m.riverHalf + 12, bw = gap - 6;
				const Pt p = m.river[i];
				m.bridgeAt.push_back({{rnd(p.x), rnd(p.y)}, Det::atan2(n.y, n.x)});
				m.bridges.push_back({{rnd(p.x + n.x * half - t.x * bw), rnd(p.y + n.y * half - t.y * bw)}, {rnd(p.x + n.x * half + t.x * bw), rnd(p.y + n.y * half + t.y * bw)},
					{rnd(p.x - n.x * half + t.x * bw), rnd(p.y - n.y * half + t.y * bw)}, {rnd(p.x - n.x * half - t.x * bw), rnd(p.y - n.y * half - t.y * bw)}});
				++nb;
				continue;
			}
			// (a point too close to a bridge would fall in its gap)
			bool near = false;
			for (const BridgeAt &b : bridgeAt) if (dist(m.river[i], b.c) < gap + 4) near = true;
			if (!near) add(m.river[i], n);
		}
		flush();
	}
	auto inRiver = [&](Pt p, float margin) { return !m.river.empty() && lineDist(p, m.river) < m.riverHalf + margin; };
	auto inWater = [&](Pt p, float margin) { return inRiver(p, margin) || landDist(p) < margin; };
	// move a point off the water (straight away from the river or a lake, toward the land's middle from the sea)
	auto dry = [&](Pt p, float margin) {
		for (int k = 0; k < 80 && inWater(p, margin); ++k) {
			float dx = 0, dy = 0;
			if (inRiver(p, margin)) {
				size_t best = 0;
				for (size_t i = 0; i < m.river.size(); ++i) if (dist(p, m.river[i]) < dist(p, m.river[best])) best = i;
				dx = p.x - m.river[best].x; dy = p.y - m.river[best].y;
			} else if (seaLand(p) < margin) { dx = mid.x - p.x; dy = mid.y - p.y; }
			else for (const Lake &L : lakeList) if (dist(p, L.c) - lakeRad(L, p) < margin) { dx = p.x - L.c.x; dy = p.y - L.c.y; break; }
			float d = std::sqrt(dx * dx + dy * dy);
			if (d < 1) { dx = 1; dy = 0; d = 1; }
			p.x += dx / d * 10; p.y += dy / d * 10;
		}
		return Pt{rnd(p.x), rnd(p.y)};
	};

	// roads: from each base to its nearest bridge (or to the middle), and from each bridge's other
	// end to the nearest base on that side
	auto road = [&](Pt a, Pt b) {
		const float dx = b.x - a.x, dy = b.y - a.y, l = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
		const float bend = r.range(-0.08f, 0.08f) * l;
		std::vector<Pt> line;
		for (int i = 0; i <= 8; ++i) {
			const float t = i / 8.0f, off = bend * Det::sin(t * 3.14159265f);
			line.push_back({rnd(a.x + dx * t - dy / l * off), rnd(a.y + dy * t + dx / l * off)});
		}
		m.roads.push_back(line);
	};
	auto side = [&](const BridgeAt &b, Pt p) { return (p.x - b.c.x) * b.n.x + (p.y - b.c.y) * b.n.y > 0 ? 1 : -1; };
	auto fromBase = [&](Pt s, Pt to) {	// a road begins at the edge of the base, not in its middle
		const float dx = to.x - s.x, dy = to.y - s.y, d = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
		return Pt{s.x + dx / d * 90, s.y + dy / d * 90};
	};
	if (!bridgeAt.empty()) {
		std::vector<int> used(bridgeAt.size() * 2, 0);	// each bridge end: has a road
		for (const Pt &s : m.starts) {
			size_t best = 0;
			for (size_t b = 0; b < bridgeAt.size(); ++b) if (dist(s, bridgeAt[b].c) < dist(s, bridgeAt[best].c)) best = b;
			const BridgeAt &b = bridgeAt[best];
			const int sd = side(b, s);
			const Pt end = {b.c.x + b.n.x * sd * (m.riverHalf + 12), b.c.y + b.n.y * sd * (m.riverHalf + 12)};
			road(fromBase(s, end), end);
			used[best * 2 + (sd > 0)] = 1;
		}
		for (size_t b = 0; b < bridgeAt.size(); ++b)
			for (int sd : {-1, 1}) {
				if (used[b * 2 + (sd > 0)]) continue;
				const Pt end = {bridgeAt[b].c.x + bridgeAt[b].n.x * sd * (m.riverHalf + 12), bridgeAt[b].c.y + bridgeAt[b].n.y * sd * (m.riverHalf + 12)};
				int best = -1;
				for (size_t k = 0; k < m.starts.size(); ++k)
					if (side(bridgeAt[b], m.starts[k]) == sd && (best < 0 || dist(m.starts[k], end) < dist(m.starts[(size_t)best], end))) best = (int)k;
				if (best >= 0) road(fromBase(m.starts[(size_t)best], end), end);
			}
	} else {
		for (const Pt &s : m.starts) {
			const float dx = mid.x - s.x, dy = mid.y - s.y, d = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
			const float stop = lakeR > 0 ? lakeR + 70 : 45;	// (to the great lake's shore)
			road(fromBase(s, mid), {mid.x - dx / d * stop, mid.y - dy / d * stop});
		}
	}

	const size_t mainRoads = m.roads.size();	// (the roads from the bases; the streets of villages and cities come later)
	// supply piles: one by each base, toward the middle; and some in the middle, worth fighting for
	for (const Pt &s : m.starts) {
		const float dx = mid.x - s.x, dy = mid.y - s.y, d = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
		m.supplies.push_back(dry({rnd(s.x + dx / d * 170), rnd(s.y + dy / d * 170)}, 50));
	}
	const int middle = std::max(1, players / 2);
	for (int k = 0; k < middle; ++k) {
		const double a = 3.14159265358979 * (0.25 + 2.0 * k / middle) + turn;
		const float rr = lakeR > 0 ? lakeR + 160 : middle == 1 ? 0 : 0.12f * size;
		m.supplies.push_back(dry({rnd(mid.x + rr * (float)Det::cos(a)), rnd(mid.y + rr * (float)Det::sin(a))}, 50));
	}
	// a big map: more supply piles spread over it (about one for every 2500 x 2500)
	const int extra = std::min(40, (int)(size * size / (2500.0f * 2500.0f)) - players);
	for (int tries = 0; tries < 400 && extra > 0 && (int)m.supplies.size() < players + middle + extra; ++tries) {
		const Pt q = {r.range(0.08f * size, 0.92f * size), r.range(0.08f * size, 0.92f * size)};
		bool ok = !inWater(q, 80);
		for (const Pt &s : m.starts) if (dist(q, s) < 0.12f * size) ok = false;
		for (const Pt &o : m.supplies) if (dist(q, o) < 0.1f * size) ok = false;
		if (ok) m.supplies.push_back({rnd(q.x), rnd(q.y)});
	}
	// houses (infantry can go in and fire from them) between neighbouring bases, oil derricks a
	// little further out (capture them: money); villages of houses along the roads
	auto clampIn = [&](float v) { return std::max(100.0f, std::min(size - 100.0f, v)); };
	for (int k = 0; k < players; ++k) {
		const Pt a = m.starts[(size_t)k], b = m.starts[(size_t)(k + 1) % players];
		float dx = (a.x + b.x) / 2 - mid.x, dy = (a.y + b.y) / 2 - mid.y, d = std::sqrt(dx * dx + dy * dy);
		bool beside = false;
		if (d < 50) { dx = -(b.y - a.y); dy = b.x - a.x; d = std::max(1.0f, std::sqrt(dx * dx + dy * dy)); beside = true; }	// (two bases: beside the middle, one on each side)
		const float rr = beside ? 0.22f * size : std::max(d * 0.8f, 0.22f * size);
		const Pt h = dry({rnd(mid.x + dx / d * rr), rnd(mid.y + dy / d * rr)}, 40);
		m.houses.push_back(h);
		if (k % 2 == 0 || players % 2 == 1) m.derricks.push_back(dry({rnd(clampIn(h.x + dx / d * 110)), rnd(clampIn(h.y + dy / d * 110))}, 40));
	}
	// neutral tech buildings (capture them): between neighbouring bases, nearer the middle than the houses
	for (int k = 0; k < players; ++k) {
		const Pt a = m.starts[(size_t)k], b = m.starts[(size_t)(k + 1) % players];
		float dx = (a.x + b.x) / 2 - mid.x, dy = (a.y + b.y) / 2 - mid.y, d = std::sqrt(dx * dx + dy * dy);
		if (d < 50) { dx = -(b.y - a.y); dy = b.x - a.x; d = std::max(1.0f, std::sqrt(dx * dx + dy * dy)); }
		const float ang = 0.45f;	// (turned off the houses' line)
		const float tx = dx * Det::cos(ang) - dy * Det::sin(ang), ty = dx * Det::sin(ang) + dy * Det::cos(ang);
		Pt t = dry({rnd(clampIn(mid.x + tx / d * 0.3f * size)), rnd(clampIn(mid.y + ty / d * 0.3f * size))}, 50);
		bool ok = true;
		for (const auto *v : {&m.supplies, &m.houses, &m.derricks}) for (const Pt &o : *v) if (dist(o, t) < 80) ok = false;
		if (ok) m.tech.push_back({t, k % 5});
	}
	for (const auto &rd : m.roads) {	// a village: two houses beside the road, past half way
		const Pt p = rd[5], q = rd[6];
		if (inside(rd[4], 60) && !inWater(rd[4], 30)) m.cars.push_back(rd[4]);
		const float dx = q.x - p.x, dy = q.y - p.y, l = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
		for (int sd : {-1, 1}) {
			const Pt h = {rnd(p.x - dy / l * 38 * sd), rnd(p.y + dx / l * 38 * sd)};
			bool ok = inside(h, 60) && !inWater(h, 40);
			for (const Pt &o : m.houses) if (dist(o, h) < 60) ok = false;
			for (const Pt &o : m.supplies) if (dist(o, h) < 70) ok = false;
			for (const Pt &o : m.derricks) if (dist(o, h) < 70) ok = false;
			for (const auto &o : m.tech) if (dist(o.first, h) < 70) ok = false;
			if (ok) m.houses.push_back(h);
		}
	}
	// the railway: a loop round the middle, inside the bases (over a river on its own bridges; not through lakes or the sea,
	// nor near the bases)
	for (int tries = 0; rail && m.rail.empty() && tries < 8; ++tries) {
		const float R = (style == ISLAND ? 0.13f : 0.17f) * size * (1 + 0.06f * (tries % 3)), ph = r.range(0, 6.28f);
		std::vector<Pt> loop;
		bool ok = true;
		for (int k = 0; k < 16 && ok; ++k) {
			const float a = ph + 6.2831853f * k / 16, rr = R * (1 + 0.08f * Det::sin(3 * a));
			const Pt q = {rnd(mid.x + Det::cos(a) * rr), rnd(mid.y + Det::sin(a) * rr)};
			if (landDist(q) < 40 || !inside(q, 80)) ok = false;
			for (const Pt &st : m.starts) if (dist(q, st) < 0.14f * size) ok = false;
			loop.push_back(q);
		}
		for (size_t k = 0; k < loop.size() && ok; ++k) {	// (not through the villages, supplies, derricks, tech buildings)
			const Pt a = loop[k], b = loop[(k + 1) % loop.size()];
			for (const auto *v : {&m.supplies, &m.houses, &m.derricks}) for (const Pt &o : *v) if (segDist(o, a, b) < 55) ok = false;
			for (const auto &o : m.tech) if (segDist(o.first, a, b) < 60) ok = false;
		}
		if (ok) m.rail = loop;
	}
	auto nearRail = [&](Pt q, float d) { for (size_t k = 0; k < m.rail.size(); ++k) if (segDist(q, m.rail[k], m.rail[(k + 1) % m.rail.size()]) < d) return true; return false; };
	auto freeSpot = [&](Pt h, float fromHouses) {	// (somewhere a building may go: dry, inside, away from the bases and the rest)
		if (!inside(h, 60) || inWater(h, 40)) return false;
		for (const Pt &st : m.starts) if (dist(st, h) < 0.16f * size) return false;
		for (const Pt &o : m.houses) if (dist(o, h) < fromHouses) return false;
		for (const Pt &o : m.supplies) if (dist(o, h) < 70) return false;
		for (const Pt &o : m.derricks) if (dist(o, h) < 70) return false;
		for (const auto &o : m.tech) if (dist(o.first, h) < 70) return false;
		if (nearRail(h, 45)) return false;
		return true;
	};
	auto addRoad = [&](Pt a, Pt b) {	// (a straight street, 9 points as the roads are)
		std::vector<Pt> line;
		for (int i = 0; i <= 8; ++i) line.push_back({rnd(a.x + (b.x - a.x) * i / 8), rnd(a.y + (b.y - a.y) * i / 8)});
		m.roads.push_back(line);
	};
	// a city: streets in a grid round the middle, its blocks built up
	if (look == CITY) {
		const float half = std::min(0.32f * size, 1500.0f), step = r.range(110, 140);	// (a city's size: most of a small map, at most 3000 across)
		const float a = r.range(-0.4f, 0.4f), ca = Det::cos(a), sa = Det::sin(a);
		auto at = [&](float u, float v) { return Pt{mid.x + u * ca - v * sa, mid.y + u * sa + v * ca}; };
		const int n = (int)(2 * half / step);
		for (int i = 0; i <= n; ++i)
			for (int dir = 0; dir < 2; ++dir) {	// each street in pieces: only where it is free (not into a base or the water)
				const float c = -half + i * step;
				for (int k = 0; k < n; ++k) {
					const float t0 = -half + k * step, t1 = t0 + step;
					const Pt p0 = dir ? at(c, t0) : at(t0, c), p1 = dir ? at(c, t1) : at(t1, c);
					bool ok = inside(p0, 50) && inside(p1, 50) && !inWater(p0, 20) && !inWater(p1, 20) && !inWater({(p0.x + p1.x) / 2, (p0.y + p1.y) / 2}, 20);
					for (const Pt &st : m.starts) if (segDist(st, p0, p1) < 0.15f * size) ok = false;
					if (ok) addRoad(p0, p1);
				}
			}
		for (int i = 0; i < n; ++i)	// the blocks: a building or two in each
			for (int j = 0; j < n; ++j) {
				const int many = 2 + r.below(2);
				for (int b = 0; b < many; ++b) {
					const float jx = r.range(-0.18f, 0.18f), jy = r.range(-0.18f, 0.18f);	// (in this order: a call's arguments have none)
					const Pt h = at(-half + (i + 0.5f) * step + jx * step, -half + (j + 0.5f) * step + jy * step);
					const Pt hr = {rnd(h.x), rnd(h.y)};
					if (freeSpot(hr, 42) && dist(hr, mid) > 70) m.houses.push_back(hr);
				}
			}
	}
	// a big map: more villages (houses along a road, a car), more oil and tech buildings, spread over it
	if (size > 2600) {
		const int extra = std::min(160, (int)(1.3f * size * size / (2600.0f * 2600.0f)) - 1);	// (by its area: a big map filled with villages)
		int made = 0;
		for (int tries = 0; tries < 5000 && made < extra; ++tries) {
			const Pt c = {rnd(r.range(0.08f, 0.92f) * size), rnd(r.range(0.08f, 0.92f) * size)};
			if (!freeSpot(c, 260)) continue;
			const float a = r.range(0, 6.2831853f), len = r.range(160, 280);
			const Pt p0 = {c.x - Det::cos(a) * len / 2, c.y - Det::sin(a) * len / 2}, p1 = {c.x + Det::cos(a) * len / 2, c.y + Det::sin(a) * len / 2};
			if (inWater(p0, 30) || inWater(p1, 30) || !inside(p0, 50) || !inside(p1, 50)) continue;
			addRoad(p0, p1);
			const int houses = 3 + r.below(3);
			for (int k = 0; k < houses; ++k) {
				const float t = r.range(-0.4f, 0.4f) * len, sd = (k % 2) ? 38.0f : -38.0f;
				const Pt h = {rnd(c.x + Det::cos(a) * t - Det::sin(a) * sd), rnd(c.y + Det::sin(a) * t + Det::cos(a) * sd)};
				if (freeSpot(h, 55)) m.houses.push_back(h);
			}
			if (!inWater(c, 30)) m.cars.push_back(c);
			if (made % 2 == 0) {	// (an oil derrick, or a tech building, beside it)
				const Pt d = {rnd(c.x + Det::cos(a + 1.57f) * 140), rnd(c.y + Det::sin(a + 1.57f) * 140)};
				if (freeSpot(d, 90)) { if (made % 4 == 0) m.derricks.push_back(d); else m.tech.push_back({d, made % 5}); }
			}
			++made;
		}
		// and tech buildings of their own, spread over it (by its area)
		const int techs = std::min(40, (int)(size * size / (3200.0f * 3200.0f)));
		for (int k = 0, tries = 0; k < techs && tries < 3000; ++tries) {
			const Pt d = {rnd(r.range(0.06f, 0.94f) * size), rnd(r.range(0.06f, 0.94f) * size)};
			if (!freeSpot(d, 120)) continue;
			bool far = true;
			for (const auto &o : m.tech) if (dist(o.first, d) < 600) far = false;
			if (!far) continue;
			m.tech.push_back({d, (int)(m.tech.size() % 5)});
			++k;
		}
	}

	// forests: clumps of trees away from everything (few in the desert and the city, more in the snow)
	{
		const int clumps = (int)((size / 650.0f) * (1 + size / 4000.0f) * var.forestMul * (look == DESERT ? 0.3f : look == CITY ? 0.5f : look == SNOW ? 1.4f : 1.0f)) + (look == DESERT ? 0 : 1);
		for (int c = 0, tries = 0; c < clumps && tries < 300 + clumps * 8; ++tries) {
			const Pt ctr = {r.range(0.08f * size, 0.92f * size), r.range(0.08f * size, 0.92f * size)};
			const float rad = r.range(50, 100);
			bool ok = !inWater(ctr, rad + 20) && dist(ctr, mid) > 0.1f * size + rad && !nearRail(ctr, rad + 30);
			for (const Pt &st : m.starts) if (dist(ctr, st) < 0.16f * size + rad) ok = false;
			for (const auto *v : {&m.supplies, &m.houses, &m.derricks}) for (const Pt &o : *v) if (dist(ctr, o) < rad + 60) ok = false;
			for (const auto &o : m.tech) if (dist(ctr, o.first) < rad + 60) ok = false;
			for (const auto &rd : m.roads) if (lineDist(ctr, rd) < rad + 25) ok = false;
			if (!ok) continue;
			++c;
			const int n = 6 + r.below(10);
			for (int t = 0; t < n; ++t) {
				const float a = r.range(0, 6.2831853f), d = rad * std::sqrt(r.f());
				const Pt q = {rnd(ctr.x + Det::cos(a) * d), rnd(ctr.y + Det::sin(a) * d)};
				bool free = !inWater(q, 10);
				for (const Pt &o : m.trees) if (dist(o, q) < 14) free = false;
				if (free) m.trees.push_back(q);
			}
		}
	}
	// people: one or two walking about by each house (more in the city)
	for (const Pt &h : m.houses) {
		if (m.people.size() >= 600) break;	// (each walks about: enough of them, on the biggest maps too)
		const int n = 1 + r.below(look == CITY ? 3 : 2);
		for (int k = 0; k < n; ++k) {
			const float a = r.range(0, 6.2831853f);
			const Pt q = {rnd(h.x + Det::cos(a) * 34), rnd(h.y + Det::sin(a) * 34)};
			if (!inWater(q, 10) && inside(q, 40)) m.people.push_back(q);
		}
	}
	// ridges: short steep lines away from the bases, roads, river and everything else
	// (a mountain chain: a long line of ridges across the map, broken by passes)
	std::vector<std::vector<Pt>> chain;
	if (var.chain) {
		const float a0 = r.range(0, 6.2831853f);
		const Pt c0 = {size / 2 + Det::cos(a0) * size * 0.40f, size / 2 + Det::sin(a0) * size * 0.40f}, c1 = {size / 2 - Det::cos(a0) * size * 0.40f + r.range(-0.15f, 0.15f) * size, size / 2 - Det::sin(a0) * size * 0.40f + r.range(-0.15f, 0.15f) * size};
		const int pieces = 9;
		for (int i = 0; i < pieces; ++i) {
			if (i % 3 == 1) continue;	// (a pass)
			const float t0 = (float)i / pieces, t1 = (i + 0.8f) / pieces, w0 = Det::sin(t0 * 6 + a0) * 0.05f * size, w1 = Det::sin(t1 * 6 + a0) * 0.05f * size;
			const float dx = c1.x - c0.x, dy = c1.y - c0.y, l = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
			chain.push_back({{c0.x + dx * t0 - dy / l * w0, c0.y + dy * t0 + dx / l * w0}, {c0.x + dx * t1 - dy / l * w1, c0.y + dy * t1 + dx / l * w1}});
		}
	}
	const int want = (int)((1 + (int)(size / 700) + r.below(2)) * var.ridgeMul) + (int)chain.size();
	for (int tries = 0; tries < 300 && (int)m.ridges.size() < want; ++tries) {
		const bool fromChain = tries < (int)chain.size();
		Pt a = {r.range(0.1f * size, 0.9f * size), r.range(0.1f * size, 0.9f * size)};
		float ang = r.range(0, 6.2831853f), len = r.range(0.07f, 0.13f) * size * var.ridgeLen;
		if (fromChain) { a = chain[(size_t)tries][0]; const Pt e = chain[(size_t)tries][1]; ang = Det::atan2(e.y - a.y, e.x - a.x); len = dist(a, e); }
		const Pt b = {a.x + Det::cos(ang) * len, a.y + Det::sin(ang) * len};
		bool ok = inside(b, 0.08f * size);
		for (int i = 0; i <= 6 && ok; ++i) {
			const Pt p = {a.x + (b.x - a.x) * i / 6, a.y + (b.y - a.y) * i / 6};
			for (const Pt &s : m.starts) if (dist(p, s) < 0.22f * size) ok = false;
			if (dist(p, mid) < 0.12f * size) ok = false;
			for (const auto *v : {&m.supplies, &m.houses, &m.derricks}) for (const Pt &o : *v) if (dist(p, o) < 90) ok = false;
			for (const auto &o : m.tech) if (dist(p, o.first) < 90) ok = false;
			for (const auto &rd : m.roads) if (lineDist(p, rd) < 70) ok = false;
			if (inWater(p, 70)) ok = false;
			for (const auto &rg : m.ridges) if (lineDist(p, rg) < 120) ok = false;
			if (nearRail(p, 60)) ok = false;
			for (const Pt &t : m.trees) if (dist(p, t) < 30) ok = false;
		}
		if (ok) m.ridges.push_back({{rnd(a.x), rnd(a.y)}, {rnd(b.x), rnd(b.y)}});
	}

	// the bigger features of a random map: cliff rings, plateaus, mountains, canyon mazes, spirals,
	// boulder fields. Each wall is made of short pieces, and a piece that would cut a road or come
	// near a base, a supply pile, a derrick or a tech building is left out: so there are always ways
	// through. Houses, trees, people and cars in their way are taken away.
	struct Mesa { Pt c; float R, lift; int ramps; float rampA[2]; };
	struct Peak { Pt c; float R, top; };
	std::vector<Mesa> mesaList;
	std::vector<Peak> peakList;
	std::vector<std::vector<Pt>> walls;	// (the new walls: they become ridges)
	Rng fr(seed ^ 0xa11ce5u);	// (their own random numbers)
	auto clearOf = [&](Pt p, float fromBase, float fromThings) {
		if (!inside(p, 0.04f * size) || inWater(p, 50)) return false;
		for (const Pt &s : m.starts) if (dist(p, s) < fromBase) return false;
		for (const auto *v : {&m.supplies, &m.derricks}) for (const Pt &o : *v) if (dist(p, o) < fromThings) return false;	// (houses, trees and the like give way)
		for (const auto &o : m.tech) if (dist(p, o.first) < fromThings) return false;
		for (size_t k = 0; k < mainRoads; ++k) if (lineDist(p, m.roads[k]) < 30) return false;
		if (nearRail(p, 50)) return false;
		for (const Mesa &q : mesaList) if (dist(p, q.c) < q.R + 70) return false;
		for (const Peak &q : peakList) if (dist(p, q.c) < q.R + 50) return false;
		return true;
	};
	auto wall = [&](Pt a, Pt b, float fromBase) {
		const int n = std::max(1, (int)(dist(a, b) / 50));
		for (int i = 0; i < n; ++i) {
			const Pt p0 = {a.x + (b.x - a.x) * i / n, a.y + (b.y - a.y) * i / n}, p1 = {a.x + (b.x - a.x) * (i + 1) / n, a.y + (b.y - a.y) * (i + 1) / n};
			const Pt pm = {(p0.x + p1.x) / 2, (p0.y + p1.y) / 2};
			if (!clearOf(p0, fromBase, 60) || !clearOf(p1, fromBase, 60) || !clearOf(pm, fromBase, 60)) continue;
			bool old = false;
			for (const auto &rg : m.ridges) if (lineDist(pm, rg) < 40) old = true;
			if (!old) walls.push_back({{rnd(p0.x), rnd(p0.y)}, {rnd(p1.x), rnd(p1.y)}});
		}
	};
	auto prize = [&](Pt c) {	// something worth having (inside a ring, on a plateau)
		const float what = fr.f();
		const Pt q = {rnd(c.x), rnd(c.y)};
		if (what < 0.45f) m.supplies.push_back(q); else if (what < 0.75f) m.derricks.push_back(q); else m.tech.push_back({q, fr.below(5)});
	};
	for (int c = 0; c < var.craters; ++c) {	// rings of cliffs
		const bool middle = c == 0 && lakeR == 0;
		Pt ctr = mid;
		float nearest = 1e9f;
		for (const Pt &s : m.starts) nearest = std::min(nearest, dist(s, mid));
		float R = fr.range(0.42f, 0.58f) * nearest;
		if (!middle) {
			bool found = false;
			for (int t = 0; t < 80 && !found; ++t) {
				R = std::max(170.0f, fr.range(0.035f, 0.07f) * size);
				ctr = {fr.range(0.12f, 0.88f) * size, fr.range(0.12f, 0.88f) * size};
				found = clearOf(ctr, 0.18f * size + R, R + 30);
			}
			if (!found) continue;
		}
		const int gates = middle ? 3 + fr.below(3) : 1 + fr.below(2);
		float gateA[5];
		for (int g = 0; g < gates; ++g) gateA[g] = fr.range(0, 2 * pi);
		const float ph = fr.range(0, 6.28f);
		const int seg = std::max(12, (int)(2 * pi * R / 50));
		auto ringAt = [&](float a) { const float rr = R * (1 + 0.06f * Det::sin(3 * a + ph)); return Pt{ctr.x + Det::cos(a) * rr, ctr.y + Det::sin(a) * rr}; };
		for (int k = 0; k < seg; ++k) {
			const float a0 = 2 * pi * k / seg, a1 = 2 * pi * (k + 1) / seg;
			bool gate = false;
			for (int g = 0; g < gates; ++g) if (std::fabs(std::remainder(a0 - gateA[g], 2 * pi)) * R < 75) gate = true;
			if (!gate) wall(ringAt(a0), ringAt(a1), middle ? std::min(0.16f * size, nearest - R - 60) : 0.14f * size);
		}
		if (!middle) prize(ctr);
	}
	for (int k = 0, t = 0; k < var.mesas && t < 60 * var.mesas; ++t) {	// plateaus
		Mesa q;
		q.R = fr.range(110, 150 + std::min(250.0f, size / 50));
		q.lift = fr.range(22, 42);
		q.c = {fr.range(0.1f, 0.9f) * size, fr.range(0.1f, 0.9f) * size};
		bool ok = clearOf(q.c, 0.13f * size + q.R, q.R + 60);
		for (int a = 0; a < 16 && ok; ++a) { const float an = 2 * pi * a / 16; if (!clearOf({q.c.x + Det::cos(an) * (q.R + 20), q.c.y + Det::sin(an) * (q.R + 20)}, 0.13f * size, 60)) ok = false; }
		for (const Mesa &o : mesaList) if (dist(o.c, q.c) < o.R + q.R + 80) ok = false;
		for (const auto &rg : m.ridges) if (ok && lineDist(q.c, rg) < q.R + 50) ok = false;
		for (const auto &w : walls) if (ok && lineDist(q.c, w) < q.R + 50) ok = false;
		if (!ok) continue;
		q.ramps = 1 + fr.below(2);
		q.rampA[0] = fr.range(0, 2 * pi);
		q.rampA[1] = q.rampA[0] + pi + fr.range(-0.8f, 0.8f);
		mesaList.push_back(q);
		++k;
		prize(q.c);
	}
	for (int k = 0, t = 0; k < var.peaks && t < 60 * var.peaks; ++t) {	// mountains
		Peak q;
		q.R = fr.range(90, 140 + std::min(300.0f, size / 40));
		q.top = fr.range(50, 110);
		q.c = {fr.range(0.1f, 0.9f) * size, fr.range(0.1f, 0.9f) * size};
		bool ok = clearOf(q.c, 0.13f * size + q.R, q.R + 60);
		for (int a = 0; a < 16 && ok; ++a) { const float an = 2 * pi * a / 16; if (!clearOf({q.c.x + Det::cos(an) * q.R, q.c.y + Det::sin(an) * q.R}, 0.13f * size, 50)) ok = false; }
		for (const Peak &o : peakList) if (dist(o.c, q.c) < o.R + q.R + 60) ok = false;
		for (const auto &rg : m.ridges) if (ok && lineDist(q.c, rg) < q.R + 40) ok = false;
		for (const auto &w : walls) if (ok && lineDist(q.c, w) < q.R + 40) ok = false;
		if (!ok) continue;
		peakList.push_back(q);
		++k;
	}
	for (int z = 0; z < var.mazes; ++z) {	// canyon lands: a maze (every part reachable), turned, some walls knocked out
		const float step = fr.range(90, 140);
		const int n = std::min(16, std::max(4, (int)(fr.range(0.3f, 0.6f) * size / step)));
		const float L = n * step;
		if (L > 0.84f * size) continue;
		const Pt C = {fr.range(0.08f * size + L / 2, 0.92f * size - L / 2), fr.range(0.08f * size + L / 2, 0.92f * size - L / 2)};
		const float ang = fr.range(0, pi / 2), ca = Det::cos(ang), sa = Det::sin(ang);
		auto at = [&](float u, float v) { u -= L / 2; v -= L / 2; return Pt{C.x + u * ca - v * sa, C.y + u * sa + v * ca}; };
		std::vector<uint8_t> wallE((size_t)n * n, 1), wallN((size_t)n * n, 1), seen((size_t)n * n, 0);
		std::vector<int> stack(1, fr.below(n * n));
		seen[(size_t)stack[0]] = 1;
		while (!stack.empty()) {
			const int c = stack.back(), cx = c % n, cy = c / n;
			int opts[4], no = 0;
			if (cx + 1 < n && !seen[(size_t)c + 1]) opts[no++] = 0;
			if (cx > 0 && !seen[(size_t)c - 1]) opts[no++] = 1;
			if (cy + 1 < n && !seen[(size_t)(c + n)]) opts[no++] = 2;
			if (cy > 0 && !seen[(size_t)(c - n)]) opts[no++] = 3;
			if (!no) { stack.pop_back(); continue; }
			const int d = opts[fr.below(no)], nc = d == 0 ? c + 1 : d == 1 ? c - 1 : d == 2 ? c + n : c - n;
			if (d == 0) wallE[(size_t)c] = 0; else if (d == 1) wallE[(size_t)c - 1] = 0; else if (d == 2) wallN[(size_t)c] = 0; else wallN[(size_t)(c - n)] = 0;
			seen[(size_t)nc] = 1;
			stack.push_back(nc);
		}
		for (int c = 0; c < n * n; ++c) {
			const int cx = c % n, cy = c / n;
			const float x0 = cx * step, y0 = cy * step;
			if (cx + 1 < n && wallE[(size_t)c] && fr.f() > 0.2f) wall(at(x0 + step, y0), at(x0 + step, y0 + step), 0.17f * size);
			if (cy + 1 < n && wallN[(size_t)c] && fr.f() > 0.2f) wall(at(x0, y0 + step), at(x0 + step, y0 + step), 0.17f * size);
		}
	}
	if (var.spirals > 0) {	// arms of cliffs spiralling out of the middle, broken now and then
		const float a0 = fr.range(0, 2 * pi), turns = fr.range(0.3f, 0.7f) * (fr.f() < 0.5f ? 1 : -1);
		for (int arm = 0; arm < var.spirals; ++arm) {
			const int pieces = 48;
			auto P = [&](float t) { const float rr = (0.09f + 0.3f * t) * size, a = a0 + 2 * pi * arm / var.spirals + turns * 2 * pi * t; return Pt{mid.x + Det::cos(a) * rr, mid.y + Det::sin(a) * rr}; };
			for (int i = 0; i < pieces; ++i) if (i % 8 != 5) wall(P((float)i / pieces), P((float)(i + 1) / pieces), 0.16f * size);
		}
	}
	for (int z = 0, t = 0; z < var.boulders && t < 12 * var.boulders; ++t) {	// boulder fields
		const Pt c = {fr.range(0.08f, 0.92f) * size, fr.range(0.08f, 0.92f) * size};
		if (!clearOf(c, 0.2f * size, 120)) continue;
		++z;
		const int n = 4 + fr.below(7);
		for (int i = 0; i < n; ++i) {
			const float a = fr.range(0, 2 * pi), d = 140 * std::sqrt(fr.f()), b = fr.range(0, pi), len = fr.range(25, 60);
			const Pt p = {c.x + Det::cos(a) * d, c.y + Det::sin(a) * d};
			wall(p, {p.x + Det::cos(b) * len, p.y + Det::sin(b) * len}, 0.18f * size);
		}
	}
	if (!walls.empty() || !mesaList.empty() || !peakList.empty()) {	// (no trees, people or cars on them)
		auto onFeature = [&](Pt p) {
			for (const Mesa &q : mesaList) if (dist(p, q.c) < q.R + 25) return true;
			for (const Peak &q : peakList) if (dist(p, q.c) < q.R + 10) return true;
			for (const auto &w : walls) if (std::fabs(p.x - w[0].x) < 100 && std::fabs(p.y - w[0].y) < 100 && segDist(p, w[0], w[1]) < 40) return true;
			return false;
		};
		for (auto *v : {&m.trees, &m.people, &m.cars, &m.houses}) v->erase(std::remove_if(v->begin(), v->end(), onFeature), v->end());
		for (size_t k = m.roads.size(); k-- > mainRoads;) {	// (and the streets they cut)
			bool cut = false;
			for (const Pt &p : m.roads[k]) if (onFeature(p)) cut = true;
			if (cut) m.roads.erase(m.roads.begin() + (long)k);
		}
		for (const auto &w : walls) m.ridges.push_back(w);
	}

	// the heights: gentle hills, flat where the bases, supplies, houses, roads are; ridges high and
	// steep; the river's bed low
	const int W = m.w, H = m.h, S = std::max(6, (int)var.hillScale);	// hill noise: one random value every S cells
	const int nw = W / S + 3, nh = H / S + 3;
	std::vector<float> noise((size_t)nw * nh), fine((size_t)(nw * 2) * (nh * 2));
	for (float &v : noise) v = r.range(-1, 1);
	for (float &v : fine) v = r.range(-1, 1);
	auto sample = [&](const std::vector<float> &n, int cw, float x, float y) {
		const int ix = (int)x, iy = (int)y;
		const float fx = smooth(0, 1, x - ix), fy = smooth(0, 1, y - iy);
		auto at = [&](int a, int b) { return n[(size_t)b * cw + a]; };
		return (at(ix, iy) * (1 - fx) + at(ix + 1, iy) * fx) * (1 - fy) + (at(ix, iy + 1) * (1 - fx) + at(ix + 1, iy + 1) * fx) * fy;
	};
	// (bounding boxes: big maps are made quickly)
	struct Box { float x0, y0, x1, y1; bool near(Pt p, float m) const { return p.x > x0 - m && p.x < x1 + m && p.y > y0 - m && p.y < y1 + m; } };
	auto boxOf = [](const std::vector<Pt> &l) { Box b{1e9f, 1e9f, -1e9f, -1e9f}; for (const Pt &q : l) { b.x0 = std::min(b.x0, q.x); b.y0 = std::min(b.y0, q.y); b.x1 = std::max(b.x1, q.x); b.y1 = std::max(b.y1, q.y); } return b; };
	std::vector<Box> roadBox;
	for (const auto &rd : m.roads) roadBox.push_back(boxOf(rd));
	const Box riverBox = m.river.empty() ? Box{0, 0, 0, 0} : boxOf(m.river);
	m.height.assign((size_t)W * H, GROUND);
	m.cliff.assign((size_t)W * H, 0);
	// (flatness and the ridges: worked out only round each thing that makes them, not at every cell for every thing)
	std::vector<float> flatMap((size_t)W * H, 1.0f), ridgeAdd((size_t)W * H, 0.0f);
	auto stamp = [&](float x0, float y0, float x1, float y1, const std::function<void(size_t, Pt)> &fn) {
		const int cx0 = std::max(0, (int)std::floor(x0 / CELL) + BORDER), cy0 = std::max(0, (int)std::floor(y0 / CELL) + BORDER);
		const int cx1 = std::min(W - 1, (int)std::ceil(x1 / CELL) + BORDER), cy1 = std::min(H - 1, (int)std::ceil(y1 / CELL) + BORDER);
		for (int y = cy0; y <= cy1; ++y) for (int x = cx0; x <= cx1; ++x) fn((size_t)y * W + x, Pt{(x - BORDER) * CELL, (y - BORDER) * CELL});
	};
	for (size_t k = 0; k < m.starts.size(); ++k) {	// a base: low and gentle (buildings fit), the hills fading in round it, not a ring
		const Pt s0 = m.starts[k];
		const float R = 0.36f * size;
		stamp(s0.x - R, s0.y - R, s0.x + R, s0.y + R, [&](size_t i, Pt p) {
			const float d = dist(p, s0);
			if (d > R) return;
			const float a = Det::atan2(p.y - s0.y, p.x - s0.x), wob = 0.5f + 0.5f * Det::sin(3 * a + 1.7f * k) * Det::cos(2 * a - 0.9f * k);
			const float r0 = (0.05f + 0.06f * wob) * size;
			flatMap[i] = std::min(flatMap[i], 0.3f + 0.7f * smooth(r0, r0 + 0.2f * size, d));
		});
	}
	auto flatRound = [&](Pt o, float r0, float r1) { stamp(o.x - r1, o.y - r1, o.x + r1, o.y + r1, [&](size_t i, Pt p) { flatMap[i] = std::min(flatMap[i], smooth(r0, r1, dist(p, o))); }); };
	for (const auto *v : {&m.supplies, &m.houses, &m.derricks}) for (const Pt &o : *v) flatRound(o, 60, 110);
	for (const auto &o : m.tech) flatRound(o.first, 60, 110);
	flatRound(mid, 70, 130);
	for (const auto &rd : m.roads)
		for (size_t k = 1; k < rd.size(); ++k) {
			const Pt a = rd[k - 1], b = rd[k];
			stamp(std::min(a.x, b.x) - 60, std::min(a.y, b.y) - 60, std::max(a.x, b.x) + 60, std::max(a.y, b.y) + 60,
				[&](size_t i, Pt p) { flatMap[i] = std::min(flatMap[i], smooth(25, 60, segDist(p, a, b))); });
		}
	for (const auto &rg : m.ridges) {
		const Pt a = rg[0], b = rg[1];
		stamp(std::min(a.x, b.x) - 24, std::min(a.y, b.y) - 24, std::max(a.x, b.x) + 24, std::max(a.y, b.y) + 24, [&](size_t i, Pt p) {
			const float d = segDist(p, a, b);
			ridgeAdd[i] += 44 * (1 - smooth(8, 24, d));
			if (d <= 13) m.cliff[i] = 1;
		});
	}
	for (int y = 0; y < H; ++y)
		for (int x = 0; x < W; ++x) {
			const Pt p = {(x - BORDER) * CELL, (y - BORDER) * CELL};
			float hill = 0.75f * sample(noise, nw, (float)x / S, (float)y / S) + 0.25f * sample(fine, nw * 2, (float)x * 2 / S, (float)y * 2 / S);
			hill = std::max(0.0f, (hill - var.hillCut) * 2.0f);	// hills only where the noise is high (the rest is plain)
			float flat = flatMap[(size_t)y * W + x];	// 0: must be flat here
			const bool nearRiver = !m.river.empty() && riverBox.near(p, m.riverHalf + 60);
			const float riverD = nearRiver ? lineDist(p, m.river) : 1e9f;
			if (nearRiver) flat = std::min(flat, smooth(m.riverHalf + 20, m.riverHalf + 60, riverD));
			const float shore = (style == LAND && lakeList.empty()) ? 1e9f : landDist(p);	// (the sea and lakes: a beach, then the bed)
			if (shore < 80) flat = std::min(flat, smooth(10, 80, shore));
			float hgt = GROUND + var.hillAmp * hill * flat + ridgeAdd[(size_t)y * W + x];
			if (nearRiver) {	// the bed: low inside the banks (but not under a bridge)
				const float d = riverD;
				bool bridge = false;
				for (const BridgeAt &b : bridgeAt) if (dist(p, b.c) < 26) bridge = true;
				if (!bridge && d < m.riverHalf + 4) hgt = BED + (GROUND - BED) * smooth(m.riverHalf - 10, m.riverHalf + 4, d);
			}
			if (shore < 8) { hgt = std::min(hgt, BED + (GROUND - BED) * smooth(-16, 8, shore)); m.cliff[(size_t)y * W + x] = 0; }
			m.height[(size_t)y * W + x] = (uint8_t)std::max(1.0f, std::min(250.0f, std::round(hgt)));
		}
	// the plateaus (a flat top, cliffs round it but where the ramps go up) and the mountains
	for (const Mesa &q : mesaList) {
		const float E = 16, RAMP = 100, top = GROUND + q.lift;
		stamp(q.c.x - q.R - RAMP, q.c.y - q.R - RAMP, q.c.x + q.R + RAMP, q.c.y + q.R + RAMP, [&](size_t i, Pt p) {
			const float d = dist(p, q.c);
			if (d > q.R + RAMP) return;
			uint8_t &h = m.height[i];
			if (d <= q.R - E) { h = (uint8_t)std::round(top); m.cliff[i] = 0; return; }
			const float a = Det::atan2(p.y - q.c.y, p.x - q.c.x);
			bool ramp = false;
			for (int k = 0; k < q.ramps; ++k) if (std::fabs(std::remainder(a - q.rampA[k], 2 * pi)) * d < 45) ramp = true;
			if (ramp) {
				const float t = smooth(0, 1, (d - (q.R - E)) / (RAMP + E));
				h = (uint8_t)std::round(top + (std::max<float>(h, GROUND) - top) * t);
				m.cliff[i] = 0;
			} else if (d <= q.R) {
				const float t = (d - (q.R - E)) / E;
				h = (uint8_t)std::round(top + (std::max<float>(h, GROUND) - top) * t);
				m.cliff[i] = 1;
			}
		});
	}
	for (const Peak &q : peakList)
		stamp(q.c.x - q.R, q.c.y - q.R, q.c.x + q.R, q.c.y + q.R, [&](size_t i, Pt p) {
			const float d = dist(p, q.c);
			if (d > q.R) return;
			const float t = 1 - d / q.R;
			m.height[i] = (uint8_t)std::min(250.0f, m.height[i] + q.top * t * t * (3 - 2 * t));
			if (d < 0.7f * q.R) m.cliff[i] = 1;
		});
	// every base, supply pile, derrick and tech building reachable by ground from the first base:
	// where one is shut in by cliffs, the cheapest way through them is opened
	if (var.repair && !m.starts.empty()) {
		const int X0 = BORDER, X1 = BORDER + m.cells - 1;
		auto cellOf = [&](Pt p) {
			const int x = std::max(X0, std::min(X1, (int)std::round(p.x / CELL) + BORDER)), y = std::max(X0, std::min(X1, (int)std::round(p.y / CELL) + BORDER));
			return (size_t)y * W + x;
		};
		auto dryCell = [&](size_t i) { return m.height[i] >= 28; };	// (lower: under the water)
		std::vector<size_t> targets;
		for (const auto *v : {&m.starts, &m.supplies, &m.derricks}) for (const Pt &o : *v) targets.push_back(cellOf(o));
		for (const auto &o : m.tech) targets.push_back(cellOf(o.first));
		const size_t from = targets[0];
		const int dx4[4] = {1, -1, 0, 0}, dy4[4] = {0, 0, 1, -1};
		for (int round = 0; round < 4; ++round) {
			std::vector<uint8_t> seen((size_t)W * H, 0);
			std::vector<size_t> q(1, from);
			seen[from] = 1;
			for (size_t qi = 0; qi < q.size(); ++qi) {
				const int x = (int)(q[qi] % W), y = (int)(q[qi] / W);
				for (int d = 0; d < 4; ++d) {
					const int nx = x + dx4[d], ny = y + dy4[d];
					if (nx < X0 || ny < X0 || nx > X1 || ny > X1) continue;
					const size_t ni = (size_t)ny * W + nx;
					if (!seen[ni] && !m.cliff[ni] && dryCell(ni)) { seen[ni] = 1; q.push_back(ni); }
				}
			}
			std::vector<size_t> shut;
			for (size_t t : targets) if (!seen[t]) shut.push_back(t);
			if (shut.empty()) break;
			// the cheapest ways (a cliff cell costs much more than open ground; water cannot be crossed)
			std::vector<int> cost((size_t)W * H, 0x7fffffff), pred((size_t)W * H, -1);
			std::priority_queue<std::pair<long long, long long>, std::vector<std::pair<long long, long long>>, std::greater<std::pair<long long, long long>>> pq;
			cost[from] = 0;
			pq.push({0, (long long)from});
			while (!pq.empty()) {
				const long long c = pq.top().first;
				const size_t i = (size_t)pq.top().second;
				pq.pop();
				if (c != cost[i]) continue;
				const int x = (int)(i % W), y = (int)(i / W);
				for (int d = 0; d < 4; ++d) {
					const int nx = x + dx4[d], ny = y + dy4[d];
					if (nx < X0 || ny < X0 || nx > X1 || ny > X1) continue;
					const size_t ni = (size_t)ny * W + nx;
					if (!dryCell(ni)) continue;
					const int nc = (int)c + (m.cliff[ni] ? 40 : 1);
					if (nc < cost[ni]) { cost[ni] = nc; pred[ni] = (int)i; pq.push({nc, (long long)ni}); }
				}
			}
			for (size_t t : shut) {
				if (pred[t] < 0 && t != from) continue;	// (only water between: nothing to open)
				for (long long i = (long long)t; i >= 0; i = pred[(size_t)i]) {
					if (!m.cliff[(size_t)i]) continue;
					const int x = (int)(i % W), y = (int)(i / W);
					for (int yy = y - 2; yy <= y + 2; ++yy) for (int xx = x - 2; xx <= x + 2; ++xx)	// (a pass five cells wide)
						if (xx >= 0 && yy >= 0 && xx < W && yy < H) m.cliff[(size_t)yy * W + xx] = 0;
				}
			}
		}
	}
	// the standing water's areas (the engine's water: ground units keep out) and shores
	const float B = BORDER * CELL;
	auto rays = [&](float a) {	// where the ray from the middle at angle a leaves the whole map (its border included)
		const float cx = Det::cos(a), cy = Det::sin(a);
		float t = 1e9f;
		if (cx > 1e-6f) t = std::min(t, (size + B - centre.x) / cx); if (cx < -1e-6f) t = std::min(t, (-B - centre.x) / cx);
		if (cy > 1e-6f) t = std::min(t, (size + B - centre.y) / cy); if (cy < -1e-6f) t = std::min(t, (-B - centre.y) / cy);
		return Pt{rnd(centre.x + cx * t), rnd(centre.y + cy * t)};
	};
	if (style == ISLAND) {
		std::vector<Pt> coast;
		for (int k = 0; k <= NA; ++k) { const float a = 2 * pi * k / NA; coast.push_back({rnd(centre.x + Det::cos(a) * coastTab[k]), rnd(centre.y + Det::sin(a) * coastTab[k])}); }
		m.shores.push_back(coast);
		const int SECT = 8, per = NA / SECT;
		for (int sct = 0; sct < SECT; ++sct) {	// the sea in pieces round the island: the coast, then out to the map's edge and back
			std::vector<Pt> poly;
			for (int k = sct * per; k <= (sct + 1) * per; ++k) poly.push_back(coast[(size_t)k]);
			const float a0 = 2 * pi * sct * per / NA, a1 = 2 * pi * (sct + 1) * per / NA;
			poly.push_back(rays(a1));
			const Pt corners[4] = {{size + B, size + B}, {-B, size + B}, {-B, -B}, {size + B, -B}};	// (at 45, 135, 225, 315 degrees)
			for (int c = 3; c >= 0; --c) { const float ca = pi / 4 + c * pi / 2; if (ca > a0 && ca < a1) poly.push_back(corners[c]); }
			poly.push_back(rays(a0));
			m.water.push_back(poly);
		}
	} else if (style == COAST) {
		std::vector<Pt> coast;
		for (int k = -2; k <= NA + 2; ++k) { const float u = (float)k / NA; const Pt q = fromUV(u * size, tab(u)); coast.push_back({rnd(q.x), rnd(q.y)}); }
		std::vector<Pt> drawn(coast.begin() + 2, coast.end() - 2);
		m.shores.push_back(drawn);
		std::vector<Pt> poly;
		const Pt e0 = fromUV(-B, tab(0)), e1 = fromUV(size + B, tab(1));
		poly.push_back({rnd(e0.x), rnd(e0.y)});
		for (const Pt &q : coast) if (q.x >= -B && q.y >= -B && q.x <= size + B && q.y <= size + B) poly.push_back(q);
		poly.push_back({rnd(e1.x), rnd(e1.y)});
		const Pt c1 = fromUV(size + B, -B), c0 = fromUV(-B, -B);
		poly.push_back({rnd(c1.x), rnd(c1.y)}); poly.push_back({rnd(c0.x), rnd(c0.y)});
		m.water.push_back(poly);
	}
	for (const Lake &L : lakeList) {
		std::vector<Pt> poly;
		for (int k = 0; k < 32; ++k) { const float a = 2 * pi * k / 32; poly.push_back({rnd(L.c.x + Det::cos(a) * L.rad[k]), rnd(L.c.y + Det::sin(a) * L.rad[k])}); }
		m.water.push_back(poly);
		poly.push_back(poly[0]);
		m.shores.push_back(poly);
	}
	return m;
}

// the simplest map: gentle ground, the bases in opposite corners, a supply pile by each, an oil
// derrick in the middle; nothing else (no water, ridges, roads, villages or trees)
inline Map generateSimple(int players, int cells, uint32_t seed, int look)
{
	Map m;
	m.players = players; m.cells = cells; m.seed = seed; m.look = look;
	m.size = cells * CELL;
	m.w = m.h = cells + 2 * BORDER;
	const float size = m.size;
	Rng r(seed);
	const Pt mid = {size / 2, size / 2};
	for (int k = 1; k <= players; ++k) m.starts.push_back(startPos(k, players, size));
	for (const Pt &s : m.starts) {
		const float dx = mid.x - s.x, dy = mid.y - s.y, d = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
		m.supplies.push_back({rnd(s.x + dx / d * 170), rnd(s.y + dy / d * 170)});
	}
	m.derricks.push_back({rnd(mid.x), rnd(mid.y)});
	// the ground: low, broad hills, flat round the bases and the resources
	const int W = m.w, H = m.h, S = 22, nw = W / S + 3, nh = H / S + 3;
	std::vector<float> noise((size_t)nw * nh);
	for (float &v : noise) v = r.range(-1, 1);
	m.height.assign((size_t)W * H, GROUND);
	m.cliff.assign((size_t)W * H, 0);
	for (int y = 0; y < H; ++y)
		for (int x = 0; x < W; ++x) {
			const float fx0 = (float)x / S, fy0 = (float)y / S;
			const int ix = (int)fx0, iy = (int)fy0;
			const float fx = smooth(0, 1, fx0 - ix), fy = smooth(0, 1, fy0 - iy);
			auto at = [&](int a, int b) { return noise[(size_t)b * nw + a]; };
			const float n = (at(ix, iy) * (1 - fx) + at(ix + 1, iy) * fx) * (1 - fy) + (at(ix, iy + 1) * (1 - fx) + at(ix + 1, iy + 1) * fx) * fy;
			const Pt p = {(x - BORDER) * CELL, (y - BORDER) * CELL};
			float flat = 1;
			for (const Pt &s : m.starts) flat = std::min(flat, smooth(0.12f * size, 0.28f * size, dist(p, s)));
			for (const auto *v : {&m.supplies, &m.derricks}) for (const Pt &o : *v) flat = std::min(flat, smooth(60, 120, dist(p, o)));
			const float hgt = GROUND + 18 * std::max(0.0f, n) * flat;
			m.height[(size_t)y * W + x] = (uint8_t)std::max(1.0f, std::min(250.0f, std::round(hgt)));
		}
	return m;
}

inline Map generate(const Spec &s)
{
	if (s.simple) return generateSimple(s.players, s.cells, s.seed, s.look);
	return generate(s.players, s.cells, s.seed, s.river, false, s.style, s.lakes, s.look, s.weather, s.rail);
}

// a random map: its size from the number of players, the rest from the seed
// cells: its size (each side; 0: from the number of players)
inline Map generateRandom(int players, uint32_t seed, int cells = 0)
{
	Rng r(seed ^ 0x5eedu);
	const int c = cells > 0 ? cells : 110 + players * 18 + r.below(40);
	// half inland (most with a river), a quarter a coast, a quarter an island; lakes sometimes
	const float pick = r.f();
	const int style = pick < 0.5f ? LAND : pick < 0.75f ? COAST : ISLAND;
	const bool river = style == LAND && r.f() < 0.7f;
	const int lakes0 = r.below(4);	// (two statements: the order of + operands is not fixed)
	const int lakes = lakes0 + (c > 400 ? r.below(4) : 0) - 1;
	const int look = r.below(4);
	r.f();
	const int weather = CLEAR;
	const bool rail = r.f() < 0.4f;
	// and how this one differs: the bases' layout, the hills, the ridges and mountains, the forests
	Variety v;
	v.layout = r.below(4);
	v.hillScale = r.range(8, 30);
	v.hillCut = r.range(-0.05f, 0.45f);
	v.hillAmp = r.range(14, 40);
	v.ridgeMul = r.range(0.0f, 3.0f);
	v.ridgeLen = r.range(0.7f, 1.6f);
	v.chain = r.f() < 0.35f;
	v.forestMul = r.range(0.2f, 2.5f);
	// the bigger features: a theme or two for a small map, many of them on a big one (by its area)
	Rng t(seed ^ 0x7e3a1u);
	const float area = (float)c * c / (180.0f * 180.0f);	// (1: a small map; 100: the biggest)
	const int lots = std::min(30, (int)area);
	v.layout = t.f() < 0.15f ? 4 : v.layout;	// (sometimes: the bases in pairs)
	v.centralLake = t.f() < 0.2f;
	if (t.f() < 0.2f) { v.hillAmp = t.range(45, 75); v.hillCut = t.range(-0.1f, 0.15f); }	// (sometimes: wild highlands)
	if (t.f() < 0.15f) { v.hillAmp = t.range(4, 10); v.forestMul *= 0.4f; }			// (or a near flat plain)
	const int themes = 2 + t.below(2) + std::min(6, (int)(area / 4));
	for (int k = 0; k < themes; ++k)
		switch (t.below(6)) {
			case 0: v.craters += 1 + t.below(1 + lots / 4); break;
			case 1: v.mesas += 1 + t.below(2 + lots / 2); break;
			case 2: v.peaks += 1 + t.below(2 + lots / 2); break;
			case 3: v.mazes += 1 + t.below(1 + lots / 8); break;
			case 4: v.spirals = std::max(v.spirals, 2 + t.below(3)); break;
			default: v.boulders += 2 + t.below(3 + lots); break;
		}
	v.repair = true;
	return generate(players, c, seed, river, true, style, std::max(0, lakes), look, weather, rail, v);
}

struct MapObject { Pt p; float angle; std::string type; ChunkWriter::Dict dict; };

// the .map file; cacheEntry: its MapCache.ini entry (path: as the cache names it)
inline Bytes write(const Map &m, const std::string &path, const std::string &display, const std::string &nameTag, const Bytes &lightingFrom,
	std::string &cacheEntry, std::string *error = NULL)
{
	typedef ChunkWriter CW;
	const int w = m.w, h = m.h;
	const float size = m.size;
	ChunkWriter c;
	c.open("HeightMapData", 4);
	c.i32(w); c.i32(h); c.i32(BORDER);
	c.i32(1); c.i32(m.cells); c.i32(m.cells);	// one boundary: the playable area
	c.i32(w * h);
	c.bytes(m.height.data(), m.height.size());
	c.close();
	// ground texture: one class of 4x4 tiles, each tile 2x2 cells; the ridge cells flagged as cliffs
	c.open("BlendTileData", 8);
	c.i32(w * h);
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x) {
			const int tile = (x / 2) % 4 + ((y / 2) % 4) * 4;
			c.u16((uint16_t)(tile * 4 + (x & 1) + 2 * (y & 1)));
		}
	{ Bytes z((size_t)w * h * 2 * 3, 0); c.bytes(z.data(), z.size()); }	// blends, extra blends, cliff info
	{
		const int bw = (w + 7) / 8;
		Bytes flags((size_t)h * bw, 0);
		for (int y = 0; y < h; ++y)
			for (int x = 0; x < w; ++x)
				if (m.cliff[(size_t)y * w + x]) flags[(size_t)y * bw + x / 8] |= (uint8_t)(1 << (x & 7));
		c.bytes(flags.data(), flags.size());
	}
	c.i32(16);	// bitmap tiles
	c.i32(1);	// blended tiles (only the "none" entry)
	c.i32(1);	// cliff infos (only the default)
	c.i32(1);	// texture classes
	c.i32(0); c.i32(16); c.i32(4); c.i32(0); c.ascii("TDGrass");
	c.i32(0); c.i32(0);	// edge tiles, edge classes
	c.close();
	c.open("WorldInfo", 1);
	if (nameTag.empty()) c.dict({{"weather", CW::I(0)}});
	else c.dict({{"weather", CW::I(0)}, {"mapName", CW::S(nameTag)}});	// (its name: a label of the game's strings)
	c.close();
	// players: neutral, civilian, and one skirmish player per army (the AI scripts are theirs)
	static const char *const ARMY[] = {"West", "East", "Resistance"};
	c.open("SidesList", 3);
	c.i32(2 + 3);
	auto side = [&](const std::string &name, const std::string &disp, const std::string &faction) {
		c.dict({{"playerName", CW::S(name)}, {"playerIsHuman", CW::B(false)}, {"playerDisplayName", CW::S(disp)},
			{"playerFaction", CW::S(faction)}, {"playerEnemies", CW::S("")}, {"playerAllies", CW::S("")}});
		c.i32(0);	// no build list
	};
	side("", "Neutral", "");
	side("PlyrCivilian", "PlyrCivilian", "FactionCivilian");
	for (const char *a : ARMY) side(std::string("Skirmish") + a, std::string("Skirmish") + a, std::string("Faction") + a);
	c.i32(2 + 3);
	c.dict({{"teamName", CW::S("team")}, {"teamOwner", CW::S("")}, {"teamIsSingleton", CW::B(true)}});
	c.dict({{"teamName", CW::S("teamPlyrCivilian")}, {"teamOwner", CW::S("PlyrCivilian")}, {"teamIsSingleton", CW::B(true)}});
	for (const char *a : ARMY)
		c.dict({{"teamName", CW::S(std::string("teamSkirmish") + a)}, {"teamOwner", CW::S(std::string("Skirmish") + a)}, {"teamIsSingleton", CW::B(true)},
			{"teamIsAIRecruitable", CW::B(true)}});	// (its idle units can be taken into the AI's new teams)
	c.open("PlayerScriptsList", 1);
	for (int i = 0; i < 5; ++i) { c.open("ScriptList", 1); c.close(); }
	c.close();
	c.close();
	// objects: start positions, the camera, supplies, houses, derricks
	std::vector<MapObject> objs;
	int wp = 0;
	auto waypoint = [&](Pt p, const std::string &name) {
		objs.push_back({p, 0, "*Waypoints/Waypoint", {{"waypointID", CW::I(++wp)}, {"waypointName", CW::S(name)}, {"originalOwner", CW::S("team")}}});
	};
	for (int k = 1; k <= m.players; ++k) {
		char n[32]; snprintf(n, sizeof(n), "Player_%d_Start", k);
		waypoint(m.starts[(size_t)k - 1], n);
	}
	const Pt mid = {size / 2, size / 2};
	waypoint(mid, "InitialCameraPosition");
	for (const Pt &p : m.supplies) objs.push_back({p, 0, "SupplyPile", {{"originalOwner", CW::S("team")}, {"objectInitialHealth", CW::I(100)}}});
	static const char *const HOUSES[3] = {"CivilianHouse", "CivilianShop", "CivilianChurch"};	// (houses, shops, churches in turn)
	int hn = 0;
	for (const Pt &p : m.houses) objs.push_back({p, 0, HOUSES[hn++ % 3], {{"originalOwner", CW::S("team")}, {"objectInitialHealth", CW::I(100)}}});
	for (const Pt &p : m.cars) objs.push_back({p, 0, "CivilianCar", {{"originalOwner", CW::S("teamPlyrCivilian")}, {"objectInitialHealth", CW::I(100)}}});
	for (const Pt &p : m.derricks) objs.push_back({p, 0, "OilDerrick", {{"originalOwner", CW::S("team")}, {"objectInitialHealth", CW::I(100)}}});
	for (const auto &t : m.tech) objs.push_back({t.first, 0, TECH_NAMES[t.second], {{"originalOwner", CW::S("team")}, {"objectInitialHealth", CW::I(100)}}});
	{	// trees, people, the bridges (they can be knocked down), the map's events, the look and the weather
		int tn = 0;
		for (const Pt &p : m.trees) objs.push_back({p, (float)(tn++ % 7), m.look == SNOW ? "TreeSnow" : m.look == DESERT ? "TreePalm" : "Tree", {{"originalOwner", CW::S("team")}, {"objectInitialHealth", CW::I(100)}}});
		for (const Pt &p : m.people) objs.push_back({p, 0, "CivilianPerson", {{"originalOwner", CW::S("teamPlyrCivilian")}, {"objectInitialHealth", CW::I(100)}}});
		for (const auto &b : m.bridgeAt) objs.push_back({b.first, b.second, "CivilianBridge", {{"originalOwner", CW::S("team")}, {"objectInitialHealth", CW::I(100)}}});
		objs.push_back({{size / 2, size / 2}, 0, "MapEvents", {{"originalOwner", CW::S("team")}, {"objectInitialHealth", CW::I(100)}}});
		{	// two places a satellite may fall (each once in a while): away from the bases, on dry land
			uint32_t h = m.seed * 2654435761u + 77;
			int made = 0;
			for (int tries = 0; tries < 200 && made < 2; ++tries) {
				h ^= h << 13; h ^= h >> 17; h ^= h << 5;
				const Pt q = {rnd((0.15f + 0.7f * (h % 1000) / 1000.0f) * size), rnd((0.15f + 0.7f * ((h / 1000) % 1000) / 1000.0f) * size)};
				bool ok = true;
				for (const Pt &st : m.starts) if (dist(q, st) < 0.2f * size) ok = false;
				const int gx = (int)(q.x / CELL) + BORDER, gy = (int)(q.y / CELL) + BORDER;
				if (gx < 0 || gy < 0 || gx >= m.w || gy >= m.h || m.height[(size_t)gy * m.w + gx] < GROUND - 4) ok = false;	// (not in water)
				if (ok) { objs.push_back({q, 0, "CrashSite", {{"originalOwner", CW::S("team")}, {"objectInitialHealth", CW::I(100)}}}); ++made; }
			}
		}
		char n[48];
		snprintf(n, sizeof(n), "Look_%d_%d", m.look, m.weather);
		waypoint({8, 8}, n);
	}
	std::vector<std::pair<int, int>> links;	// (waypoint links: the railway)
	if (!m.rail.empty()) {
		const int first = wp + 1;
		for (size_t k = 0; k < m.rail.size(); ++k) {
			char n[32];
			const bool wet = !m.river.empty() && (lineDist(m.rail[k], m.river) < m.riverHalf + 30 || lineDist(m.rail[(k + 1) % m.rail.size()], m.river) < m.riverHalf + 30);
			snprintf(n, sizeof(n), wet ? "Rail_%dTunnel" : k == m.rail.size() / 2 ? "Rail_%dStation" : "Rail_%d", (int)k + 1);	// ("Tunnel": the train's own bridge over the river)
			waypoint(m.rail[k], n);
			links.push_back({first + (int)k, first + (int)((k + 1) % m.rail.size())});
		}
		const float a = Det::atan2(m.rail[1].y - m.rail[0].y, m.rail[1].x - m.rail[0].x);
		objs.push_back({m.rail[0], a, "Locomotive", {{"originalOwner", CW::S("teamPlyrCivilian")}, {"objectInitialHealth", CW::I(100)}}});
	}
	c.open("ObjectsList", 3);
	for (auto &o : objs) {
		c.open("Object", 3);
		c.real(o.p.x); c.real(o.p.y); c.real(o.type.rfind("*Waypoints", 0) == 0 ? GROUND_Z : 0.0f); c.real(o.angle); c.i32(0);	// (z: above the ground there; the engine adds the ground's height (20 left things floating))
		c.ascii(o.type);
		c.dict(o.dict);
		c.close();
	}
	c.close();
	// areas: the water (ground units cannot go in), and the roads and bridges (for the map's
	// drawing: "Road n", "Bridge n")
	c.open("PolygonTriggers", 4);
	c.i32((int32_t)(m.water.size() + m.roads.size() + m.bridges.size() + (m.rail.empty() ? 0 : 1)));
	int id = 0;
	auto area = [&](const std::string &name, bool water, const std::vector<Pt> &pts, int z) {
		c.ascii(name);
		c.ascii("");	// layer
		c.i32(++id);
		c.byte(water ? 1 : 0);
		c.byte(0); c.i32(0);	// not a (drawn) river
		c.i32((int32_t)pts.size());
		for (const Pt &p : pts) { c.i32((int32_t)p.x); c.i32((int32_t)p.y); c.i32(z); }
	};
	for (size_t i = 0; i < m.water.size(); ++i) area("Water " + std::to_string(i + 1), true, m.water[i], WATER_Z);
	for (size_t i = 0; i < m.roads.size(); ++i) area("Road " + std::to_string(i + 1), false, m.roads[i], 0);
	for (size_t i = 0; i < m.bridges.size(); ++i) area("Bridge " + std::to_string(i + 1), false, m.bridges[i], 0);
	if (!m.rail.empty()) { std::vector<Pt> loop = m.rail; loop.push_back(m.rail[0]); area("Rail 1", false, loop, 0); }
	c.close();
	uint16_t lv = 3;
	Bytes lighting;
	if (!findChunk(lightingFrom, "GlobalLighting", lv, lighting)) { if (error) *error = "no lighting to copy"; return Bytes(); }
	c.open("GlobalLighting", lv);
	c.bytes(lighting.data(), lighting.size());
	c.close();
	c.open("WaypointsList", 1);
	c.i32((int32_t)links.size());
	for (const auto &l : links) { c.i32(l.first); c.i32(l.second); }
	c.close();
	Bytes file = c.finish();
	// its entry in the map cache (inimapcache.cpp)
	std::ostringstream e;
	char buf[160];
	e << "MapCache " << quotedAscii(lower(path)) << "\n";
	e << "  fileSize = " << file.size() << "\n  fileCRC = " << crcOf(file) << "\n";
	e << "  timestampLo = 0\n  timestampHi = 0\n  isOfficial = yes\n";
	e << "  displayName = " << quotedUnicode(display) << "\n  nameLookupTag = " << quotedAscii(nameTag) << "\n";
	e << "  isMultiplayer = yes\n  numPlayers = " << m.players << "\n";
	snprintf(buf, sizeof(buf), "  extentMin = X:0.00 Y:0.00 Z:0.00\n  extentMax = X:%.2f Y:%.2f Z:0.00\n", size, size); e << buf;
	snprintf(buf, sizeof(buf), "  InitialCameraPosition = X:%.2f Y:%.2f Z:%.2f\n", mid.x, mid.y, GROUND_Z); e << buf;
	for (int k = 0; k < m.players; ++k) {
		snprintf(buf, sizeof(buf), "  Player_%d_Start = X:%.2f Y:%.2f Z:%.2f\n", k + 1, m.starts[(size_t)k].x, m.starts[(size_t)k].y, GROUND_Z);
		e << buf;
	}
	for (const Pt &p : m.supplies) { snprintf(buf, sizeof(buf), "  supplyPosition = X:%.2f Y:%.2f Z:%.2f\n", p.x, p.y, GROUND_Z); e << buf; }
	for (const Pt &p : m.derricks) { snprintf(buf, sizeof(buf), "  techPosition = X:%.2f Y:%.2f Z:%.2f\n", p.x, p.y, GROUND_Z); e << buf; }
	for (const auto &t : m.tech) { snprintf(buf, sizeof(buf), "  techPosition = X:%.2f Y:%.2f Z:%.2f\n", t.first.x, t.first.y, GROUND_Z); e << buf; }
	e << "END\n\n";
	cacheEntry = e.str();
	return file;
}

}	// namespace MapGen

/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pnet.cpp: online play; see p2pnet.h and ONLINEPLAN.md.
**
**	Parts, in order:
**	  1. files in user/online: the identity, known players, blocked keys, relays, STUN servers
**	  2. the version and content hash (only identical games play together)
**	  3. the online thread, its action queue and the snapshot for the UI
**	  4. finding players and games: Nostr presence, game cards, gift-wrapped join messages
**	  5. connecting: candidate addresses (IPv6, STUN, router port mapping) and the transport
**	  6. the lobby protocol between the host and its players / observers (fixed binary)
**	  7. the match: signed slot table, then the engine's commands (p2pwire.h)
*/
#include "p2pnet.h"
#include "p2pbase.h"
#include "p2pcrypto.h"
#include "p2pnat.h"
#include "p2pnostr.h"
#include "p2ptransport.h"
#include "p2pwire.h"

#include "pfs.h"
#include "update.h"
#include "embedded.h"
#include "port_build_id.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <sddl.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using namespace P2P;

namespace Online {

bool Setup::operator==(const Setup &o) const
{
	if (map != o.map || randomSeed != o.randomSeed || randomSize != o.randomSize || memcmp(mapHash, o.mapHash, 32) || mapName != o.mapName ||
		cash != o.cash || speed != o.speed || superweapons != o.superweapons || maxObservers != o.maxObservers ||
		observers != o.observers)
		return false;
	for (int i = 0; i < 8; ++i) {
		const SetupSlot &a = slots[i], &b = o.slots[i];
		if (a.kind != b.kind || a.army != b.army || a.color != b.color || a.team != b.team || a.start != b.start ||
			a.name != b.name || a.key != b.key)
			return false;
	}
	return true;
}

namespace {

// ================================================================ constants (plan 13)
const int PROTOCOL = 1;
const char *const APP_TAG = "generals-terminal-p1";
const int KIND_PRESENCE = 21987;		// ephemeral: relays pass it on and don't store it
const int KIND_CARD = 31987;			// addressable game card
const int KIND_PRIVATE_CARD = 31988;	// addressable, d = H(join code secret)
const int KIND_DELETE = 5;				// NIP-09
const int KIND_WRAP = 1059;				// NIP-59 gift wrap
const int KIND_RUMOR = 21990;			// the inner, encrypted join messages
const int KIND_RECORD = 7987;			// Service Record: a player's signed statement of how a match ended (kept for good)
const int POW_RECORD = 12;				// (a record's content is ~2.5 KB: 12 bits is about a tenth of a second)
const size_t RECORDS_MAX = 20000;		// statements kept in user/online/records.txt
// proof of work (plan 13.8.7), measured: SHA-256 in software runs at ~120 MB/s, so these cost an
// honest player about a second each (a game card a minute, presence every minute)
const int POW_CARD = 18, POW_WRAP = 16, POW_PRESENCE = 14;
const int PRESENCE_EVERY_MS = 60000, PRESENCE_FORGET_MS = 180000;
const int CARD_EVERY_MS = 60000, CARD_LIFETIME_S = 300;
const int REQUEST_TIMEOUT_MS = 60000;
const uint64_t HOLD_FOR_HOST_MS = 2500;	// the first way: a joiner's handshake waits for the host's punches (Transport::connect)
const uint64_t ACCEPT_WINDOW_MS = 40000;	// a host waits this long for an accepted player (both ways: 10 s each, STUN, the relays)
const size_t MAX_PLAYERS_LISTED = 500, MAX_GAMES_LISTED = 200;
const int MAX_PENDING_REQUESTS = 20;
const int NAME_LEN = 20;
const int OBSERVER_DELAY_FRAMES = 5400;	// 3 minutes at 30 frames a second (plan 9)
const size_t OBSERVER_STORE_MAX = 32u << 20;

const char *const DEFAULT_RELAYS[] = {"wss://nos.lol", "wss://relay.primal.net", "wss://offchain.pub",
	"wss://relay.damus.io", "wss://auth.nostr1.com"};
const char *const DEFAULT_STUN[] = {"stun.cloudflare.com:3478", "stun.l.google.com:19302"};

// ================================================================ 1. files in user/online
std::string onlineDir()
{
	const std::string d = Platform::DataRoot() + "/online";
	std::error_code ec;
	fs::create_directories(d, ec);
	return d;
}

std::vector<std::string> readLines(const std::string &path, size_t maxLines = 1000)
{
	std::vector<std::string> out;
	std::ifstream f(path);
	std::string line;
	while (out.size() < maxLines && std::getline(f, line)) {
		while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
		size_t b = 0;
		while (b < line.size() && (line[b] == ' ' || line[b] == '\t')) ++b;
		line = line.substr(b);
		if (line.empty() || line[0] == '#' || line.size() > 300) continue;
		out.push_back(line);
	}
	return out;
}

bool writeFileReplace(const std::string &path, const std::string &text)
{
	const std::string tmp = path + ".new";
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		if (!f) return false;
		f << text;
		if (!f) return false;
	}
	std::error_code ec;
	fs::rename(tmp, path, ec);
	return !ec;
}

/// Create a file that only this user can read, failing if it exists (plan 4).
bool createPrivateFile(const std::string &path, const std::string &text)
{
#ifdef _WIN32
	std::wstring w = fs::path(path).wstring();
	PSECURITY_DESCRIPTOR sd = NULL;
	// owner: full access; nobody else; not inherited
	if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;OW)", SDDL_REVISION_1, &sd, NULL)) return false;
	SECURITY_ATTRIBUTES sa = {sizeof(sa), sd, FALSE};
	HANDLE h = CreateFileW(w.c_str(), GENERIC_WRITE, 0, &sa, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
	LocalFree(sd);
	if (h == INVALID_HANDLE_VALUE) return false;
	DWORD done = 0;
	const bool ok = WriteFile(h, text.data(), (DWORD)text.size(), &done, NULL) && done == text.size();
	CloseHandle(h);
	return ok;
#else
	const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
	if (fd < 0) return false;
	size_t off = 0;
	while (off < text.size()) {
		const ssize_t n = write(fd, text.data() + off, text.size() - off);
		if (n <= 0) { close(fd); return false; }
		off += (size_t)n;
	}
	fsync(fd);
	close(fd);
	return true;
#endif
}

struct Identity {
	uint8_t secret[32] = {};	// secp256k1: the identity (signatures, Nostr)
	uint8_t pub[32] = {};
	uint8_t xSecret[32] = {};	// X25519: the handshake key, certified by the identity in signed events
	uint8_t xPub[32] = {};
	std::string keyHex, xHex, fingerprint;
	bool loaded = false;
};
Identity g_id;	// loaded on the main thread at GO ONLINE, read-only afterwards

std::string fingerprintOf(const std::string &keyHex)
{
	// 64 bits of the key, as 16 hex digits in 4 groups (plan 4)
	uint8_t raw[32], h[32];
	if (!Crypto::fromHex(keyHex, raw, 32)) return "?";
	Crypto::sha256(raw, 32, h);
	std::string x = Crypto::toHex(h, 8);
	for (char &c : x) c = (char)toupper((unsigned char)c);
	return x.substr(0, 4) + " " + x.substr(4, 4) + " " + x.substr(8, 4) + " " + x.substr(12, 4);
}

bool loadIdentity(std::string &error)
{
	const std::string path = onlineDir() + "/identity.key";
	std::string secpHex, xHex;
	for (const std::string &l : readLines(path, 10)) {
		if (l.rfind("secp256k1=", 0) == 0) secpHex = l.substr(10);
		if (l.rfind("x25519=", 0) == 0) xHex = l.substr(7);
	}
	if (secpHex.empty() && xHex.empty()) {
		std::error_code ec;
		if (fs::exists(path, ec)) { error = "user/online/identity.key is damaged; move it away to make a new identity."; return false; }
		uint8_t s[32], p[32], xs[32], xp[32];
		if (!Crypto::secpGenerate(s, p) || !Crypto::x25519Generate(xs, xp)) { error = "The system's random number generator failed."; return false; }
		const std::string text = "# Your online identity. Keep it private; never share this file.\nsecp256k1=" +
			Crypto::toHex(s, 32) + "\nx25519=" + Crypto::toHex(xs, 32) + "\n";
		Crypto::wipe(s, 32); Crypto::wipe(xs, 32);
		if (!createPrivateFile(path, text)) { error = "Could not create user/online/identity.key."; return false; }
		return loadIdentity(error);
	}
	if (!Crypto::fromHex(secpHex, g_id.secret, 32) || !Crypto::secpPublic(g_id.secret, g_id.pub) ||
		!Crypto::fromHex(xHex, g_id.xSecret, 32)) {
		error = "user/online/identity.key is damaged; move it away to make a new identity.";
		return false;
	}
	Crypto::x25519Public(g_id.xSecret, g_id.xPub);
	g_id.keyHex = Crypto::toHex(g_id.pub, 32);
	g_id.xHex = Crypto::toHex(g_id.xPub, 32);
	g_id.fingerprint = fingerprintOf(g_id.keyHex);
	g_id.loaded = true;
	return true;
}

// known players: "key name" lines; blocked keys: one key per line
std::map<std::string, std::string> g_known;	// key -> name (online thread)
std::set<std::string> g_blocked;

void loadKnown()
{
	g_known.clear(); g_blocked.clear();
	for (const std::string &l : readLines(onlineDir() + "/known.txt", 5000)) {
		const size_t sp = l.find(' ');
		const std::string key = l.substr(0, sp);
		uint8_t raw[32];
		if (key.size() == 64 && Crypto::fromHex(key, raw, 32)) g_known[key] = sanitize(sp == std::string::npos ? "" : l.substr(sp + 1), NAME_LEN);
	}
	for (const std::string &l : readLines(onlineDir() + "/blocked.txt", 5000)) {
		uint8_t raw[32];
		if (l.size() >= 64 && Crypto::fromHex(l.substr(0, 64), raw, 32)) g_blocked.insert(l.substr(0, 64));
	}
}

void rememberKnown(const std::string &key, const std::string &name)
{
	if (key == g_id.keyHex || g_known.count(key)) return;
	g_known[key] = name;
	std::string text = "# Players you have played with: their key and name (plan 4: a known name with another key shows NEW KEY).\n";
	for (auto &kv : g_known) text += kv.first + " " + kv.second + "\n";
	writeFileReplace(onlineDir() + "/known.txt", text);
}

/// A known name with a different key (an impersonator, or a player with a new identity).
bool isNewKey(const std::string &key, const std::string &name)
{
	if (g_known.count(key)) return false;
	for (auto &kv : g_known) if (kv.second == name && !name.empty()) return true;
	return false;
}

std::vector<std::string> relayList()
{
	const std::string path = onlineDir() + "/relays.txt";
	std::error_code ec;
	if (!fs::exists(path, ec)) {
		std::string text = "# Nostr relays used to find players and games (wss:// only, at most 5 are used).\n";
		for (const char *r : DEFAULT_RELAYS) text += std::string(r) + "\n";
		writeFileReplace(path, text);
	}
	std::vector<std::string> out;
	for (const std::string &l : readLines(path, 50))
		if (l.rfind("wss://", 0) == 0 && out.size() < 5) out.push_back(l);
	return out;
}

std::vector<std::string> stunList()
{
	const std::string path = onlineDir() + "/stun.txt";
	std::error_code ec;
	if (!fs::exists(path, ec)) {
		std::string text = "# STUN servers: asked for your public address when you go online and when you connect to a game.\n";
		for (const char *r : DEFAULT_STUN) text += std::string(r) + "\n";
		writeFileReplace(path, text);
	}
	std::vector<std::string> out;
	for (const std::string &l : readLines(path, 20)) if (out.size() < 2) out.push_back(l);
	return out;
}

// ================================================================ 2. version and content
std::string g_version;		// game/version.txt, or "DEV"
std::string g_contentHash;	// hex of SHA-512(build ID, version, content.big), first 32 bytes

bool computeContentHash(std::string &error)
{
	g_version = Update::installedVersion();
	if (g_version.empty()) g_version = "DEV";
	std::string data = std::string(PORT_BUILD_ID) + "\n" + g_version + "\n";
	const std::string path = Embedded::active() ? Embedded::contentPath() : Platform::ExecutableDir() + "/content.big";
	std::ifstream f(path, std::ios::binary);
	if (!f) { error = "The game's content (content.big) is missing."; return false; }
	std::ostringstream ss;
	ss << f.rdbuf();
	data += ss.str();
	unsigned char h[64];
	Update::sha512(data.data(), data.size(), h);
	g_contentHash = Crypto::toHex(h, 32);
	return true;
}

// ================================================================ binary helpers (lobby protocol)
struct W {
	std::vector<uint8_t> v;
	void u8(uint32_t x) { v.push_back((uint8_t)x); }
	void u16(uint32_t x) { u8(x); u8(x >> 8); }
	void u32(uint32_t x) { u16(x); u16(x >> 16); }
	void bytes(const void *p, size_t n) { v.insert(v.end(), (const uint8_t *)p, (const uint8_t *)p + n); }
	void str(const std::string &s) { const size_t n = std::min<size_t>(s.size(), 255); u8((uint32_t)n); bytes(s.data(), n); }
};
struct R {
	const uint8_t *p; size_t n; size_t pos = 0; bool ok = true;
	R(const std::vector<uint8_t> &d) : p(d.data()), n(d.size()) {}
	bool need(size_t k) { if (!ok || n - pos < k) { ok = false; return false; } return true; }
	uint32_t u8() { if (!need(1)) return 0; return p[pos++]; }
	uint32_t u16() { uint32_t a = u8(); return a | (u8() << 8); }
	uint32_t u32() { uint32_t a = u16(); return a | (u16() << 16); }
	bool bytes(void *out, size_t k) { if (!need(k)) return false; memcpy(out, p + pos, k); pos += k; return true; }
	std::string str(size_t max) { const size_t k = u8(); if (k > max || !need(k)) { ok = false; return ""; } std::string s((const char *)p + pos, k); pos += k; return s; }
	bool end() const { return ok && pos == n; }
};

void writeSetup(W &w, const Setup &s)
{
	w.u8(s.map); w.u32(s.randomSeed); w.u16(s.randomSize); w.bytes(s.mapHash, 32); w.str(s.mapName);
	w.u8(s.cash); w.u8(s.speed); w.u8(s.superweapons); w.u8(s.maxObservers);
	for (const SetupSlot &sl : s.slots) {
		w.u8(sl.kind); w.u8(sl.army); w.u8((uint8_t)sl.color); w.u8(sl.team); w.u8(sl.start);
		w.str(sl.name);
		uint8_t k[32] = {};
		if (sl.kind == KIND_PLAYER) Crypto::fromHex(sl.key, k, 32);
		w.bytes(k, 32);
	}
	w.u8((uint32_t)s.observers.size());
	for (auto &o : s.observers) {
		w.str(o.first);
		uint8_t k[32] = {};
		Crypto::fromHex(o.second, k, 32);
		w.bytes(k, 32);
	}
}

bool readSetup(R &r, Setup &s)
{
	s = Setup();
	s.map = (uint8_t)r.u8(); s.randomSeed = r.u32(); s.randomSize = (uint16_t)r.u16(); r.bytes(s.mapHash, 32);
	s.mapName = sanitize(r.str(64), 32);
	s.cash = (uint8_t)r.u8(); s.speed = (uint8_t)r.u8(); s.superweapons = (uint8_t)r.u8(); s.maxObservers = (uint8_t)r.u8();
	if (!r.ok || (s.map > 9 && s.map != RANDOM_MAP) || (s.map == RANDOM_MAP && (s.randomSize < 1200 || s.randomSize > 20000)) || s.cash > 3 || s.speed > 4 || s.superweapons > 1 || s.maxObservers > MAX_OBSERVERS) return false;
	std::set<std::string> keys;
	for (SetupSlot &sl : s.slots) {
		sl.kind = (uint8_t)r.u8(); sl.army = (uint8_t)r.u8(); sl.color = (int8_t)(uint8_t)r.u8();
		sl.team = (uint8_t)r.u8(); sl.start = (uint8_t)r.u8();
		const std::string name = r.str(64);
		uint8_t k[32];
		r.bytes(k, 32);
		if (!r.ok || sl.kind > KIND_HARD || sl.army > 3 || sl.color < -1 || sl.color > 7 || sl.team > 8 || sl.start > 8) return false;
		if (sl.kind == KIND_PLAYER) {
			sl.name = sanitize(name, NAME_LEN);
			sl.key = Crypto::toHex(k, 32);
			if (!keys.insert(sl.key).second) return false;	// (one slot per player)
		}
	}
	const uint32_t nObs = r.u8();
	if (nObs > MAX_OBSERVERS) return false;
	for (uint32_t i = 0; i < nObs; ++i) {
		const std::string name = sanitize(r.str(64), NAME_LEN);
		uint8_t k[32];
		r.bytes(k, 32);
		s.observers.push_back({name, Crypto::toHex(k, 32)});
		if (!keys.insert(s.observers.back().second).second) return false;
	}
	return r.ok;
}

std::vector<uint8_t> setupBytes(const Setup &s) { W w; writeSetup(w, s); return w.v; }

/// What every player signs at the start (plan 6.2): the match ID, the seed and the setup, which
/// holds the slot -> key table. (Without the watchers: they don't play, and Service Record's
/// statements carry this setup.)
void startHashOf(const uint8_t matchId[32], uint32_t seed, const Setup &setup, uint8_t out[32])
{
	std::vector<uint8_t> b;
	static const char TAG[] = "generals-terminal/start/1";
	b.insert(b.end(), TAG, TAG + sizeof(TAG));
	b.insert(b.end(), matchId, matchId + 32);
	for (int i = 0; i < 4; ++i) b.push_back((uint8_t)(seed >> (8 * i)));
	Setup s = setup;
	s.observers.clear();
	const std::vector<uint8_t> sb = setupBytes(s);
	b.insert(b.end(), sb.begin(), sb.end());
	Crypto::sha256(b.data(), b.size(), out);
}

// ================================================================ Service Record (servicerecord.h)
// A statement (KIND_RECORD) holds: "m" the match ID, "sd" the seed, "s" the setup (hex, no
// watchers), "g" every player's signature of the start by slot (hex, "" for the others), "r" how it
// ended for its author, "l" the slots the author saw leave while still in the match.

/// The content of our statement about the match that started with `ms`.
std::string recordContent(const MatchStart &ms, ServiceRecord::Status status, const std::vector<int> &leftAlive)
{
	Setup s = ms.setup;
	s.observers.clear();
	const std::vector<uint8_t> sb = setupBytes(s);
	Json c = Json::obj();
	c.set("m", Json::str(Crypto::toHex(ms.matchId, 32)));
	c.set("sd", Json::num((int64_t)ms.seed));
	c.set("s", Json::str(Crypto::toHex(sb.data(), sb.size())));
	Json g = Json::arr();
	for (int i = 0; i < 8; ++i) g.add(Json::str(ms.startSigs[i]));
	c.set("g", g);
	c.set("r", Json::str(ServiceRecord::statusWord(status)));
	Json l = Json::arr();
	for (int slot : leftAlive) if (slot >= 0 && slot < 8) l.add(Json::num(slot));
	c.set("l", l);
	return c.dump();
}

/// A statement from a relay or the file: everything checked (the start signed by every player in
/// it, the author one of them); false if anything is wrong.
bool readRecord(const NostrEvent &ev, ServiceRecord::Statement &out)
{
	if (ev.kind != KIND_RECORD) return false;
	Json c;
	if (!Json::parse(ev.content, c, 2100) || c.type != Json::OBJECT) return false;
	const Json *m = c.get("m"), *sd = c.get("sd"), *sh = c.get("s"), *g = c.get("g"), *r = c.get("r"), *l = c.get("l");
	if (!m || m->type != Json::STRING || !sd || sd->type != Json::INT || !sh || sh->type != Json::STRING ||
		!g || g->type != Json::ARRAY || g->a.size() != 8 || !r || r->type != Json::STRING || !l || l->type != Json::ARRAY || l->a.size() > 8)
		return false;
	uint8_t matchId[32];
	if (m->s.size() != 64 || !Crypto::fromHex(m->s, matchId, 32) || sd->i < 0 || sd->i > 0xffffffffLL) return false;
	if (sh->s.empty() || sh->s.size() % 2 || sh->s.size() > 2048) return false;
	std::vector<uint8_t> bytes(sh->s.size() / 2);
	if (!Crypto::fromHex(sh->s, bytes.data(), bytes.size())) return false;
	Setup setup;
	R rd(bytes);
	if (!readSetup(rd, setup) || !rd.end() || !setup.observers.empty()) return false;
	uint8_t h[32];
	startHashOf(matchId, (uint32_t)sd->i, setup, h);
	out = ServiceRecord::Statement();
	bool authorPlays = false;
	for (int i = 0; i < 8; ++i) {
		const SetupSlot &sl = setup.slots[i];
		ServiceRecord::Statement::Slot &o = out.slots[i];
		o.used = sl.kind != KIND_OPEN && sl.kind != KIND_CLOSED;
		o.human = sl.kind == KIND_PLAYER;
		o.team = sl.team;
		if (!o.human) continue;
		o.key = sl.key;
		// every player signed this start
		const Json &sig = g->a[(size_t)i];
		uint8_t pk[32], sg[64];
		if (sig.type != Json::STRING || sig.s.size() != 128 || !Crypto::fromHex(sig.s, sg, 64) || !Crypto::fromHex(sl.key, pk, 32) || !Crypto::schnorrVerify(pk, h, sg)) return false;
		if (sl.key == ev.pubkey) authorPlays = true;
	}
	if (!authorPlays) return false;
	out.status = ServiceRecord::statusFrom(r->s);
	if (out.status == ServiceRecord::ST_NONE) return false;
	for (const Json &x : l->a) {
		if (x.type != Json::INT || x.i < 0 || x.i > 7 || !out.slots[x.i].human) return false;
		out.leftAlive.push_back((int)x.i);
	}
	out.eventId = ev.id;
	out.matchId = m->s;
	out.author = ev.pubkey;
	out.createdAt = ev.created_at;
	return true;
}

std::string recordsFile() { return onlineDir() + "/records.txt"; }

// ================================================================ 3. the online thread
// lobby messages over the transport (plan 6, 8.1)
enum Msg : uint8_t {
	M_HELLO = 1,	// joiner -> host: u8 role (0 player, 1 observer), str name
	M_WELCOME,		// host -> joiner: u8 slot (255 observer)
	M_SETUP,		// host -> all: the setup
	M_CHOICES,		// joiner -> host: u8 army, i8 color, u8 team, u8 start
	M_CHAT,			// any -> host -> all: 32 author key, u32 counter, str text, 64 signature
	M_BYE,			// any: str reason
	M_START,		// host -> all: 32 match ID, u32 seed, setup (randoms resolved)
	M_SIG,			// player -> host -> all: u8 slot, 64 signature of the start
	M_GO,			// host -> all: everyone signed
	M_CMDS,			// match: u8 destination slot, u16 count, commands (p2pwire)
	M_OBSERVE,		// host -> observer: u16 count, commands, delayed (plan 9)
	M_FRAME,		// host -> observer: u32 frame: every command up to this frame has been sent
	M_END,			// host -> all: the match is over (str reason)
	M_LEFT			// host -> all: u8 slot: that player left the match (the host destroys their side)
};

struct Peer {
	int tid = 0;				// transport connection
	std::string key, name;
	uint8_t xKey[32] = {};
	bool observer = false;
	bool open = false, helloed = false;
	int slot = -1;
	uint8_t psk[32] = {};
	uint64_t createdMs = 0;
	bool punched = false;
	std::vector<Addr> candidates;
};

struct PendingRequest {
	Request r;
	std::string xKeyHex;
	uint64_t atMs = 0;
};

struct Action { std::function<void()> fn; };

struct GameCard {
	GameEntry e;
	std::string xKeyHex;
	uint64_t seenMs = 0;
	int64_t createdAt = 0;
	bool known = false;
};
struct PlayerSeen {
	PlayerEntry e;
	int64_t createdAt = 0;	// (its latest presence)
	uint64_t seenMs = 0;
	bool knownKey = false;
};

// ================================================================ router helpers (plan 14.2, 14.3)
// STUN on the game's IPv4 socket, and the host's port mapping (asked for, never automatic).
class NatHelper {
public:
	NatHelper(UdpSocket *sock4, const std::vector<std::string> &stun, const std::string &recordFile)
		: m_sock4(sock4), m_stunNames(stun), m_recordFile(recordFile) {}
	~NatHelper() { removeMappings(); }

	void startStun()
	{
		if (!m_sock4 || m_stun) return;
		const std::vector<Addr> servers = resolveServers(m_stunNames, 4, 1500);
		m_stun.reset(new StunClient(*m_sock4));
		if (!m_stun->start(servers, nowMs())) m_stun.reset();
	}
	void handleStun(const Addr &from, const uint8_t *d, size_t n) { if (m_stun) m_stun->handle(from, d, n); }
	void update()
	{
		const uint64_t now = nowMs();
		if (m_stun) m_stun->poll(now);
		if (m_mapper) m_mapper->poll(now);
	}
	/// Public IPv4 candidates: the mapped port first (it always works), then what STUN saw.
	std::vector<Addr> publicV4() const
	{
		std::vector<Addr> out;
		if (m_mapper && m_mapper->state() == PortMapper::MAPPED) out.push_back(m_mapper->external());
		Addr a;
		if (m_stun && m_stun->mapped(a) && (out.empty() || !(out[0] == a))) out.push_back(a);
		return out;
	}
	bool stunDone() const { return !m_stun || m_stun->done(); }
	bool symmetric() const { return m_stun && m_stun->symmetric(); }

	bool startMapping()
	{
		if (!m_sock4) return false;
		if (m_mapper && m_mapper->state() != PortMapper::IDLE) return true;
		PortMapper::Config cfg;
		cfg.internalPort = m_sock4->localAddr().port;
		cfg.recordFile = m_recordFile;
		m_mapper.reset(new PortMapper(cfg));
		m_mapper->start(nowMs());
		return true;
	}
	PortMapper::State mappingState() const { return m_mapper ? m_mapper->state() : PortMapper::IDLE; }
	std::string mappingDetail() const { return m_mapper ? m_mapper->detail() : std::string(); }
	void allowPermanent() { if (m_mapper && m_mapper->state() == PortMapper::ASK_PERMANENT) m_mapper->allowPermanent(nowMs()); }
	void removeMappings() { if (m_mapper) { m_mapper->close(); m_mapper.reset(); } }

private:
	UdpSocket *m_sock4;
	std::vector<std::string> m_stunNames;
	std::string m_recordFile;
	std::unique_ptr<StunClient> m_stun;
	std::unique_ptr<PortMapper> m_mapper;
};

class Engine;
Engine *g_engine = nullptr;	// the running online thread's state
std::mutex g_engineMutex;	// guards g_engine and the snapshot

class Engine {
public:
	// ---- shared with the main thread (under m_lock)
	std::mutex m_lock;
	std::deque<Action> m_actions;
	Snapshot m_snap;
	bool m_snapDirty = true;
	// match queues
	std::deque<std::pair<int, WireCmd>> m_out;
	std::deque<WireCmd> m_in;
	std::string m_problem;
	std::deque<std::pair<int, std::string>> m_departed;	// (under m_lock) players who left the match: slot, name; for the main thread
	bool m_haveStart = false;
	MatchStart m_start;

	std::atomic<bool> m_stop{false};
	std::thread m_thread;

	// ---- online thread only
	std::string m_name;
	State m_state = CONNECTING;
	std::string m_message;
	std::unique_ptr<NostrRelays> m_relays;
	std::unique_ptr<UdpSocket> m_sock4, m_sock6;
	std::unique_ptr<Transport> m_transport;
	std::map<std::string, PlayerSeen> m_players;	// by key
	std::map<std::string, GameCard> m_games;		// by game ID
	uint64_t m_lastPresence = 0, m_lastCard = 0;
	std::string m_lastPresenceStatus;

	// background signing (proof of work can take a second or two; plan 13.8)
	struct SignJob { std::function<bool(NostrEvent &)> make; };
	std::mutex m_signLock;
	std::condition_variable m_signCv;
	std::deque<SignJob> m_signJobs;
	std::deque<NostrEvent> m_signed;
	std::thread m_signer;

	// hosting
	bool m_hosting = false, m_private = false, m_autoAccept = false;
	std::string m_gameId;
	uint8_t m_codeSecret[16] = {};
	std::string m_codeHashHex;
	std::string m_codeText;		// hosting a private game: its join code
	std::string m_publicIp;		// as a STUN server saw it ("unknown" if none answered; empty: still asking)
	Setup m_setup;
	std::map<int, Peer> m_peers;	// by transport ID
	std::map<int, PendingRequest> m_requests;
	std::map<std::string, uint64_t> m_requestTimes;	// joiner key ":join" / ":watch" -> last request time (each kind once in 30 s)
	int m_nextRequest = 1;
	bool m_askMapping = false, m_askPermanent = false;
	// players who could not reach us, waiting for the router question (plan 14.3)
	struct Unreachable { std::string key, name, xKeyHex; bool watch = false; };
	std::vector<Unreachable> m_unreachable;
	int m_lastMapState = 0;
	bool m_mappingDeclined = false;	// (asked once per hosted game)

	// joining
	bool m_joining = false, m_watch = false;
	std::string m_joinGameId, m_joinHostKey, m_joinHostX;
	std::string m_joinCodeHash;	// private game: H(secret)
	uint8_t m_joinSecret[16] = {};
	uint64_t m_joinSentMs = 0;
	std::map<std::string, uint64_t> m_askedAt;	// host key ":join" / ":watch" -> our last such request to it (a host hears one of each in 30 s: plan 13.5)
	int m_hostTid = 0;
	uint8_t m_joinPsk[32] = {};
	bool m_joined = false;
	int m_mySlot = -1;

	// chat
	std::vector<std::string> m_chat;
	uint32_t m_chatCounter = 0;
	std::map<std::string, uint32_t> m_chatSeen;	// author -> last counter

	// match
	bool m_inMatch = false, m_starting = false;
	int64_t m_matchStartedAt = 0;	// (unix time: in the game card, for the lobby's timer)
	bool m_userIdle = false;	// no key pressed for 3 minutes (the UI says): "idle" in the presence
	uint8_t m_matchId[32] = {};
	uint32_t m_seed = 0;
	Setup m_matchSetup;
	std::vector<uint8_t> m_startHash;	// what every player signs
	std::map<int, std::vector<uint8_t>> m_startSigs;	// slot -> signature
	struct SeqWindow {
		uint64_t top = 0;
		std::vector<uint64_t> bits = std::vector<uint64_t>(64, 0);	// 4096 sequence numbers below top
		bool fresh(uint64_t seq)
		{
			if (seq == 0) return false;
			if (seq > top) {
				const uint64_t shift = seq - top;
				if (shift >= 4096) std::fill(bits.begin(), bits.end(), 0);
				else for (uint64_t k = top + 1; k <= seq; ++k) bits[(k % 4096) / 64] &= ~(1ull << (k % 64));
				top = seq;
			} else if (top - seq >= 4096) return false;
			uint64_t &w = bits[(seq % 4096) / 64];
			const uint64_t b = 1ull << (seq % 64);
			if (w & b) return false;
			w |= b;
			return true;
		}
	};
	SeqWindow m_seen[8];
	std::map<std::pair<int, uint32_t>, int> m_perFrame;	// (slot, frame) -> game commands
	// observers (host): every verified command, by frame
	struct ObsEntry { uint32_t frame = 0; uint8_t slot = 0; uint64_t seq = 0; std::vector<uint8_t> bytes; };
	std::deque<ObsEntry> m_obsLog;	// (encoded: a command is ~30 bytes, the struct ~3 KB)
	void logForObservers(const WireCmd &c)
	{
		if (m_obsLogBytes >= OBSERVER_STORE_MAX) return;
		ObsEntry e;
		e.frame = c.frame; e.slot = c.slot; e.seq = c.seq;
		encode(c, e.bytes);
		m_obsLogBytes += e.bytes.size() + 64;
		m_obsLog.push_back(std::move(e));
	}
	size_t m_obsLogBytes = 0;
	struct ObsCursor { size_t next = 0; uint32_t sealedSent = 0; };
	std::map<int, ObsCursor> m_obsSent;	// observer tid -> how far it has been sent the log
	uint32_t m_hostFrame = 0;

	// Service Record (servicerecord.h)
	std::map<std::string, NostrEvent> m_records;			// the statements, checked, by event ID
	std::vector<ServiceRecord::Statement> m_statements;	// (the same, read)
	bool m_recordsChanged = false;
	uint64_t m_lastCount = 0;
	std::shared_ptr<const std::map<std::string, ServiceRecord::Record>> m_service;	// the latest counting (set under m_lock)
	std::deque<std::string> m_recordOut;	// (under m_lock) our statements' content, to sign and send
	bool m_reported = false;				// (under m_lock) this match's statement is made
	std::deque<std::string> m_republish;	// our own statements (event IDs), sent again once this session
	uint64_t m_lastRepublish = 0;
	void loadRecords();
	bool addRecord(const NostrEvent &ev, bool save);
	void sendRecords();
	void countRecords();
	int eloOf(const std::string &key) const
	{
		if (!m_service) return 1000;
		auto it = m_service->find(key);
		return it == m_service->end() ? 1000 : ServiceRecord::shown(it->second.elo);
	}

	// connecting
	std::unique_ptr<NatHelper> m_nat;

	explicit Engine(const std::string &name) : m_name(name) {}

	void run();
	void post(std::function<void()> fn) { std::lock_guard<std::mutex> g(m_lock); m_actions.push_back({std::move(fn)}); }
	void publishSnapshot();
	void say(const std::string &text) { m_message = text; m_snapDirty = true; trace("say: " + text); }
	/// PORT_ONLINE_TRACE=1: the connection steps on stderr (for tests; off otherwise)
	static void trace(const std::string &t) { static const bool on = getenv("PORT_ONLINE_TRACE") != NULL; if (on) fprintf(stderr, "[online] %llu %s\n", (unsigned long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count() % 1000000, t.c_str()); }

	// nostr
	void startRelays();
	void onEvent(const NostrEvent &ev);
	void onPresence(const NostrEvent &ev);
	void onCard(const NostrEvent &ev, bool privateCard);
	void onWrap(const NostrEvent &ev);
	bool privateTagOk(const NostrEvent &ev);
	std::set<std::string> m_privateNonces;
	void onRumor(const std::string &fromKey, const std::string &content);
	void sendRumor(const std::string &toKey, const Json &content);
	void queueSign(const NostrEvent &ev, int pow);
	void queueJob(std::function<bool(NostrEvent &)> make);
	void timers();
	void publishPresence();
	void publishCard();
	void deleteCard();
	std::map<std::string, int64_t> m_deleted;	// game ID -> the newest deletion seen
	std::map<std::string, int64_t> m_wentOffline;	// player key -> when they last said they went offline
	std::string statusWord() const;
	Json cardContent() const;

	// connecting
	bool openTransport();
	std::vector<Addr> localCandidates(bool v6only);

	// hosting
	void doHost(const Setup &s, bool priv);
	void doAccept(int reqId);
	void doDecline(int reqId);
	void onPeerConnected(Peer &p);
	void onPeerMessage(Peer &p, const std::vector<uint8_t> &data);
	void dropPeer(int tid, const std::string &reason);
	void peerUnreachable(const Peer &p);
	void answerMapping(bool yes);
	void answerPermanent(bool yes);
	void mappingProgress();
	void stunProgress();
	bool m_stunReported = false;
	// joining, two ways to meet the host (see retryJoinerFirst): first the host sends first; then,
	// from a new socket, we do
	bool m_triedSecondWay = false, m_retryPending = false;
	std::vector<Addr> m_joinHostAddrs;
	std::map<std::string, NostrEvent> m_privateCards;	// d tag -> the latest private card seen (the relays send each event once: a second try with the code finds it here)
	void retryJoinerFirst();
	void acceptAgain(const Unreachable &u);
	void refuseUnreachable(const std::string &why);
	void broadcastSetup();
	void sendTo(int tid, const W &w);
	int freeSlot() const;
	void leaveGame(const std::string &reason);

	// joining
	void doJoin(const std::string &gameId, bool watch);
	void doJoinCode(const std::string &code, bool watch);
	void sendJoinRequest();
	void onHostMessage(const std::vector<uint8_t> &data);

	// match
	void doStart(const Setup &resolved);
	void startHash();
	bool verifyStartSig(int slot, const uint8_t sig[64]);
	void maybeGo();
	void onCmds(int fromTid, R &r, bool fromHost);
	void flushOut();
	void feedObservers();
	void endMatch(const std::string &reason);
	bool slotKey(int slot, uint8_t out[32]) const;
};

// ---------------------------------------------------------------- the snapshot
void Engine::publishSnapshot()
{
	Snapshot s;
	s.state = m_state;
	s.message = m_message;
	if (m_relays) {
		s.relaysConnected = m_relays->connectedCount();
		const std::vector<NostrRelays::Status> st = m_relays->status();
		s.relaysTotal = (int)st.size();
		for (const NostrRelays::Status &r : st)
			if (!r.connected) { std::string h = r.url; if (h.compare(0, 6, "wss://") == 0) h = h.substr(6); s.relaysDown.push_back(h.substr(0, h.find('/'))); }
		const int64_t skew = m_relays->clockSkew();
		if (skew > 300 || skew < -300) s.clockSkewMinutes = (int)(skew / 60);
	}
	s.publicIp = m_publicIp;
	s.myKey = g_id.keyHex;
	s.myFingerprint = g_id.fingerprint;
	s.myElo = eloOf(g_id.keyHex);
	for (auto &kv : m_players) { s.players.push_back(kv.second.e); s.players.back().elo = eloOf(kv.first); }
	std::sort(s.players.begin(), s.players.end(), [](const PlayerEntry &a, const PlayerEntry &b) { return a.name < b.name; });
	{
		// newest first (games being set up before matches already running)
		std::vector<const GameCard *> cards;
		for (auto &kv : m_games) cards.push_back(&kv.second);
		std::sort(cards.begin(), cards.end(), [](const GameCard *a, const GameCard *b) {
			if (a->e.inMatch != b->e.inMatch) return !a->e.inMatch;
			if (a->createdAt != b->createdAt) return a->createdAt > b->createdAt;
			return a->e.id < b->e.id; });
		for (const GameCard *c : cards) s.games.push_back(c->e);
	}
	s.amHost = m_hosting;
	s.privateGame = m_private;
	s.autoAccept = m_autoAccept;
	if (m_private && m_hosting) s.joinCode = m_codeText;
	for (auto &kv : m_requests) s.requests.push_back(kv.second.r);
	s.setup = m_inMatch || m_starting ? m_matchSetup : m_setup;
	s.watchers = (int)m_setup.observers.size();	// (now: the match's setup keeps who watched at its start)
	s.mySlot = m_hosting ? 0 : m_mySlot;
	s.observer = m_watch && !m_hosting;
	s.chat = m_chat;
	s.askPortMapping = m_askMapping;
	s.askPermanentMapping = m_askPermanent;
	std::lock_guard<std::mutex> g(m_lock);
	s.version = m_snap.version + 1;
	m_snap = std::move(s);
	m_snapDirty = false;
}

// ---------------------------------------------------------------- the thread
void Engine::run()
{
	loadKnown();
	loadRecords();
	m_signer = std::thread([this] {
		for (;;) {
			SignJob job;
			{
				std::unique_lock<std::mutex> g(m_signLock);
				m_signCv.wait(g, [this] { return m_stop || !m_signJobs.empty(); });
				if (m_stop) return;
				job = std::move(m_signJobs.front());
				m_signJobs.pop_front();
			}
			NostrEvent ev;
			if (job.make(ev)) {
				std::lock_guard<std::mutex> g(m_signLock);
				m_signed.push_back(std::move(ev));
			}
		}
	});
	{
		// a permanent router mapping left behind by a crash (plan 14.3): delete it now
		const std::string rec = onlineDir() + "/mappings.txt";
		std::error_code ec;
		if (fs::exists(rec, ec) && fs::file_size(rec, ec) > 0) PortMapper::deleteRecorded(rec, Addr());
	}
	startRelays();
	if (m_state != FAILED) m_state = CONNECTING;	// (online once a relay answers: timers())
	// your public address, for the screen's frame: asked of a STUN server once, on a socket of
	// its own (nothing else is sent on it)
	std::unique_ptr<UdpSocket> ipSock = openUdp(Addr::v4(0, 0, 0, 0, 0));
	std::unique_ptr<StunClient> ipStun;
	if (ipSock) {
		ipStun.reset(new StunClient(*ipSock));
		if (!ipStun->start(resolveServers(stunList(), 4, 1500), nowMs())) ipStun.reset();
	}
	if (!ipStun) { m_publicIp = "unknown"; m_snapDirty = true; }
	while (!m_stop) {
		// the UI's requests
		std::deque<Action> actions;
		{
			std::lock_guard<std::mutex> g(m_lock);
			actions.swap(m_actions);
		}
		for (Action &a : actions) a.fn();
		// Service Record: our statements out, the scores counted again when statements came
		sendRecords();
		countRecords();
		// events signed in the background
		std::deque<NostrEvent> done;
		{
			std::lock_guard<std::mutex> g(m_signLock);
			done.swap(m_signed);
		}
		for (NostrEvent &ev : done) if (m_relays) m_relays->publish(ev);
		// relays
		if (m_relays) {
			m_relays->update();
			NostrRelays::Received rec;
			int n = 0;
			while (n++ < 2000 && m_relays->poll(rec)) onEvent(rec.ev);	// (Service Record: the relays send their stored statements at once)
		}
		// the transport
		if (m_transport) {
			flushOut();
			m_transport->update(m_inMatch ? 1 : 5);
			Transport::Event ev;
			while (m_transport->poll(ev)) {
				if (ev.type != Transport::Event::MESSAGE) trace(std::string(ev.type == Transport::Event::CONNECTED ? "connected " + ev.addr.str() : "closed reason " + std::to_string((int)ev.reason)) + " tid " + std::to_string(ev.id));
				if (ev.type == Transport::Event::CONNECTED) {
					if (ev.id == m_hostTid && m_joining) {
						W w; w.u8(M_HELLO); w.u8(m_watch ? 1 : 0); w.str(m_name);
						sendTo(ev.id, w);
						say("Connected to the host.");
					} else if (m_peers.count(ev.id)) {
						m_peers[ev.id].open = true;
						onPeerConnected(m_peers[ev.id]);
					}
				} else if (ev.type == Transport::Event::MESSAGE) {
					if (ev.id == m_hostTid && (m_joining || m_joined)) onHostMessage(ev.data);
					else if (m_peers.count(ev.id)) onPeerMessage(m_peers[ev.id], ev.data);
				} else if (ev.type == Transport::Event::CLOSED) {
					if (ev.id == m_hostTid && m_joining && !m_joined && ev.reason == Transport::REASON_CONNECT_FAILED && !m_triedSecondWay) {
						m_triedSecondWay = true;
						m_retryPending = true;	// (after this loop: the transport is replaced)
						m_hostTid = 0;
						break;
					} else if (ev.id == m_hostTid && m_joining && !m_joined && ev.reason == Transport::REASON_CONNECT_FAILED) {
						// the host may open a port on its router (plan 14.3): wait for a new accept
						m_hostTid = 0;
						m_joinSentMs = nowMs();
						say("Can't connect directly: waiting for the host...");
					} else if (ev.id == m_hostTid && (m_joining || m_joined)) {
						const std::string why = ev.reason == Transport::REASON_CONNECT_FAILED ?
							"Can't connect to this player from your network." : "The host left.";
						if (m_inMatch) endMatch("host left");
						else leaveGame(why);
					} else if (m_peers.count(ev.id)) {
						const Peer p = m_peers[ev.id];
						m_peers.erase(ev.id);
						if (!p.open && m_hosting && !m_inMatch && !m_starting &&
							(ev.reason == Transport::REASON_CONNECT_FAILED || ev.reason == Transport::REASON_TIMEOUT))
							peerUnreachable(p);
						else { m_peers[ev.id] = p; dropPeer(ev.id, ""); }
					}
				}
			}
			if (m_nat) { m_nat->update(); mappingProgress(); stunProgress(); }
			if (m_retryPending) { m_retryPending = false; retryJoinerFirst(); }
		} else
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		if (ipStun) {
			ipStun->poll(nowMs());
			uint8_t d[600];
			Addr from;
			for (int n; (n = ipSock->recvFrom(from, d, sizeof(d))) >= 0;) if (StunClient::isStun(d, (size_t)n)) ipStun->handle(from, d, (size_t)n);
			if (ipStun->done()) {
				Addr a;
				m_publicIp = ipStun->mapped(a) ? a.ipStr() : "unknown";
				ipStun.reset();
				ipSock.reset();
				m_snapDirty = true;
			}
		}
		timers();
		if (m_snapDirty) publishSnapshot();
	}
	// stop: take the game card down, tell the others we went (so they drop us from their lists at
	// once), close everything
	if (m_hosting) deleteCard();
	sendRecords();	// (a statement made just before: kept, and sent with the rest)
	if (m_relays && m_relays->connectedCount() > 0) {
		Json c = Json::obj();
		c.set("n", Json::str(m_name));
		c.set("s", Json::str("offline"));
		c.set("v", Json::str(g_version));
		NostrEvent ev;
		ev.kind = KIND_PRESENCE;
		ev.tags = {{"t", APP_TAG}};
		ev.content = c.dump();
		if (ev.sign(g_id.secret, POW_PRESENCE, 2000)) m_relays->publish(ev);
	}
	if (m_relays) {
		const uint64_t until = nowMs() + 800;	// (a moment for the deletion to go out)
		while (nowMs() < until) { m_relays->update(); std::this_thread::sleep_for(std::chrono::milliseconds(20)); }
		m_relays->closeAll();
	}
	if (m_transport) m_transport->closeAll();
	m_nat.reset();	// (removes router mappings)
	m_transport.reset();
	m_sock4.reset(); m_sock6.reset();
	m_relays.reset();
	{ std::lock_guard<std::mutex> g(m_signLock); m_signJobs.clear(); }
	m_signCv.notify_all();
	if (m_signer.joinable()) m_signer.join();
}


// ================================================================ 4. finding players and games (Nostr)
void Engine::startRelays()
{
	std::string ca;
	{
		std::ifstream f(Platform::ExecutableDir() + "/../../game/vendor/cacert/cacert.pem", std::ios::binary);
		std::ostringstream ss;
		if (f) { ss << f.rdbuf(); ca = ss.str(); }
	}
	if (ca.empty()) {
		std::ifstream f("vendor/cacert/cacert.pem", std::ios::binary);	// (the game runs in game/)
		std::ostringstream ss;
		if (f) { ss << f.rdbuf(); ca = ss.str(); }
	}
	if (ca.empty()) { m_state = FAILED; say("The certificate list (game/vendor/cacert/cacert.pem) is missing."); return; }
	m_relays.reset(new NostrRelays(ca, g_id.secret, APP_TAG));
	m_relays->allowKind(KIND_PRESENCE, POW_PRESENCE);
	m_relays->allowKind(KIND_CARD, POW_CARD);
	m_relays->allowKind(KIND_PRIVATE_CARD, POW_CARD);
	m_relays->allowKind(KIND_DELETE, 0);
	m_relays->allowKind(KIND_WRAP, POW_WRAP);
	m_relays->allowKind(KIND_RECORD, POW_RECORD, true);
	m_relays->setRelays(relayList());
	NostrFilter lobby;
	lobby.kinds = {KIND_PRESENCE, KIND_CARD, KIND_DELETE};
	lobby.tags["t"] = {APP_TAG};
	lobby.since = unixTime() - 600;
	m_relays->subscribe("lobby", lobby);
	NostrFilter mine;
	mine.kinds = {KIND_WRAP};
	mine.tags["p"] = {g_id.keyHex};
	mine.since = unixTime() - 600;
	m_relays->subscribe("mine", mine);
	NostrFilter records;	// Service Record: every statement the relays keep (any age)
	records.kinds = {KIND_RECORD};
	records.tags["t"] = {APP_TAG};
	records.limit = 5000;
	m_relays->subscribe("records", records);
}

void Engine::queueSign(const NostrEvent &ev, int pow)
{
	queueJob([ev, pow](NostrEvent &out) { out = ev; return out.sign(g_id.secret, pow, 20000); });
}

void Engine::queueJob(std::function<bool(NostrEvent &)> make)
{
	std::lock_guard<std::mutex> g(m_signLock);
	if (m_signJobs.size() > 16) return;	// (never pile up)
	m_signJobs.push_back({std::move(make)});
	m_signCv.notify_one();
}

std::string Engine::statusWord() const
{
	if (m_userIdle) return "idle";
	if (m_inMatch) return m_watch ? "watching" : "in a game";
	if (m_hosting) return m_private ? "in a game" : "hosting";
	if (m_joined || m_joining) return "in a game";
	return "online";
}

void Engine::publishPresence()
{
	m_lastPresence = nowMs();
	m_lastPresenceStatus = statusWord();
	trace("presence out " + m_lastPresenceStatus + " at " + std::to_string(unixTime()));
	Json c = Json::obj();
	c.set("n", Json::str(m_name));
	c.set("s", Json::str(m_lastPresenceStatus));
	c.set("v", Json::str(g_version));
	NostrEvent ev;
	ev.kind = KIND_PRESENCE;
	ev.tags = {{"t", APP_TAG}};
	ev.content = c.dump();
	queueSign(ev, POW_PRESENCE);
}

Json Engine::cardContent() const
{
	int players = 0, maxPlayers = 0;
	std::vector<Json> names;
	for (const SetupSlot &sl : m_setup.slots) {
		if (sl.kind == KIND_CLOSED) continue;
		++maxPlayers;
		if (sl.kind != KIND_OPEN) ++players;
		if (sl.kind == KIND_PLAYER) names.push_back(Json::str(sl.name));
	}
	Json c = Json::obj();
	c.set("n", Json::str(m_name));
	c.set("m", Json::str(m_setup.mapName));
	c.set("p", Json::num(players));
	c.set("mp", Json::num(maxPlayers));
	c.set("o", Json::num((int64_t)m_setup.observers.size()));
	c.set("mo", Json::num(m_setup.maxObservers));
	c.set("st", Json::str(m_inMatch ? "match" : "setup"));
	if (m_inMatch) c.set("t", Json::num(m_matchStartedAt));
	c.set("v", Json::str(g_version));
	c.set("h", Json::str(g_contentHash));
	c.set("gk", Json::str(g_id.xHex));
	Json arr = Json::arr();
	for (Json &n : names) arr.add(n);
	c.set("names", arr);
	return c;
}

void Engine::publishCard()
{
	m_lastCard = nowMs();
	NostrEvent ev;
	ev.created_at = 0;
	const std::string exp = std::to_string(unixTime() + CARD_LIFETIME_S);
	if (m_private) {
		// only the host's game key: no names, no map (plan 13.6)
		Json c = Json::obj();
		c.set("v", Json::str(g_version));
		c.set("h", Json::str(g_contentHash));
		c.set("gk", Json::str(g_id.xHex));
		c.set("g", Json::str(m_gameId));
		ev.kind = KIND_PRIVATE_CARD;
		ev.tags = {{"d", m_codeHashHex}, {"t", APP_TAG}, {"expiration", exp}};
		trace("private card out d=" + m_codeHashHex.substr(0, 12));
		ev.content = c.dump();
	} else {
		ev.kind = KIND_CARD;
		ev.tags = {{"d", m_gameId}, {"t", APP_TAG}, {"expiration", exp}};
		ev.content = cardContent().dump();
	}
	queueSign(ev, POW_CARD);
}

void Engine::deleteCard()
{
	if (!m_relays || m_gameId.empty()) return;
	NostrEvent ev;
	ev.kind = KIND_DELETE;
	const std::string coord = std::to_string(m_private ? KIND_PRIVATE_CARD : KIND_CARD) + ":" + g_id.keyHex + ":" +
		(m_private ? m_codeHashHex : m_gameId);
	ev.tags = {{"a", coord}, {"t", APP_TAG}};
	if (ev.sign(g_id.secret, 0)) m_relays->publish(ev);	// (no proof of work: quick, on the way out)
}

void Engine::timers()
{
	const uint64_t now = nowMs();
	if (m_relays && m_relays->connectedCount() > 0) {
		if (m_state == CONNECTING) m_state = LOBBY;
		if (now - m_lastPresence > PRESENCE_EVERY_MS || m_lastPresenceStatus != statusWord()) publishPresence();
		if (m_hosting && now - m_lastCard > CARD_EVERY_MS) publishCard();
	}
	// forget players not heard from (plan 13.3)
	for (auto it = m_players.begin(); it != m_players.end();)
		if (now - it->second.seenMs > PRESENCE_FORGET_MS) { it = m_players.erase(it); m_snapDirty = true; } else ++it;
	for (auto it = m_games.begin(); it != m_games.end();)
		if (now - it->second.seenMs > (uint64_t)CARD_LIFETIME_S * 1000) { it = m_games.erase(it); m_snapDirty = true; } else ++it;
	// requests not answered in time
	for (auto it = m_requests.begin(); it != m_requests.end();)
		if (now - it->second.atMs > REQUEST_TIMEOUT_MS) { it = m_requests.erase(it); m_snapDirty = true; } else ++it;
	// our own request not answered
	if (m_joining && !m_hostTid && m_joinSentMs && now - m_joinSentMs > REQUEST_TIMEOUT_MS)
		leaveGame(!m_joinCodeHash.empty() && m_joinHostKey.empty() ? "No game was found with this join code." : "The host did not answer.");
	// relays: keep the count on screen fresh
	static uint64_t lastStatus = 0;
	if (now - lastStatus > 1000) { lastStatus = now; m_snapDirty = true; }
}

void Engine::onEvent(const NostrEvent &ev)
{
	if (ev.kind == KIND_RECORD) {	// (facts about matches, ours too: counted whoever sent them)
		if (addRecord(ev, true)) trace("record in " + ev.id.substr(0, 8) + " from " + ev.pubkey.substr(0, 8));
		return;
	}
	if (g_blocked.count(ev.pubkey) || ev.pubkey == g_id.keyHex) return;
	if (ev.kind == KIND_PRESENCE) onPresence(ev);
	else if (ev.kind == KIND_CARD) onCard(ev, false);
	else if (ev.kind == KIND_PRIVATE_CARD) onCard(ev, true);
	else if (ev.kind == KIND_WRAP) onWrap(ev);
	else if (ev.kind == KIND_DELETE) {
		// only the card it names ("a": kind:pubkey:d, the author's own), and only if it is newer
		// than that card: relays send old deletions again, and a host's next game must stay listed
		const std::string a = ev.tag("a"), prefix = std::to_string(KIND_CARD) + ":" + ev.pubkey + ":";
		if (a.size() <= prefix.size() || a.compare(0, prefix.size(), prefix) != 0) return;
		const std::string d = a.substr(prefix.size());
		if (d.empty() || d.size() > 64) return;
		const std::string id = ev.pubkey.substr(0, 16) + ":" + d;
		if (m_deleted.size() > 1000) m_deleted.clear();
		int64_t &at = m_deleted[id];
		at = std::max(at, ev.created_at);
		auto it = m_games.find(id);
		if (it != m_games.end() && ev.created_at >= it->second.createdAt) { m_games.erase(it); m_snapDirty = true; }
	}
}

void Engine::onPresence(const NostrEvent &ev)
{
	Json c;
	if (!Json::parse(ev.content, c, 256) || c.type != Json::OBJECT) return;
	const Json *n = c.get("n"), *st = c.get("s"), *v = c.get("v");
	if (!n || n->type != Json::STRING || !st || st->type != Json::STRING) return;
	trace("presence in " + ev.pubkey.substr(0, 8) + " '" + n->s + "' " + st->s + " at " + std::to_string(ev.created_at));
	if (st->s == "offline") {	// (gone: off the list now, if this is newer than what we have)
		if (m_wentOffline.size() > 1000) m_wentOffline.clear();
		int64_t &at = m_wentOffline[ev.pubkey];
		at = std::max(at, ev.created_at);
		auto gone = m_players.find(ev.pubkey);
		if (gone != m_players.end() && ev.created_at >= gone->second.createdAt) { m_players.erase(gone); m_snapDirty = true; }
		return;
	}
	{ auto off = m_wentOffline.find(ev.pubkey); if (off != m_wentOffline.end() && ev.created_at <= off->second) return; }	// (an older presence than their going)
	{ auto old = m_players.find(ev.pubkey); if (old != m_players.end() && ev.created_at < old->second.createdAt) return; }	// (an older presence, sent again by a relay)
	auto it = m_players.find(ev.pubkey);
	if (it == m_players.end()) {
		if (m_players.size() >= MAX_PLAYERS_LISTED) {
			auto victim = m_players.end();
			for (auto jt = m_players.begin(); jt != m_players.end(); ++jt) {
				if (jt->second.knownKey) continue;
				if (victim == m_players.end() || jt->second.seenMs > victim->second.seenMs) victim = jt;
			}
			if (victim == m_players.end()) return;
			m_players.erase(victim);
		}
		it = m_players.emplace(ev.pubkey, PlayerSeen()).first;
	}
	PlayerSeen &p = it->second;
	p.e.key = ev.pubkey;
	p.e.name = sanitize(n->s, NAME_LEN);
	p.e.fingerprint = fingerprintOf(ev.pubkey);
	const std::string s = st->s;
	p.e.status = s == "hosting" || s == "in a game" || s == "watching" || s == "idle" ? s : "online";
	p.knownKey = g_known.count(ev.pubkey) > 0;
	p.e.known = p.knownKey;
	p.e.newKey = isNewKey(ev.pubkey, p.e.name);
	p.createdAt = ev.created_at;
	p.seenMs = nowMs();
	(void)v;
	m_snapDirty = true;
}

void Engine::onCard(const NostrEvent &ev, bool privateCard)
{
	Json c;
	if (!Json::parse(ev.content, c, 256) || c.type != Json::OBJECT) return;
	const std::string d = ev.tag("d");
	if (d.empty() || d.size() > 64) return;
	auto str = [&](const char *k) { const Json *j = c.get(k); return j && j->type == Json::STRING ? j->s : std::string(); };
	auto num = [&](const char *k) { const Json *j = c.get(k); return j && j->type == Json::INT ? j->i : (int64_t)-1; };
	const std::string gk = str("gk");
	uint8_t raw[32];
	if (gk.size() != 64 || !Crypto::fromHex(gk, raw, 32)) return;
	if (privateCard) {
		trace("private card d=" + d.substr(0, 12) + (m_joining ? " (joining, want " + m_joinCodeHash.substr(0, 12) + ")" : ""));
		{	// (kept: the newest per code)
			auto k = m_privateCards.find(d);
			if (k == m_privateCards.end() || ev.created_at >= k->second.created_at) {
				if (m_privateCards.size() > 50) m_privateCards.clear();
				m_privateCards[d] = ev;
			}
		}
		// only of interest to a player joining with the code
		if (!m_joining || m_joinCodeHash.empty() || d != m_joinCodeHash || !m_joinHostKey.empty()) return;
		const std::string g = str("g");
		if (g.empty() || g.size() > 32) return;
		if (str("v") != g_version || str("h") != g_contentHash) { leaveGame("That game runs a different version of the game: update first."); return; }
		m_joinHostKey = ev.pubkey;
		m_joinHostX = gk;
		m_joinGameId = g;
		sendJoinRequest();
		return;
	}
	if (ev.created_at < unixTime() - CARD_LIFETIME_S) return;	// (relays keep old cards: a live host renews its card every minute)
	const std::string id = ev.pubkey.substr(0, 16) + ":" + d;
	{ auto del = m_deleted.find(id); if (del != m_deleted.end() && del->second >= ev.created_at) return; }	// (deleted since)
	auto it = m_games.find(id);
	if (it == m_games.end()) {
		if (m_games.size() >= MAX_GAMES_LISTED) {
			auto victim = m_games.end();
			for (auto jt = m_games.begin(); jt != m_games.end(); ++jt) {
				if (jt->second.known) continue;
				if (victim == m_games.end() || jt->second.seenMs > victim->second.seenMs) victim = jt;
			}
			if (victim == m_games.end()) return;
			m_games.erase(victim);
		}
		it = m_games.emplace(id, GameCard()).first;
	} else if (ev.created_at < it->second.createdAt) return;	// (an older version of the card)
	GameCard &g = it->second;
	g.createdAt = ev.created_at;
	g.seenMs = nowMs();
	g.known = g_known.count(ev.pubkey) > 0;
	g.xKeyHex = gk;
	g.e.id = id;
	g.e.hostKey = ev.pubkey;
	g.e.hostName = sanitize(str("n"), NAME_LEN);
	g.e.hostFingerprint = fingerprintOf(ev.pubkey);
	g.e.mapName = sanitize(str("m"), 32);
	g.e.players = (int)std::max<int64_t>(0, std::min<int64_t>(8, num("p")));
	g.e.maxPlayers = (int)std::max<int64_t>(0, std::min<int64_t>(8, num("mp")));
	g.e.observers = (int)std::max<int64_t>(0, std::min<int64_t>(MAX_OBSERVERS, num("o")));
	g.e.maxObservers = (int)std::max<int64_t>(0, std::min<int64_t>(MAX_OBSERVERS, num("mo")));
	const bool wasInMatch = g.e.inMatch;
	g.e.inMatch = str("st") == "match";
	{	// when the match started (the host's clock; else when it was first seen started)
		const int64_t t = num("t"), now = unixTime();
		if (g.e.inMatch && t > now - 7 * 86400 && t <= now + 300) g.e.startedAt = std::min(t, now);
		else if (g.e.inMatch && !wasInMatch) g.e.startedAt = now;
		else if (!g.e.inMatch) g.e.startedAt = 0;
	}
	g.e.version = sanitize(str("v"), 16);
	g.e.compatible = str("v") == g_version && str("h") == g_contentHash;
	m_snapDirty = true;
}

std::string privateMac(const uint8_t secret[16], const std::string &nonceHex, const std::string &hostKey);

/// A private game's join code: 10 capital letters (26^10, about 2^47). Its keys are stretched
/// (2^19 rounds of SHA-256, a moment's work once) so that the card's public tag can't be
/// searched back to the code: the secret for the requests' proof (plan 13.6) and the tag the
/// private card is found by.
static const int JOIN_CODE_LETTERS = 10;
static std::string newJoinCode()
{
	std::string code;
	while ((int)code.size() < JOIN_CODE_LETTERS) {
		uint8_t b[16];
		if (!Crypto::random(b, sizeof(b))) return std::string();
		for (uint8_t x : b) if (x < 234 && (int)code.size() < JOIN_CODE_LETTERS) code += (char)('A' + x % 26);	// (234 = 9 x 26: no letter more likely)
	}
	return code;
}
static void joinCodeKeys(const std::string &code, uint8_t secret[16], std::string &tagHex)
{
	const std::string salt = "generals-terminal/joincode/1/" + code;
	uint8_t k[32];
	Crypto::sha256(salt.data(), salt.size(), k);
	uint8_t buf[32 + 64];
	for (int i = 0; i < (1 << 19); ++i) {
		memcpy(buf, k, 32);
		const size_t n = std::min(salt.size(), sizeof(buf) - 32);
		memcpy(buf + 32, salt.data(), n);
		Crypto::sha256(buf, 32 + n, k);
	}
	memcpy(secret, k, 16);
	uint8_t h[32];
	Crypto::sha256(k, 32, h);
	tagHex = Crypto::toHex(h, 32);
	Crypto::wipe(k, sizeof(k));
	Crypto::wipe(buf, sizeof(buf));
}

void Engine::sendRumor(const std::string &toKey, const Json &content)
{
	// To a private game's host: prove we know the join code (plan 13.6), so that the host can
	// drop anything else before decrypting it.
	std::vector<std::vector<std::string>> tags;
	if (m_joining && !m_joinCodeHash.empty() && toKey == m_joinHostKey) {
		uint8_t n[16];
		if (!Crypto::random(n, 16)) return;
		const std::string nonce = Crypto::toHex(n, 16), ts = std::to_string(unixTime());
		tags.push_back({"m", nonce, ts, privateMac(m_joinSecret, nonce + ts, toKey)});
	}
	// (wrapped and mined in the background: the proof of work takes a moment)
	const std::string text = content.dump();
	queueJob([toKey, text, tags](NostrEvent &wrap) {
		return giftWrap(g_id.secret, toKey, KIND_RUMOR, text, tags, APP_TAG, unixTime() + 120, POW_WRAP, wrap);
	});
}

bool Engine::privateTagOk(const NostrEvent &ev)
{
	for (const auto &t : ev.tags) {
		if (t.size() != 4 || t[0] != "m" || t[1].size() != 32 || t[2].size() > 12 || t[3].size() != 32) continue;
		int64_t ts = 0;
		for (char ch : t[2]) { if (ch < '0' || ch > '9') return false; ts = ts * 10 + (ch - '0'); }
		const int64_t now = unixTime();
		if (ts < now - 600 || ts > now + 600) return false;
		const std::string want = privateMac(m_codeSecret, t[1] + t[2], g_id.keyHex);
		if (!Crypto::equal(want.data(), t[3].data(), 32)) return false;
		if (m_privateNonces.count(t[1])) return false;	// (a replayed request)
		if (m_privateNonces.size() > 2000) m_privateNonces.clear();
		m_privateNonces.insert(t[1]);
		return true;
	}
	return false;
}

void Engine::onWrap(const NostrEvent &ev)
{
	std::string from, content;
	int kind = 0;
	int64_t at = 0;
	if (m_hosting && m_private && !privateTagOk(ev)) return;	// (before decrypting: plan 13.6)
	if (!giftUnwrap(g_id.secret, ev, from, kind, content, at)) return;
	if (kind != KIND_RUMOR || g_blocked.count(from) || content.size() > 4096) return;
	onRumor(from, content);
}

// ================================================================ join messages (gift-wrapped)
// rumor content: {"type": "join" | "watch" | "accept" | "decline" | "addrs" | "cancel",
//                 "game": id, "name": .., "gk": X25519 key, "psk": .., "addrs": [..]}
std::string privateMac(const uint8_t secret[16], const std::string &nonceHex, const std::string &hostKey)
{
	uint8_t mac[32];
	const std::string data = "generals-terminal/code/1" + nonceHex + hostKey;
	Crypto::hmacSha256(secret, 16, data.data(), data.size(), mac);
	return Crypto::toHex(mac, 16);
}

std::vector<Addr> parseAddrs(const Json *j)
{
	std::vector<Addr> out;
	if (!j || j->type != Json::ARRAY) return out;
	for (const Json &a : j->a) {
		if (out.size() >= 4) break;
		Addr ad;
		if (a.type == Json::STRING && a.s.size() < 64 && Addr::parse(a.s, ad) && ad.port && acceptableRemote(ad)) out.push_back(ad);
	}
	return out;
}

Json addrsJson(const std::vector<Addr> &v)
{
	Json a = Json::arr();
	for (size_t i = 0; i < v.size() && i < 4; ++i) a.add(Json::str(v[i].str()));
	return a;
}

void Engine::onRumor(const std::string &from, const std::string &content)
{
	Json c;
	if (!Json::parse(content, c, 512) || c.type != Json::OBJECT) return;
	auto str = [&](const char *k) { const Json *j = c.get(k); return j && j->type == Json::STRING ? j->s : std::string(); };
	const std::string type = str("type"), game = str("game");
	// ---- to the host
	if (m_hosting && game == m_gameId) {
		if (type == "join" || type == "watch") {
			const uint64_t now = nowMs();
			const std::string rateKey = from + ":" + type;	// (watching after a refused join needs no wait)
			auto t = m_requestTimes.find(rateKey);
			if (t != m_requestTimes.end() && now - t->second < 30000) return;	// (plan 13.5: once per 30 s)
			m_requestTimes[rateKey] = now;
			if (m_requestTimes.size() > 1000) m_requestTimes.clear();
			if ((int)m_requests.size() >= MAX_PENDING_REQUESTS) return;
			for (auto &pr : m_requests) if (pr.second.r.key == from) return;
			for (auto &pe : m_peers) if (pe.second.key == from) return;
			const std::string gk = str("gk");
			uint8_t raw[32];
			if (gk.size() != 64 || !Crypto::fromHex(gk, raw, 32)) return;
			if (str("v") != g_version || str("h") != g_contentHash) return;
			if (type == "join" && (m_inMatch || m_starting || freeSlot() < 0)) {	// (answered at once: started, or no place left)
				Json d = Json::obj();
				d.set("type", Json::str("decline"));
				d.set("game", Json::str(m_gameId));
				d.set("why", Json::str(m_inMatch || m_starting ? "started" : "full"));
				sendRumor(from, d);
				return;
			}
			PendingRequest pr;
			pr.r.id = m_nextRequest++;
			pr.r.name = sanitize(str("name"), NAME_LEN);
			pr.r.key = from;
			pr.r.fingerprint = fingerprintOf(from);
			pr.r.watch = type == "watch";
			pr.r.known = g_known.count(from) > 0;
			pr.r.newKey = isNewKey(from, pr.r.name);
			pr.xKeyHex = gk;
			pr.atMs = now;
			const int id = pr.r.id;
			m_requests[id] = pr;
			m_snapDirty = true;
			if (pr.r.watch) {	// (watchers come in without the host's answer, while there is room)
				if ((int)m_setup.observers.size() >= MAX_OBSERVERS) doDecline(id);
				else { doAccept(id); say(pr.r.name + " is watching."); }
			} else if (m_autoAccept) doAccept(id);
			else say(pr.r.name + " wants to " + (pr.r.watch ? "watch." : "join."));
		} else if (type == "addrs") {
			for (auto &pe : m_peers)
				if (pe.second.key == from && !pe.second.open) {
					pe.second.candidates = parseAddrs(c.get("addrs"));
					trace("joiner addrs: " + addrsJson(pe.second.candidates).dump());
					if (m_transport) m_transport->punchTo(pe.first, pe.second.candidates);
					pe.second.punched = true;
				}
		} else if (type == "cancel") {
			for (auto it = m_requests.begin(); it != m_requests.end(); ++it)
				if (it->second.r.key == from) { m_requests.erase(it); m_snapDirty = true; break; }
		}
		return;
	}
	// ---- to a joiner, from the host it asked
	if (m_joining && from == m_joinHostKey && game == m_joinGameId) {
		if (type == "decline") {
			const std::string why = sanitizeText(str("why"), 80);
			if (why == "full") leaveGame("That game is full.");
			else if (why == "started") leaveGame("That match has already started: you can watch it.");
			else leaveGame(why.empty() ? "The host declined." : "Can't connect to this player from your network: " + why + ".");
			return;
		}
		if (type == "accept" && !m_hostTid) {
			const std::string psk = str("psk");
			uint8_t hostX[32];
			if (psk.size() != 64 || !Crypto::fromHex(psk, m_joinPsk, 32) || !Crypto::fromHex(m_joinHostX, hostX, 32)) return;
			if (!openTransport()) { leaveGame("Online play could not open a network socket."); return; }
			const std::vector<Addr> hostAddrs = parseAddrs(c.get("addrs"));
			// the first way: the host sends first (its punches start when our addresses reach it):
			// our handshake waits for its punch, or HOLD_FOR_HOST_MS after our addresses went (now,
			// or when STUN has them: stunProgress); if that fails, retryJoinerFirst
			m_joinHostAddrs = hostAddrs;
			m_triedSecondWay = false;
			m_hostTid = m_transport->connect(hostX, m_joinPsk, hostAddrs, localCandidates(false).empty() ? 20000 : HOLD_FOR_HOST_MS);
			trace("host addrs: " + addrsJson(hostAddrs).dump() + " tid " + std::to_string(m_hostTid));
			// our own addresses, for the host's punch packets (plan 14.2)
			Json a = Json::obj();
			a.set("type", Json::str("addrs"));
			a.set("game", Json::str(m_joinGameId));
			a.set("addrs", addrsJson(localCandidates(false)));
			sendRumor(m_joinHostKey, a);
			say("Accepted: connecting to the host...");
			m_snapDirty = true;
		} else if (type == "addrs" && m_hostTid) {
			// more host addresses later (a router port opened: plan 14.3)
			m_transport->punchTo(m_hostTid, parseAddrs(c.get("addrs")));
			trace("more host addrs: " + addrsJson(parseAddrs(c.get("addrs"))).dump());
		}
	}
}

void Engine::sendJoinRequest()
{
	{	// (the host would not hear a second request this soon: say so, rather than wait for nothing)
		const std::string askKey = m_joinHostKey + (m_watch ? ":watch" : ":join");
		auto a = m_askedAt.find(askKey);
		const uint64_t now = nowMs();
		if (a != m_askedAt.end() && now - a->second < 30000) {
			m_joinSentMs = 0;	// (nothing was sent: no cancel to send either)
			leaveGame("You asked this host a moment ago: try again in " + std::to_string((30000 - (now - a->second) + 999) / 1000) + " seconds.");
			return;
		}
		if (m_askedAt.size() > 200) m_askedAt.clear();
		m_askedAt[askKey] = now;
	}
	openTransport();	// (the socket and STUN now: our public address is known by the time the host accepts)
	Json c = Json::obj();
	c.set("type", Json::str(m_watch ? "watch" : "join"));
	c.set("game", Json::str(m_joinGameId));
	c.set("name", Json::str(m_name));
	c.set("gk", Json::str(g_id.xHex));
	c.set("v", Json::str(g_version));
	c.set("h", Json::str(g_contentHash));
	sendRumor(m_joinHostKey, c);
	m_joinSentMs = nowMs();
	say(m_watch ? "Connecting to the game to watch it..." : "Waiting for the host to accept...");
}

// ================================================================ 5. connecting
/// Joining: the first way to meet the host failed (the host sent first). Some routers (Linux's, in
/// many homes and servers) that get a player's packets before their own computer has sent anything
/// to that player keep a record of them, and from then on send their computer's packets to that
/// player from another port, which the other router refuses: the two never meet. So the side
/// behind such a router must send first. The first way suits such a host; if it failed, ours may be
/// such a router: the second way is a new socket (a new port: no record for it) and we send first
/// (the host punches when our new addresses reach it). If that fails too, the host may open a
/// router port (plan 14.3). (Measured: a Linux server and a home router, each way round.)
void Engine::retryJoinerFirst()
{
	if (!m_joining || m_joined || m_joinHostKey.empty()) return;
	trace("second way: a new socket, we send first");
	m_transport.reset();
	m_nat.reset();
	m_sock4.reset(); m_sock6.reset();
	m_stunReported = false;
	uint8_t hostX[32];
	if (!openTransport() || !Crypto::fromHex(m_joinHostX, hostX, 32)) { leaveGame("Online play could not open a network socket."); return; }
	m_hostTid = m_transport->connect(hostX, m_joinPsk, m_joinHostAddrs);	// (our new addresses go when STUN has them: stunProgress)
	say("Connecting to the host another way...");
}

bool Engine::openTransport()
{
	if (m_transport) return true;
	m_sock4 = openUdp(Addr::v4(0, 0, 0, 0, 0));
	Addr v6;
	if (chooseIpv6(v6)) { v6.port = 0; m_sock6 = openUdp(v6); }
	if (!m_sock4 && !m_sock6) return false;
	const std::string prologue = "generals-terminal/p" + std::to_string(PROTOCOL) + "/" + g_contentHash;
	m_transport.reset(new Transport(m_sock4.get(), m_sock6.get(), g_id.xSecret, prologue));
	m_nat.reset(new NatHelper(m_sock4.get(), stunList(), onlineDir() + "/mappings.txt"));
	m_transport->onStun = [this](const Addr &from, const uint8_t *d, size_t n) { if (m_nat) m_nat->handleStun(from, d, n); };
	m_nat->startStun();
	return true;
}

std::vector<Addr> Engine::localCandidates(bool v6only)
{
	std::vector<Addr> out;
	if (m_sock6) {
		Addr a = m_sock6->localAddr();
		if (acceptableRemote(a)) out.push_back(a);
	}
	if (!v6only && m_nat) {
		for (const Addr &a : m_nat->publicV4())
			if (out.size() < 4 && acceptableRemote(a)) out.push_back(a);
	}
	if (!v6only && m_sock4 && getenv("PORT_TEST_LOOPBACK")) {	// (tests only: see acceptableRemote)
		const Addr me = Addr::v4(127, 0, 0, 1, m_sock4->localAddr().port);
		if (acceptableRemote(me)) out.insert(out.begin(), me);
	}
	return out;
}

// ================================================================ 6. hosting
void Engine::doHost(const Setup &setup, bool priv)
{
	if (m_hosting || m_joining || m_joined) return;
	if (!openTransport()) { say("Online play could not open a network socket."); return; }
	m_hosting = true;
	m_private = priv;
	m_setup = setup;
	m_setup.slots[0].kind = KIND_PLAYER;
	m_setup.slots[0].name = m_name;
	m_setup.slots[0].key = g_id.keyHex;
	m_setup.observers.clear();
	uint8_t id[8];
	Crypto::random(id, 8);
	m_gameId = Crypto::toHex(id, 8);
	if (priv) {
		m_codeText = newJoinCode();
		if (const char *t = getenv("PORT_TEST_JOINCODE")) m_codeText = t;	// (tests only: a known code)
		if (m_codeText.empty()) { m_hosting = false; m_private = false; say("A join code could not be made."); return; }
		joinCodeKeys(m_codeText, m_codeSecret, m_codeHashHex);
	}
	m_state = HOSTING;
	m_chat.clear();
	publishCard();
	say(priv ? "Hosting a private game: give the join code to your friends." : "Hosting: your game is listed.");
}

int Engine::freeSlot() const
{
	for (int i = 1; i < 8; ++i) if (m_setup.slots[i].kind == KIND_OPEN) return i;
	return -1;
}

void Engine::doAccept(int reqId)
{
	auto it = m_requests.find(reqId);
	if (it == m_requests.end() || !m_hosting) return;
	PendingRequest pr = it->second;
	m_requests.erase(it);
	m_snapDirty = true;
	if (!pr.r.watch && freeSlot() < 0) {	// (they are told: no waiting for nothing)
		Json c = Json::obj();
		c.set("type", Json::str("decline"));
		c.set("game", Json::str(m_gameId));
		c.set("why", Json::str(m_inMatch || m_starting ? "started" : "full"));
		sendRumor(pr.r.key, c);
		say("No open place left for " + pr.r.name + ".");
		return;
	}
	if (pr.r.watch && (int)m_setup.observers.size() >= MAX_OBSERVERS) { say("No observer place left."); return; }
	Peer p;
	p.key = pr.r.key;
	p.name = pr.r.name;
	p.observer = pr.r.watch;
	Crypto::fromHex(pr.xKeyHex, p.xKey, 32);
	if (!Crypto::random(p.psk, 32)) return;
	p.createdMs = nowMs();
	p.tid = m_transport->expect(p.xKey, p.psk, {}, ACCEPT_WINDOW_MS);
	if (p.tid <= 0) { say("Too many players connecting at once."); return; }
	Json c = Json::obj();
	c.set("type", Json::str("accept"));
	c.set("game", Json::str(m_gameId));
	c.set("psk", Json::str(Crypto::toHex(p.psk, 32)));
	c.set("addrs", addrsJson(localCandidates(false)));
	sendRumor(p.key, c);
	m_peers[p.tid] = p;
	say("Accepted " + p.name + ": connecting...");
}

void Engine::doDecline(int reqId)
{
	auto it = m_requests.find(reqId);
	if (it == m_requests.end()) return;
	Json c = Json::obj();
	c.set("type", Json::str("decline"));
	c.set("game", Json::str(m_gameId));
	sendRumor(it->second.r.key, c);
	m_requests.erase(it);
	m_snapDirty = true;
}

void Engine::sendTo(int tid, const W &w)
{
	if (m_transport && !w.v.empty()) m_transport->send(tid, w.v.data(), w.v.size());
}

void Engine::broadcastSetup()
{
	W w;
	w.u8(M_SETUP);
	writeSetup(w, m_setup);
	for (auto &pe : m_peers) if (pe.second.open && pe.second.helloed) sendTo(pe.first, w);
	m_snapDirty = true;
	if (!m_private) publishCard();
}

void Engine::onPeerConnected(Peer &p)
{
	// waits for M_HELLO
	(void)p;
}

void Engine::dropPeer(int tid, const std::string &reason)
{
	auto it = m_peers.find(tid);
	if (it == m_peers.end()) return;
	Peer p = it->second;
	if (!reason.empty() && p.open) { W w; w.u8(M_BYE); w.str(reason); sendTo(tid, w); }
	if (m_transport) m_transport->close(tid);
	m_peers.erase(it);
	m_requestTimes.erase(p.key + ":join"); m_requestTimes.erase(p.key + ":watch");	// (accepted before: they may ask again at once)
	if ((m_inMatch || m_starting) && p.observer) {	// a watcher who left: off the list (so they can come back), the count to everyone
		m_obsSent.erase(tid);
		for (auto o = m_setup.observers.begin(); o != m_setup.observers.end(); ++o)
			if (o->second == p.key) { m_setup.observers.erase(o); break; }
		if (m_hosting) broadcastSetup();
		return;
	}
	if (m_inMatch || m_starting) {
		if (!p.observer && p.slot > 0) {
			// they lose: the main thread has the engine destroy their side (Online::takeDeparture),
			// and the others are told who left (for their end message)
			say(p.name + " left the game.");
			{ std::lock_guard<std::mutex> g(m_lock); m_departed.push_back({p.slot, p.name}); }
			W w; w.u8(M_LEFT); w.u8((uint32_t)p.slot);
			for (auto &pe : m_peers) if (pe.second.helloed) sendTo(pe.first, w);
		}
		return;
	}
	if (p.slot > 0 && m_setup.slots[p.slot].key == p.key) {
		m_setup.slots[p.slot] = SetupSlot();
		m_setup.slots[p.slot].kind = KIND_OPEN;
	}
	for (auto o = m_setup.observers.begin(); o != m_setup.observers.end(); ++o)
		if (o->second == p.key) { m_setup.observers.erase(o); break; }
	if (p.helloed) say(p.name + " left.");
	broadcastSetup();
}

void Engine::onPeerMessage(Peer &p, const std::vector<uint8_t> &data)
{
	R r(data);
	const uint32_t type = r.u8();
	if (!p.helloed) {
		if (type != M_HELLO) { dropPeer(p.tid, "protocol"); return; }
		const uint32_t role = r.u8();
		const std::string name = sanitize(r.str(64), NAME_LEN);
		if (!r.end() || role > 1 || (role == 1) != p.observer) { dropPeer(p.tid, "protocol"); return; }
		if (!name.empty()) p.name = name;
		if (m_inMatch || m_starting) {
			if (!p.observer) { dropPeer(p.tid, "The match has started."); return; }
		}
		if (p.observer) {
			for (auto o = m_setup.observers.begin(); o != m_setup.observers.end(); ++o)	// (watching again: the old place goes)
				if (o->second == p.key) { m_setup.observers.erase(o); break; }
			if ((int)m_setup.observers.size() >= MAX_OBSERVERS) { dropPeer(p.tid, "No observer place left."); return; }
			m_setup.observers.push_back({p.name, p.key});
			p.slot = -1;
		} else {
			const int slot = freeSlot();
			if (slot < 0) { dropPeer(p.tid, "The game is full."); return; }
			p.slot = slot;
			SetupSlot &sl = m_setup.slots[slot];
			sl = SetupSlot();
			sl.kind = KIND_PLAYER;
			sl.name = p.name;
			sl.key = p.key;
		}
		p.helloed = true;
		rememberKnown(p.key, p.name);
		W w; w.u8(M_WELCOME); w.u8(p.observer ? 255 : (uint32_t)p.slot);
		sendTo(p.tid, w);
		say(p.name + (p.observer ? " is watching." : " joined."));
		broadcastSetup();
		if (m_inMatch && p.observer) {
			// a late observer (plan 9): the match's start as the players got it (the start, every
			// player's signature of it, go), then the commands from the beginning, delayed
			W st; st.u8(M_START); st.bytes(m_matchId, 32); st.u32(m_seed); writeSetup(st, m_matchSetup);
			sendTo(p.tid, st);
			for (const auto &sg : m_startSigs) { W sw; sw.u8(M_SIG); sw.u8((uint32_t)sg.first); sw.bytes(sg.second.data(), 64); sendTo(p.tid, sw); }
			W go; go.u8(M_GO);
			sendTo(p.tid, go);
			m_obsSent[p.tid] = ObsCursor();
		}
		return;
	}
	switch (type) {
		case M_CHOICES: {
			const uint32_t army = r.u8(), color = r.u8(), team = r.u8(), start = r.u8();
			if (!r.end() || army > 3 || (int8_t)color < -1 || (int8_t)color > 7 || team > 8 || start > 8) { dropPeer(p.tid, "protocol"); return; }
			if (p.observer || p.slot < 0 || m_starting || m_inMatch) return;
			SetupSlot &sl = m_setup.slots[p.slot];
			// a colour or start position someone else has: refused (keeps the old one)
			auto taken = [&](auto get, int v) { for (int i = 0; i < 8; ++i) if (i != p.slot && m_setup.slots[i].kind != KIND_CLOSED && m_setup.slots[i].kind != KIND_OPEN && get(m_setup.slots[i]) == v) return true; return false; };
			sl.army = (uint8_t)army;
			if ((int8_t)color < 0 || !taken([](const SetupSlot &s) { return (int)s.color; }, (int8_t)color)) sl.color = (int8_t)color;
			sl.team = (uint8_t)team;
			if (start == 0 || !taken([](const SetupSlot &s) { return (int)s.start; }, (int)start)) sl.start = (uint8_t)start;
			broadcastSetup();
			break;
		}
		case M_CHAT: {
			uint8_t author[32], sig[64];
			r.bytes(author, 32);
			const uint32_t counter = r.u32();
			const std::string text = r.str(255);
			r.bytes(sig, 64);
			if (!r.end() || Crypto::toHex(author, 32) != p.key) { dropPeer(p.tid, "protocol"); return; }
			// (checked like every receiver; the host passes it on unchanged)
			W w; w.u8(M_CHAT); w.bytes(author, 32); w.u32(counter); w.str(text); w.bytes(sig, 64);
			R again(w.v); again.u8();
			// show it here
			uint8_t h[32];
			const std::string signedText = "generals-terminal/chat/1" + m_gameId + std::to_string(counter) + text;
			Crypto::sha256(signedText.data(), signedText.size(), h);
			if (!Crypto::schnorrVerify(author, h, sig)) { dropPeer(p.tid, "protocol"); return; }
			auto seen = m_chatSeen.find(p.key);
			if (seen != m_chatSeen.end() && counter <= seen->second) return;
			m_chatSeen[p.key] = counter;
			const std::string line = p.name + ": " + sanitizeText(text, MAX_TEXT);
			m_chat.push_back(line);
			if (m_chat.size() > 50) m_chat.erase(m_chat.begin());
			// observers' chat goes only to observers during the match (plan 9)
			for (auto &pe : m_peers) {
				if (pe.first == p.tid || !pe.second.helloed) continue;
				if (m_inMatch && p.observer && !pe.second.observer) continue;
				sendTo(pe.first, w);
			}
			m_snapDirty = true;
			break;
		}
		case M_BYE: dropPeer(p.tid, ""); break;
		case M_SIG: {
			const uint32_t slot = r.u8();
			uint8_t sig[64];
			r.bytes(sig, 64);
			if (!r.end() || !m_starting || (int)slot != p.slot || p.observer) { dropPeer(p.tid, "protocol"); return; }
			if (!verifyStartSig((int)slot, sig)) { dropPeer(p.tid, "protocol"); return; }
			m_startSigs[(int)slot] = std::vector<uint8_t>(sig, sig + 64);
			W w; w.u8(M_SIG); w.u8(slot); w.bytes(sig, 64);
			for (auto &pe : m_peers) if (pe.first != p.tid && pe.second.helloed) sendTo(pe.first, w);
			maybeGo();
			break;
		}
		case M_CMDS:
			if (!m_inMatch || p.observer) { dropPeer(p.tid, "protocol"); return; }
			onCmds(p.tid, r, false);
			break;
		default: dropPeer(p.tid, "protocol"); return;
	}
}

// ---------------------------------------------------------------- router port (plan 14.3)
void Engine::peerUnreachable(const Peer &p)
{
	if (m_transport) m_transport->close(p.tid);
	Unreachable u;
	u.key = p.key; u.name = p.name; u.watch = p.observer; u.xKeyHex = Crypto::toHex(p.xKey, 32);
	const PortMapper::State st = m_nat ? m_nat->mappingState() : PortMapper::FAILED;
	if (st == PortMapper::MAPPED) {
		// the port is open and they still could not connect: nothing more to try
		m_unreachable.push_back(u);
		refuseUnreachable("the connection failed");
		return;
	}
	if (m_mappingDeclined) { m_unreachable.push_back(u); refuseUnreachable("port opening declined"); return; }
	if (m_unreachable.size() >= 8) return;
	for (const Unreachable &x : m_unreachable) if (x.key == u.key) return;
	m_unreachable.push_back(u);
	if (st == PortMapper::WORKING || st == PortMapper::ASK_PERMANENT) return;	// (already asked)
	m_askMapping = true;
	m_snapDirty = true;
	say(p.name + " can't reach you. Open a port on your router while you host? Anyone on the internet "
		"could then reach this game's port; only accepted players get in. Y/N");
}

void Engine::refuseUnreachable(const std::string &why)
{
	for (const Unreachable &u : m_unreachable) {
		Json c = Json::obj();
		c.set("type", Json::str("decline"));
		c.set("game", Json::str(m_gameId));
		c.set("why", Json::str(why));
		sendRumor(u.key, c);
	}
	if (!m_unreachable.empty()) say("Can't connect to " + m_unreachable.back().name + " from your network: " + why + ".");
	m_unreachable.clear();
	m_snapDirty = true;
}

void Engine::acceptAgain(const Unreachable &u)
{
	if (!m_hosting || !m_transport) return;
	if (!u.watch && freeSlot() < 0) return;
	Peer p;
	p.key = u.key; p.name = u.name; p.observer = u.watch;
	if (!Crypto::fromHex(u.xKeyHex, p.xKey, 32) || !Crypto::random(p.psk, 32)) return;
	p.createdMs = nowMs();
	p.tid = m_transport->expect(p.xKey, p.psk, {}, ACCEPT_WINDOW_MS);
	if (p.tid <= 0) return;
	Json c = Json::obj();
	c.set("type", Json::str("accept"));
	c.set("game", Json::str(m_gameId));
	c.set("psk", Json::str(Crypto::toHex(p.psk, 32)));
	c.set("addrs", addrsJson(localCandidates(false)));
	sendRumor(p.key, c);
	m_peers[p.tid] = p;
	say("Port open: " + p.name + " is connecting...");
}

void Engine::answerMapping(bool yes)
{
	if (!m_askMapping) return;
	m_askMapping = false;
	m_snapDirty = true;
	if (!yes) { m_mappingDeclined = true; refuseUnreachable("port opening declined"); return; }
	if (!m_nat || !m_nat->startMapping()) { refuseUnreachable("no IPv4 network"); return; }
	say("Opening a port on your router...");
}

void Engine::answerPermanent(bool yes)
{
	if (!m_askPermanent) return;
	m_askPermanent = false;
	m_snapDirty = true;
	if (yes && m_nat) { m_nat->allowPermanent(); say("Opening a port on your router..."); return; }
	if (m_nat) m_nat->removeMappings();
	m_mappingDeclined = true;
	refuseUnreachable("port opening declined");
}

/// STUN finished after addresses were exchanged: the late ones go now (plan 14.2).
void Engine::stunProgress()
{
	if (m_stunReported || !m_nat->stunDone()) return;
	m_stunReported = true;
	const std::vector<Addr> mine = localCandidates(false);
	trace("stun done: symmetric=" + std::to_string(m_nat->symmetric()) + " local port " + std::to_string(m_sock4 ? m_sock4->localAddr().port : 0) + " candidates=" + addrsJson(mine).dump());
	if (mine.empty()) return;
	Json c = Json::obj();
	c.set("type", Json::str("addrs"));
	c.set("addrs", addrsJson(mine));
	if (m_hosting) {
		c.set("game", Json::str(m_gameId));
		for (auto &pe : m_peers) if (!pe.second.open) sendRumor(pe.second.key, c);
	} else if (m_joining && m_hostTid) {
		c.set("game", Json::str(m_joinGameId));
		sendRumor(m_joinHostKey, c);
		m_transport->holdInits(m_hostTid, HOLD_FOR_HOST_MS);	// (the first way, STUN late: our handshake after the host's punches)
	}
}

void Engine::mappingProgress()
{
	const int st = m_nat->mappingState();
	if (st == m_lastMapState) return;
	m_lastMapState = st;
	m_snapDirty = true;
	switch (st) {
	case PortMapper::MAPPED: {
		say("Router port open.");
		std::vector<Unreachable> list;
		list.swap(m_unreachable);
		for (const Unreachable &u : list) acceptAgain(u);
		break;
	}
	case PortMapper::ASK_PERMANENT:
		m_askPermanent = true;
		say("Your router can only open the port permanently. It will be closed when you stop hosting. Y/N");
		break;
	case PortMapper::DOUBLE_NAT:
		m_nat->removeMappings();
		m_lastMapState = PortMapper::IDLE;
		refuseUnreachable("your internet provider shares your address (carrier-grade NAT)");
		break;
	case PortMapper::FAILED:
		m_nat->removeMappings();
		m_lastMapState = PortMapper::IDLE;
		refuseUnreachable("your router doesn't allow port opening");
		break;
	default: break;
	}
}

void Engine::leaveGame(const std::string &reason)
{
	if (m_hosting) {
		for (auto &pe : m_peers) if (pe.second.open) { W w; w.u8(M_BYE); w.str("The host left."); sendTo(pe.first, w); }
		deleteCard();
	} else if (m_hostTid) {
		W w; w.u8(M_BYE); w.str("left");
		sendTo(m_hostTid, w);
	} else if (m_joining && !m_joinHostKey.empty() && m_joinSentMs) {
		Json c = Json::obj();
		c.set("type", Json::str("cancel"));
		c.set("game", Json::str(m_joinGameId));
		sendRumor(m_joinHostKey, c);
	}
	if (m_transport) {
		m_transport->update(0);	// (sends the goodbyes)
		m_transport->closeAll();
	}
	m_peers.clear();
	m_requests.clear();
	m_hosting = m_joining = m_joined = m_starting = m_inMatch = false;
	m_private = false;
	m_hostTid = 0;
	m_mySlot = -1;
	m_joinHostKey.clear(); m_joinHostX.clear(); m_joinGameId.clear(); m_joinCodeHash.clear();
	m_joinSentMs = 0;
	m_gameId.clear();
	m_startSigs.clear();
	m_askMapping = m_askPermanent = false;
	m_unreachable.clear();
	m_mappingDeclined = false;
	m_lastMapState = 0;
	m_obsLog.clear(); m_obsLogBytes = 0; m_obsSent.clear();
	if (m_nat) m_nat->removeMappings();
	Crypto::wipe(m_joinPsk, 32);
	m_state = LOBBY;
	say(reason);
}

// ---------------------------------------------------------------- joining
void Engine::doJoin(const std::string &gameId, bool watch)
{
	if (m_hosting || m_joining || m_joined) return;
	auto it = m_games.find(gameId);
	if (it == m_games.end()) { say("That game is gone."); return; }
	if (!it->second.e.compatible) { say("That game runs a different version of the game: update first."); return; }
	if (watch && it->second.e.observers >= MAX_OBSERVERS) { say("That game takes no more observers."); return; }
	m_joining = true;
	m_watch = watch;
	m_joinHostKey = it->second.e.hostKey;
	m_joinHostX = it->second.xKeyHex;
	const size_t colon = gameId.find(':');
	m_joinGameId = colon == std::string::npos ? gameId : gameId.substr(colon + 1);
	m_state = JOINING;
	m_chat.clear();
	sendJoinRequest();
}

void Engine::doJoinCode(const std::string &code, bool watch)
{
	if (m_hosting || m_joining || m_joined) return;
	// 10 letters (small letters taken as capitals; spaces ignored)
	std::string c;
	for (char ch : code) {
		if (ch == ' ') continue;
		const char u = (char)toupper((unsigned char)ch);
		if (u < 'A' || u > 'Z') { say("A join code has only letters."); return; }
		c += u;
	}
	if ((int)c.size() != JOIN_CODE_LETTERS) { say("A join code has " + std::to_string(JOIN_CODE_LETTERS) + " letters."); return; }
	joinCodeKeys(c, m_joinSecret, m_joinCodeHash);
	m_joining = true;
	m_watch = watch;
	m_state = JOINING;
	m_chat.clear();
	// the private card is found by its d tag (a short extra subscription)
	NostrFilter f;
	f.kinds = {KIND_PRIVATE_CARD};
	f.tags["d"] = {m_joinCodeHash};
	f.since = unixTime() - 600;
	if (m_relays) m_relays->subscribe("code", f);
	trace("looking for d=" + m_joinCodeHash.substr(0, 12));
	m_joinSentMs = nowMs();
	say("Looking for the game...");
	auto known = m_privateCards.find(m_joinCodeHash);	// (seen before, and still fresh: at once)
	if (known != m_privateCards.end() && unixTime() - known->second.created_at < 2 * CARD_EVERY_MS / 1000 + 10)	/* (a host still hosting sends it every minute) */ { const NostrEvent ev = known->second; onCard(ev, true); }
}

void Engine::onHostMessage(const std::vector<uint8_t> &data)
{
	R r(data);
	const uint32_t type = r.u8();
	switch (type) {
		case M_WELCOME: {
			const uint32_t slot = r.u8();
			if (!r.end() || (slot != 255 && (slot < 1 || slot > 7)) || (slot == 255) != m_watch) { leaveGame("The host sent invalid data."); return; }
			m_mySlot = slot == 255 ? -1 : (int)slot;
			m_joined = true;
			m_joining = false;	// (the state shows JOINED once the setup has come: M_SETUP)
			if (m_relays) m_relays->unsubscribe("code");
			rememberKnown(m_joinHostKey, "");
			m_askedAt.erase(m_joinHostKey + ":join"); m_askedAt.erase(m_joinHostKey + ":watch");	// (in: leaving and asking again needs no wait)
			say(m_watch ? "Watching." : "Joined.");
			break;
		}
		case M_SETUP: {
			Setup s;
			if (!readSetup(r, s) || !r.end()) { leaveGame("The host sent invalid data."); return; }
			if (s.slots[0].kind != KIND_PLAYER || s.slots[0].key != m_joinHostKey) { leaveGame("The host sent invalid data."); return; }
			if (!m_watch && (m_mySlot < 1 || s.slots[m_mySlot].key != g_id.keyHex)) { leaveGame("The host removed you from the game."); return; }
			m_setup = s;
			if (m_joined && m_state == JOINING) m_state = JOINED;
			for (const SetupSlot &sl : s.slots) if (sl.kind == KIND_PLAYER) rememberKnown(sl.key, sl.name);
			m_snapDirty = true;
			break;
		}
		case M_CHAT: {
			uint8_t author[32], sig[64];
			r.bytes(author, 32);
			const uint32_t counter = r.u32();
			const std::string text = r.str(255);
			r.bytes(sig, 64);
			if (!r.end()) { leaveGame("The host sent invalid data."); return; }
			const std::string key = Crypto::toHex(author, 32);
			std::string name;
			for (const SetupSlot &sl : m_setup.slots) if (sl.kind == KIND_PLAYER && sl.key == key) name = sl.name;
			for (auto &o : m_setup.observers) if (o.second == key) name = o.first;
			if (name.empty()) return;
			uint8_t h[32];
			const std::string signedText = "generals-terminal/chat/1" + m_joinGameId + std::to_string(counter) + text;
			Crypto::sha256(signedText.data(), signedText.size(), h);
			if (!Crypto::schnorrVerify(author, h, sig)) { leaveGame("The host sent invalid data."); return; }	// (plan 6.2: chat can't be forged)
			auto seen = m_chatSeen.find(key);
			if (seen != m_chatSeen.end() && counter <= seen->second) return;
			m_chatSeen[key] = counter;
			m_chat.push_back(name + ": " + sanitizeText(text, MAX_TEXT));
			if (m_chat.size() > 50) m_chat.erase(m_chat.begin());
			m_snapDirty = true;
			break;
		}
		case M_BYE: {
			const std::string why = sanitizeText(r.str(255), 80);
			if (m_inMatch) endMatch("host left");
			else leaveGame(why.empty() || why == "left" ? "The host left." : why);
			break;
		}
		case M_START: {
			uint8_t id[32];
			r.bytes(id, 32);
			const uint32_t seed = r.u32();
			Setup s;
			if (!readSetup(r, s) || !r.end() || m_starting || m_inMatch) { leaveGame("The host sent invalid data."); return; }
			// the same players, keys and slots as the setup we saw (plan 6.2: a wrong key -> refuse)
			for (int i = 0; i < 8; ++i)
				if (s.slots[i].kind != m_setup.slots[i].kind || s.slots[i].key != m_setup.slots[i].key) { leaveGame("The host changed the players at the start: refused."); return; }
			memcpy(m_matchId, id, 32);
			m_seed = seed;
			m_matchSetup = s;
			m_startSigs.clear();
			startHash();
			m_starting = true;
			m_state = STARTING;
			if (!m_watch) {
				uint8_t sig[64];
				if (!Crypto::schnorrSign(g_id.secret, m_startHash.data(), sig)) { leaveGame("Signing failed."); return; }
				m_startSigs[m_mySlot] = std::vector<uint8_t>(sig, sig + 64);
				W w; w.u8(M_SIG); w.u8((uint32_t)m_mySlot); w.bytes(sig, 64);
				sendTo(m_hostTid, w);
			}
			m_snapDirty = true;
			break;
		}
		case M_SIG: {
			const uint32_t slot = r.u8();
			uint8_t sig[64];
			r.bytes(sig, 64);
			if (!r.end() || !m_starting || slot > 7) { leaveGame("The host sent invalid data."); return; }
			if (!verifyStartSig((int)slot, sig)) { leaveGame("A signature at the start did not check out: refused."); return; }
			m_startSigs[(int)slot] = std::vector<uint8_t>(sig, sig + 64);
			break;
		}
		case M_GO: {
			if (!r.end() || !m_starting) { leaveGame("The host sent invalid data."); return; }
			// every player must have signed, and we checked each signature ourselves
			for (int i = 0; i < 8; ++i)
				if (m_matchSetup.slots[i].kind == KIND_PLAYER && !m_startSigs.count(i)) { leaveGame("Not every player signed the start: refused."); return; }
			m_starting = false;
			m_inMatch = true;
			m_state = IN_MATCH;
			for (SeqWindow &w : m_seen) w = SeqWindow();
			m_perFrame.clear();
			{
				std::lock_guard<std::mutex> g(m_lock);
				memcpy(m_start.matchId, m_matchId, 32);
				m_start.seed = m_seed;
				m_start.setup = m_matchSetup;
				m_start.localSlot = m_watch ? -1 : m_mySlot;
				m_start.observer = m_watch;
				for (int i = 0; i < 8; ++i) m_start.startSigs[i] = m_startSigs.count(i) ? Crypto::toHex(m_startSigs[i].data(), 64) : std::string();
				m_reported = false;
				m_haveStart = true;
				m_problem.clear(); m_departed.clear();
				m_in.clear(); m_out.clear();
			}
			m_snapDirty = true;
			break;
		}
		case M_CMDS:
			if (!m_inMatch || m_watch) { leaveGame("The host sent invalid data."); return; }
			onCmds(m_hostTid, r, true);
			break;
		case M_OBSERVE:
		case M_FRAME:
			if (!m_inMatch || !m_watch) { leaveGame("The host sent invalid data."); return; }
			onCmds(m_hostTid, r, true);	// (the observer's stream: same checks; see onCmds)
			break;
		case M_END: endMatch(sanitizeText(r.str(255), 64)); break;
		case M_LEFT: {
			const uint32_t slot = r.u8();
			if (!m_inMatch || !r.end() || slot < 1 || slot > 7) { leaveGame("The host sent invalid data."); return; }
			std::lock_guard<std::mutex> g(m_lock);
			m_departed.push_back({(int)slot, m_matchSetup.slots[slot].name});
			break;
		}
		default: leaveGame("The host sent invalid data."); return;
	}
}

// ================================================================ 7. the match
bool Engine::slotKey(int slot, uint8_t out[32]) const
{
	if (slot < 0 || slot > 7) return false;
	const SetupSlot &sl = m_matchSetup.slots[slot];
	return sl.kind == KIND_PLAYER && Crypto::fromHex(sl.key, out, 32);
}

void Engine::startHash()
{
	m_startHash.assign(32, 0);
	startHashOf(m_matchId, m_seed, m_matchSetup, m_startHash.data());
}

bool Engine::verifyStartSig(int slot, const uint8_t sig[64])
{
	uint8_t key[32];
	return slotKey(slot, key) && m_startHash.size() == 32 && Crypto::schnorrVerify(key, m_startHash.data(), sig);
}

void Engine::doStart(const Setup &resolved)
{
	if (!m_hosting || m_starting || m_inMatch) return;
	for (int i = 0; i < 8; ++i) if (m_setup.slots[i].kind == KIND_OPEN) { say("Fill or close every open slot first."); return; }
	for (auto &pe : m_peers) if (!pe.second.observer && !pe.second.helloed) { say("A player is still connecting."); return; }
	m_matchSetup = m_setup;
	for (int i = 0; i < 8; ++i)
		if (m_matchSetup.slots[i].army == 0 && resolved.slots[i].army >= 1 && resolved.slots[i].army <= 3)
			m_matchSetup.slots[i].army = resolved.slots[i].army;
	if (!Crypto::random(m_matchId, 32) || !Crypto::random(&m_seed, 4)) { say("The random number generator failed."); return; }
	m_seed &= 0x7fffffff;
	startHash();
	m_startSigs.clear();
	uint8_t sig[64];
	if (!Crypto::schnorrSign(g_id.secret, m_startHash.data(), sig)) return;
	m_startSigs[0] = std::vector<uint8_t>(sig, sig + 64);
	W w; w.u8(M_START); w.bytes(m_matchId, 32); w.u32(m_seed); writeSetup(w, m_matchSetup);
	for (auto &pe : m_peers) if (pe.second.helloed) sendTo(pe.first, w);
	W s; s.u8(M_SIG); s.u8(0); s.bytes(sig, 64);
	for (auto &pe : m_peers) if (pe.second.helloed) sendTo(pe.first, s);
	m_starting = true;
	m_state = STARTING;
	say("Starting: every player signs the start...");
	maybeGo();
}

void Engine::maybeGo()
{
	if (!m_hosting || !m_starting) return;
	for (int i = 0; i < 8; ++i)
		if (m_matchSetup.slots[i].kind == KIND_PLAYER && !m_startSigs.count(i)) return;
	W w; w.u8(M_GO);
	for (auto &pe : m_peers) if (pe.second.helloed) sendTo(pe.first, w);
	m_starting = false;
	m_inMatch = true;
	m_matchStartedAt = unixTime();
	m_state = IN_MATCH;
	for (SeqWindow &w : m_seen) w = SeqWindow();
	m_perFrame.clear();
	m_obsLog.clear(); m_obsLogBytes = 0; m_obsSent.clear();
	for (auto &pe : m_peers) if (pe.second.observer && pe.second.helloed) m_obsSent[pe.first] = ObsCursor();
	m_hostFrame = 0;
	{
		std::lock_guard<std::mutex> g(m_lock);
		memcpy(m_start.matchId, m_matchId, 32);
		m_start.seed = m_seed;
		m_start.setup = m_matchSetup;
		m_start.localSlot = 0;
		m_start.observer = false;
		for (int i = 0; i < 8; ++i) m_start.startSigs[i] = m_startSigs.count(i) ? Crypto::toHex(m_startSigs[i].data(), 64) : std::string();
		m_reported = false;
		m_haveStart = true;
		m_problem.clear(); m_departed.clear();
		m_in.clear(); m_out.clear();
	}
	publishCard();	// (status: in a match; observers can still come)
	m_snapDirty = true;
}

/// Checks a command from another player (plan 5.3, 5.4, 8.2): who made it (signature against
/// the slot table), whether that player may send this type, its sequence number, and the
/// per-frame limit. `viaHost`: it came through the host (on joiners and observers). `passOn`: the
/// host only passes it on to another player, who checks its number and the per-frame limit (a
/// command for two players is sent twice with one number: the host would take the second for a
/// replay)
static bool checkCommand(Engine &e, WireCmd &c, int sessionSlot, bool viaHost, std::string &why, bool passOn = false)
{
	uint8_t key[32];
	if (!e.slotKey(c.slot, key)) { why = "no such player"; return false; }
	if (!viaHost && c.slot != sessionSlot) { why = "a command for another player"; return false; }
	if (c.type == W_KEEPALIVE) return true;	// (empty; the only unsigned type)
	if (!c.signedBy || !verify(e.m_matchId, key, c)) { why = "bad signature"; return false; }
	if (!allowedType(c.type, c.slot == 0)) { why = "not allowed from this player"; return false; }
	if ((c.type == W_RUNAHEADMETRICS || c.type == W_FRAMERESENDREQUEST) && viaHost) { why = "relayed host-only data"; return false; }
	if (passOn) return true;
	// a command arrives once: a window of the last 4096 sequence numbers per player (commands can
	// arrive slightly out of order, when the host passes some on directly and the engine relays
	// others)
	if (!e.m_seen[c.slot].fresh(c.seq)) { why = "replayed"; return false; }
	if (c.type == W_GAMECOMMAND) {
		int &n = e.m_perFrame[{c.slot, c.frame}];
		if (++n > MAX_COMMANDS_PER_FRAME) { why = "too many commands in a frame"; return false; }
		if (e.m_perFrame.size() > 4096) e.m_perFrame.clear();
	}
	return true;
}

void Engine::onCmds(int fromTid, R &r, bool fromHost)
{
	// M_CMDS: u8 destination, u16 count, commands; M_OBSERVE: u16 count, commands; M_FRAME: u32
	const uint8_t type = r.p[0];
	if (type == M_FRAME) {
		const uint32_t f = r.u32();
		if (!r.end()) { leaveGame("The host sent invalid data."); return; }
		std::lock_guard<std::mutex> g(m_lock);
		WireCmd seal;
		seal.type = 0;	// (a frame marker for the observer's replay: type 0, frame f)
		seal.frame = f;
		m_in.push_back(seal);
		return;
	}
	int dest = -1;
	if (type == M_CMDS) dest = (int)r.u8();
	const uint32_t n = r.u16();
	if (!r.ok || n > 512 || (type == M_CMDS && dest > 7)) { if (fromHost) leaveGame("The host sent invalid data."); else dropPeer(fromTid, "protocol"); return; }
	const int sessionSlot = fromHost ? -1 : m_peers[fromTid].slot;
	const bool passOn = m_hosting && dest != 0 && dest >= 0;	// (for another player: checked there too)
	std::vector<WireCmd> ok;
	ok.reserve(n);
	size_t pos = r.pos;
	for (uint32_t i = 0; i < n; ++i) {
		WireCmd c;
		std::string why;
		if (!decode(r.p, r.n, pos, c, why) || !checkCommand(*this, c, sessionSlot, fromHost, why, passOn)) {
			// a shape or signature failure: the sender sent what a correct game never sends (plan 8.2)
			if (!fromHost) { say(m_peers[fromTid].name + " sent invalid data (" + why + "): disconnected."); dropPeer(fromTid, "invalid data"); }
			else if (c.signedBy && c.slot != 0) endMatch(m_matchSetup.slots[c.slot].name + " sent invalid data");
			else endMatch("host sent invalid data");
			return;
		}
		ok.push_back(c);
	}
	if (pos != r.n) { if (fromHost) endMatch("host sent invalid data"); else dropPeer(fromTid, "protocol"); return; }
	// the host passes on commands meant for another player (direct sends, plan 6.1)
	if (m_hosting && dest != 0 && dest >= 0) {
		for (auto &pe : m_peers)
			if (!pe.second.observer && pe.second.slot == dest) {
				W w; w.u8(M_CMDS); w.u8((uint32_t)dest); w.u16((uint32_t)ok.size());
				for (const WireCmd &c : ok) encode(c, w.v);
				sendTo(pe.first, w);
			}
		return;
	}
	std::lock_guard<std::mutex> g(m_lock);
	for (WireCmd &c : ok) {
		if (m_in.size() > 65536) break;
		m_in.push_back(c);
		if (m_hosting && (c.type == W_GAMECOMMAND || c.type == W_PLAYERLEAVE || c.type == W_DESTROYPLAYER)) {
			logForObservers(c);
		}
	}
}

void Engine::flushOut()
{
	std::deque<std::pair<int, WireCmd>> out;
	uint32_t hostFrame = 0;
	{
		std::lock_guard<std::mutex> g(m_lock);
		out.swap(m_out);
		hostFrame = m_hostFrame;
	}
	if (!m_inMatch || out.empty()) { if (m_inMatch && m_hosting) feedObservers(); return; }
	// one message per destination
	std::map<int, std::vector<const WireCmd *>> byDest;
	for (auto &d : out) byDest[d.first].push_back(&d.second);
	for (auto &kv : byDest) {
		W w; w.u8(M_CMDS); w.u8((uint32_t)kv.first); w.u16((uint32_t)kv.second.size());
		for (const WireCmd *c : kv.second) encode(*c, w.v);
		if (m_hosting) {
			for (auto &pe : m_peers) if (!pe.second.observer && pe.second.slot == kv.first) sendTo(pe.first, w);
		} else if (m_hostTid) sendTo(m_hostTid, w);
	}
	if (m_hosting) {
		for (auto &d : out)
			if (d.second.slot == 0 && (d.second.type == W_GAMECOMMAND || d.second.type == W_DESTROYPLAYER)) {
				// (the host's own commands, once: they go to several players)
				bool dup = false;
				for (auto it = m_obsLog.rbegin(); it != m_obsLog.rend() && it->slot == 0; ++it) if (it->seq == d.second.seq) { dup = true; break; }
				if (!dup) logForObservers(d.second);
			}
		feedObservers();
	}
	(void)hostFrame;
}

void Engine::feedObservers()
{
	if (m_obsSent.empty()) return;
	uint32_t hostFrame;
	{ std::lock_guard<std::mutex> g(m_lock); hostFrame = m_hostFrame; }
	if (hostFrame < (uint32_t)OBSERVER_DELAY_FRAMES) return;
	const uint32_t visible = hostFrame - OBSERVER_DELAY_FRAMES;	// the host enforces the delay (plan 9)
	for (auto &os : m_obsSent) {
		if (!m_peers.count(os.first)) continue;
		size_t &i = os.second.next;
		W w; w.u8(M_OBSERVE);
		const size_t countAt = w.v.size();
		w.u16(0);
		uint32_t n = 0;
		// (the log is in arrival order, nearly but not exactly by frame: everything up to the
		// visible frame goes, and the frame sealed is the last one the observer has all of)
		uint32_t sealed = visible;
		while (i < m_obsLog.size() && n < 64) {
			if (m_obsLog[i].frame > visible) break;
			w.v.insert(w.v.end(), m_obsLog[i].bytes.begin(), m_obsLog[i].bytes.end());
			++i; ++n;
		}
		for (size_t k = i; k < m_obsLog.size() && m_obsLog[k].frame <= visible + 900; ++k)	// (out of order by the run-ahead at most)
			if (m_obsLog[k].frame <= sealed) sealed = m_obsLog[k].frame ? m_obsLog[k].frame - 1 : 0;
		if (n) { w.v[countAt] = (uint8_t)n; w.v[countAt + 1] = (uint8_t)(n >> 8); sendTo(os.first, w); }
		if (n < 64 && sealed > os.second.sealedSent) {
			os.second.sealedSent = sealed;
			W f; f.u8(M_FRAME); f.u32(sealed);
			sendTo(os.first, f);
		}
	}
}

void Engine::endMatch(const std::string &reason)
{
	{
		std::lock_guard<std::mutex> g(m_lock);
		if (m_problem.empty()) m_problem = reason.empty() ? "the match ended" : reason;
	}
	if (m_hosting && m_inMatch) {
		W w; w.u8(M_END); w.str(reason);
		for (auto &pe : m_peers) if (pe.second.helloed) sendTo(pe.first, w);
	}
	m_snapDirty = true;
}

// ---------------------------------------------------------------- Service Record
void Engine::loadRecords()
{
	std::ifstream f(recordsFile(), std::ios::binary);
	std::string line;
	size_t mine = 0;
	while (std::getline(f, line) && m_records.size() < RECORDS_MAX) {
		if (line.empty() || line[0] != '{' || line.size() > 16384) continue;
		Json j;
		NostrEvent ev;
		if (!Json::parse(line, j, 8192) || !NostrEvent::fromJson(j, ev, 4096) || !ev.verify()) continue;	// (each one checked again: the file is only a copy)
		if (!addRecord(ev, false)) continue;
		// our own, of the last 30 days: sent again this session (a relay may have lost them)
		if (ev.pubkey == g_id.keyHex && ev.created_at > unixTime() - 30 * 86400) { m_republish.push_back(ev.id); ++mine; }
	}
	while (m_republish.size() > 100) m_republish.pop_front();
	trace("records: " + std::to_string(m_records.size()) + " from the file, " + std::to_string(mine) + " ours");
}

bool Engine::addRecord(const NostrEvent &ev, bool save)
{
	if (m_records.count(ev.id) || m_records.size() >= RECORDS_MAX) return false;
	ServiceRecord::Statement st;
	if (!readRecord(ev, st)) return false;
	m_records[ev.id] = ev;
	m_statements.push_back(st);
	m_recordsChanged = true;
	if (save) {
		std::ofstream f(recordsFile(), std::ios::binary | std::ios::app);
		f << ev.toJson().dump() << "\n";
	}
	return true;
}

void Engine::sendRecords()
{
	std::deque<std::string> out;
	{
		std::lock_guard<std::mutex> g(m_lock);
		out.swap(m_recordOut);
	}
	for (const std::string &content : out) {
		NostrEvent ev;
		ev.kind = KIND_RECORD;
		ev.tags = {{"t", APP_TAG}};
		ev.content = content;
		if (!ev.sign(g_id.secret, POW_RECORD, 10000)) { trace("record: signing failed"); continue; }
		addRecord(ev, true);
		if (m_relays) m_relays->publish(ev);
		trace("record out " + ev.id.substr(0, 8));
	}
	// our earlier statements, again: one a second once a relay is connected
	if (!m_republish.empty() && m_relays && m_relays->connectedCount() > 0 && nowMs() - m_lastRepublish >= 1000) {
		m_lastRepublish = nowMs();
		auto it = m_records.find(m_republish.front());
		m_republish.pop_front();
		if (it != m_records.end()) m_relays->publish(it->second);
	}
}

void Engine::countRecords()
{
	if (!m_recordsChanged || nowMs() - m_lastCount < 1000) return;
	m_recordsChanged = false;
	m_lastCount = nowMs();
	auto counted = std::make_shared<const std::map<std::string, ServiceRecord::Record>>(ServiceRecord::compute(m_statements));
	{
		std::lock_guard<std::mutex> g(m_lock);
		m_service = counted;
	}
	m_snapDirty = true;
}

} // namespace

// ================================================================ the public calls
static Engine *engine()
{
	return g_engine;
}

std::string g_failMessage;	// why the last GO ONLINE failed (under g_engineMutex)

bool goOnline(const std::string &name)
{
	std::lock_guard<std::mutex> g(g_engineMutex);
	if (g_engine) return true;
	std::string error;
	if ((!g_id.loaded && !loadIdentity(error)) || !computeContentHash(error)) {
		g_failMessage = error.empty() ? "Online play could not start." : error;
		return false;
	}
	g_failMessage.clear();
	g_engine = new Engine(sanitize(name, NAME_LEN));
	g_engine->m_thread = std::thread([] { g_engine->run(); });
	return true;
}

void goOffline()
{
	Engine *e;
	{
		std::lock_guard<std::mutex> g(g_engineMutex);
		e = g_engine;
		if (!e) return;
	}
	e->m_stop = true;
	e->m_signCv.notify_all();
	if (e->m_thread.joinable()) e->m_thread.join();
	std::lock_guard<std::mutex> g(g_engineMutex);
	delete e;
	g_engine = nullptr;
}

bool isOnline() { std::lock_guard<std::mutex> g(g_engineMutex); return g_engine != nullptr; }
int watcherCount() { std::lock_guard<std::mutex> g(g_engineMutex); if (!g_engine) return -1; std::lock_guard<std::mutex> h(g_engine->m_lock); return g_engine->m_snap.state == IN_MATCH ? g_engine->m_snap.watchers : -1; }
std::string publicIp() { std::lock_guard<std::mutex> g(g_engineMutex); if (!g_engine) return std::string(); std::lock_guard<std::mutex> h(g_engine->m_lock); return g_engine->m_snap.publicIp; }

Snapshot snapshot()
{
	std::lock_guard<std::mutex> g(g_engineMutex);
	if (!g_engine) {
		Snapshot s;
		if (!g_failMessage.empty()) { s.state = FAILED; s.message = g_failMessage; }
		return s;
	}
	std::lock_guard<std::mutex> h(g_engine->m_lock);
	return g_engine->m_snap;
}

void setIdle(bool idle) { std::lock_guard<std::mutex> g(g_engineMutex); if (Engine *e = g_engine) e->post([e, idle] { e->m_userIdle = idle; }); }
void setName(const std::string &name) { const std::string n = sanitize(name, NAME_LEN); std::lock_guard<std::mutex> g(g_engineMutex); if (Engine *e = g_engine) e->post([e, n] { e->m_name = n; e->publishPresence(); }); }
void host(const Setup &setup, bool privateGame) { std::lock_guard<std::mutex> g(g_engineMutex); if (Engine *e = g_engine) e->post([e, setup, privateGame] { e->doHost(setup, privateGame); }); }
void updateSetup(const Setup &setup)
{
	std::lock_guard<std::mutex> g(g_engineMutex);
	if (Engine *e = g_engine) e->post([e, setup] {
		if (!e->m_hosting || e->m_starting || e->m_inMatch) return;
		// the host decides the map, the options and AI / open / closed slots; players keep their own
		Setup s = setup;
		s.observers = e->m_setup.observers;
		for (int i = 0; i < 8; ++i) {
			const SetupSlot &cur = e->m_setup.slots[i];
			if (cur.kind == KIND_PLAYER && i != 0) {
				if (s.slots[i].kind == KIND_OPEN || s.slots[i].kind == KIND_CLOSED) {
					// the host removes this player
					for (auto &pe : e->m_peers) if (pe.second.slot == i) { e->dropPeer(pe.first, "The host removed you from the game."); break; }
					continue;
				}
				s.slots[i] = cur;
			} else if (s.slots[i].kind == KIND_PLAYER && i != 0) s.slots[i] = cur;	// (only a joiner makes a player slot)
		}
		s.slots[0].kind = KIND_PLAYER; s.slots[0].name = e->m_name; s.slots[0].key = g_id.keyHex;
		if (s.maxObservers > MAX_OBSERVERS) s.maxObservers = MAX_OBSERVERS;
		if (!(s == e->m_setup)) { e->m_setup = s; e->broadcastSetup(); }
	});
}
void join(const std::string &gameId, bool watch) { std::lock_guard<std::mutex> g(g_engineMutex); if (Engine *e = g_engine) e->post([e, gameId, watch] { e->doJoin(gameId, watch); }); }
void joinCode(const std::string &code, bool watch) { std::lock_guard<std::mutex> g(g_engineMutex); if (Engine *e = g_engine) e->post([e, code, watch] { e->doJoinCode(code, watch); }); }
void accept(int requestId) { std::lock_guard<std::mutex> g(g_engineMutex); if (Engine *e = g_engine) e->post([e, requestId] { e->doAccept(requestId); }); }
void decline(int requestId) { std::lock_guard<std::mutex> g(g_engineMutex); if (Engine *e = g_engine) e->post([e, requestId] { e->doDecline(requestId); }); }
void setAutoAccept(bool on) { std::lock_guard<std::mutex> g(g_engineMutex); if (Engine *e = g_engine) e->post([e, on] { e->m_autoAccept = on; e->m_snapDirty = true; }); }
void setMyChoices(uint8_t army, int8_t color, uint8_t team, uint8_t start)
{
	std::lock_guard<std::mutex> g(g_engineMutex);
	if (Engine *e = g_engine) e->post([e, army, color, team, start] {
		if (!e->m_joined || e->m_watch || !e->m_hostTid) return;
		W w; w.u8(M_CHOICES); w.u8(army); w.u8((uint8_t)color); w.u8(team); w.u8(start);
		e->sendTo(e->m_hostTid, w);
	});
}
void chat(const std::string &text)
{
	const std::string t = sanitizeText(text, MAX_TEXT);
	if (t.empty()) return;
	std::lock_guard<std::mutex> g(g_engineMutex);
	if (Engine *e = g_engine) e->post([e, t] {
		const std::string game = e->m_hosting ? e->m_gameId : e->m_joinGameId;
		if (game.empty()) return;
		const uint32_t counter = ++e->m_chatCounter;
		uint8_t h[32], sig[64];
		const std::string signedText = "generals-terminal/chat/1" + game + std::to_string(counter) + t;
		Crypto::sha256(signedText.data(), signedText.size(), h);
		if (!Crypto::schnorrSign(g_id.secret, h, sig)) return;
		W w; w.u8(M_CHAT); w.bytes(g_id.pub, 32); w.u32(counter); w.str(t); w.bytes(sig, 64);
		if (e->m_hosting) {
			for (auto &pe : e->m_peers) if (pe.second.helloed) e->sendTo(pe.first, w);
		} else if (e->m_hostTid) e->sendTo(e->m_hostTid, w);
		e->m_chat.push_back(e->m_name + ": " + t);
		if (e->m_chat.size() > 50) e->m_chat.erase(e->m_chat.begin());
		e->m_snapDirty = true;
	});
}
void answerPortMapping(bool yes) { std::lock_guard<std::mutex> g(g_engineMutex); if (Engine *e = g_engine) e->post([e, yes] { e->answerMapping(yes); }); }
void answerPermanentMapping(bool yes) { std::lock_guard<std::mutex> g(g_engineMutex); if (Engine *e = g_engine) e->post([e, yes] { e->answerPermanent(yes); }); }
void leave() { std::lock_guard<std::mutex> g(g_engineMutex); if (Engine *e = g_engine) e->post([e] { e->leaveGame(""); }); }
void start(const Setup &resolved) { std::lock_guard<std::mutex> g(g_engineMutex); if (Engine *e = g_engine) e->post([e, resolved] { e->doStart(resolved); }); }
void mapMismatch() { std::lock_guard<std::mutex> g(g_engineMutex); if (Engine *e = g_engine) e->post([e] { e->leaveGame("You don't have the same map as the host (a different version?)."); }); }

// ---------------------------------------------------------------- the match, main thread
static uint64_t g_seq = 0;

bool takeMatchStart(MatchStart &out)
{
	std::lock_guard<std::mutex> g(g_engineMutex);
	if (!g_engine) return false;
	std::lock_guard<std::mutex> h(g_engine->m_lock);
	if (!g_engine->m_haveStart) return false;
	g_engine->m_haveStart = false;
	out = g_engine->m_start;
	g_seq = 0;
	return true;
}

void matchSend(int destSlot, WireCmd &cmd)
{
	std::lock_guard<std::mutex> g(g_engineMutex);
	Engine *e = g_engine;
	if (!e || destSlot < 0 || destSlot > 7) return;
	uint8_t matchId[32];
	{
		std::lock_guard<std::mutex> h(e->m_lock);
		memcpy(matchId, e->m_start.matchId, 32);
	}
	if (!cmd.signedBy && cmd.type != W_KEEPALIVE) {
		// made here: our next sequence number, signed (plan 6.2)
		cmd.seq = ++g_seq;
		if (!sign(matchId, g_id.secret, cmd)) return;
	}
	std::lock_guard<std::mutex> h(e->m_lock);
	if (e->m_out.size() < 65536) e->m_out.push_back({destSlot, cmd});
}

bool matchReceive(WireCmd &cmd)
{
	std::lock_guard<std::mutex> g(g_engineMutex);
	if (!g_engine) return false;
	std::lock_guard<std::mutex> h(g_engine->m_lock);
	if (g_engine->m_in.empty()) return false;
	cmd = g_engine->m_in.front();
	g_engine->m_in.pop_front();
	return true;
}

void matchFrame(uint32_t frame)
{
	std::lock_guard<std::mutex> g(g_engineMutex);
	if (!g_engine) return;
	std::lock_guard<std::mutex> h(g_engine->m_lock);
	g_engine->m_hostFrame = frame;
}

bool takeDeparture(int &slot, std::string &name)
{
	std::lock_guard<std::mutex> g(g_engineMutex);
	if (!g_engine) return false;
	std::lock_guard<std::mutex> h(g_engine->m_lock);
	if (g_engine->m_departed.empty()) return false;
	slot = g_engine->m_departed.front().first;
	name = g_engine->m_departed.front().second;
	g_engine->m_departed.pop_front();
	return true;
}

std::string matchProblem()
{
	std::lock_guard<std::mutex> g(g_engineMutex);
	if (!g_engine) return "offline";
	std::lock_guard<std::mutex> h(g_engine->m_lock);
	return g_engine->m_problem;
}

void reportResult(ServiceRecord::Status status, const std::vector<int> &leftAlive)
{
	std::lock_guard<std::mutex> g(g_engineMutex);
	Engine *e = g_engine;
	if (!e || status == ServiceRecord::ST_NONE) return;
	std::lock_guard<std::mutex> h(e->m_lock);
	const MatchStart &ms = e->m_start;
	if (e->m_reported || ms.observer || ms.localSlot < 0 || ms.localSlot > 7) return;
	e->m_reported = true;
	// only matches with human opponents count (together against the computer: not)
	bool opposed = false;
	for (int i = 0; i < 8; ++i) {
		const SetupSlot &a = ms.setup.slots[i];
		if (a.kind != KIND_PLAYER) continue;
		if (ms.startSigs[i].size() != 128) return;
		for (int j = i + 1; j < 8; ++j)
			if (ms.setup.slots[j].kind == KIND_PLAYER && (a.team == 0 || a.team != ms.setup.slots[j].team)) opposed = true;
	}
	if (!opposed) return;
	e->m_recordOut.push_back(recordContent(ms, status, leftAlive));
}

ServiceRecord::Record serviceRecord(const std::string &key)
{
	std::lock_guard<std::mutex> g(g_engineMutex);
	if (!g_engine) return ServiceRecord::Record();
	std::lock_guard<std::mutex> h(g_engine->m_lock);
	if (!g_engine->m_service) return ServiceRecord::Record();
	auto it = g_engine->m_service->find(key);
	return it == g_engine->m_service->end() ? ServiceRecord::Record() : it->second;
}

void matchEnded()
{
	std::lock_guard<std::mutex> g(g_engineMutex);
	if (Engine *e = g_engine) e->post([e] {
		const bool host = e->m_hosting;
		e->m_inMatch = false;
		if (host) {
			e->leaveGame("The match is over.");
		} else e->leaveGame("The match is over.");
	});
}

} // namespace Online

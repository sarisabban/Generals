#include "compat.h"
/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pwire.cpp: see p2pwire.h.
**
**	Layout of one command (little-endian):
**	  u8 type, u8 slot, u8 relay, u8 flags (bit 0: signed), u16 id, u32 frame, u64 seq,
**	  the fields of its type (below), then the 64-byte signature if signed.
**	  FRAMEINFO       u16 count
**	  GAMECOMMAND     i32 gameType, u8 argCount, then per argument: u8 type + its value
**	                  (INT/BOOL/OBJECT/DRAWABLE/TEAM/TIMESTAMP i32; WIDECHAR u16; REAL f32;
**	                  LOCATION 3 f32; PIXEL 2 i32; REGION 4 i32)
**	  PLAYERLEAVE     u8 slot
**	  RUNAHEADMETRICS f32 latency, i32 fps
**	  RUNAHEAD        u16 runAhead, u8 frameRate
**	  DESTROYPLAYER   u32 player index
**	  CHAT            i32 player mask, u8 length, u16 characters
**	  DISCONNECTCHAT  u8 length, u16 characters
**	  PROGRESS        u8 percent
**	  DISCONNECTPLAYER, DISCONNECTVOTE  u8 slot, u32 frame
**	  DISCONNECTFRAME, DISCONNECTSCREENOFF, FRAMERESENDREQUEST  u32 frame
**	  others          nothing
*/
#include "p2pwire.h"
#include "p2pcrypto.h"

#include "prerts.h"
#include "messagestream.h"
#include "gametype.h"
#include "gamecommon.h"

#include <cmath>
#include <cstring>

namespace P2P {

static_assert(A_WIDECHAR == ARGUMENTDATATYPE_WIDECHAR && A_LOCATION == ARGUMENTDATATYPE_LOCATION,
	"argument types must match the engine's");

// ---------------------------------------------------------------- the allowed game messages (plan 8.3)
// The shape of each: I int, R real, B bool, O object, L location, W wide character. A shape
// ending in '*' repeats its last letter: "B O*" with min/max counts for the repeated part.
namespace {
struct Shape { int type; const char *args; int minRep; int maxRep; };
const Shape SHAPES[] = {
	{GameMessage::MSG_CREATE_SELECTED_GROUP, "BO*", 1, MAX_SELECTION},
	{GameMessage::MSG_CREATE_SELECTED_GROUP_NO_SOUND, "BO*", 1, MAX_SELECTION},
	{GameMessage::MSG_REMOVE_FROM_SELECTED_GROUP, "O*", 1, MAX_SELECTION},
	{GameMessage::MSG_DESTROY_SELECTED_GROUP, "", 0, 0},
	{GameMessage::MSG_CREATE_TEAM0, "", 0, 0}, {GameMessage::MSG_CREATE_TEAM1, "", 0, 0},
	{GameMessage::MSG_CREATE_TEAM2, "", 0, 0}, {GameMessage::MSG_CREATE_TEAM3, "", 0, 0},
	{GameMessage::MSG_CREATE_TEAM4, "", 0, 0}, {GameMessage::MSG_CREATE_TEAM5, "", 0, 0},
	{GameMessage::MSG_CREATE_TEAM6, "", 0, 0}, {GameMessage::MSG_CREATE_TEAM7, "", 0, 0},
	{GameMessage::MSG_CREATE_TEAM8, "", 0, 0}, {GameMessage::MSG_CREATE_TEAM9, "", 0, 0},
	{GameMessage::MSG_SELECT_TEAM0, "", 0, 0}, {GameMessage::MSG_SELECT_TEAM1, "", 0, 0},
	{GameMessage::MSG_SELECT_TEAM2, "", 0, 0}, {GameMessage::MSG_SELECT_TEAM3, "", 0, 0},
	{GameMessage::MSG_SELECT_TEAM4, "", 0, 0}, {GameMessage::MSG_SELECT_TEAM5, "", 0, 0},
	{GameMessage::MSG_SELECT_TEAM6, "", 0, 0}, {GameMessage::MSG_SELECT_TEAM7, "", 0, 0},
	{GameMessage::MSG_SELECT_TEAM8, "", 0, 0}, {GameMessage::MSG_SELECT_TEAM9, "", 0, 0},
	{GameMessage::MSG_ADD_TEAM0, "", 0, 0}, {GameMessage::MSG_ADD_TEAM1, "", 0, 0},
	{GameMessage::MSG_ADD_TEAM2, "", 0, 0}, {GameMessage::MSG_ADD_TEAM3, "", 0, 0},
	{GameMessage::MSG_ADD_TEAM4, "", 0, 0}, {GameMessage::MSG_ADD_TEAM5, "", 0, 0},
	{GameMessage::MSG_ADD_TEAM6, "", 0, 0}, {GameMessage::MSG_ADD_TEAM7, "", 0, 0},
	{GameMessage::MSG_ADD_TEAM8, "", 0, 0}, {GameMessage::MSG_ADD_TEAM9, "", 0, 0},
	{GameMessage::MSG_DO_MOVETO, "L", 0, 0}, {GameMessage::MSG_DO_ATTACKMOVETO, "L", 0, 0},
	{GameMessage::MSG_DO_FORCEMOVETO, "L", 0, 0}, {GameMessage::MSG_ADD_WAYPOINT, "L", 0, 0},
	{GameMessage::MSG_DO_SALVAGE, "L", 0, 0}, {GameMessage::MSG_COMBATDROP_AT_LOCATION, "L", 0, 0},
	{GameMessage::MSG_DO_FORCE_ATTACK_GROUND, "L", 0, 0}, {GameMessage::MSG_PLACE_BEACON, "L", 0, 0},
	{GameMessage::MSG_DO_ATTACK_OBJECT, "O", 0, 0}, {GameMessage::MSG_DO_FORCE_ATTACK_OBJECT, "O", 0, 0},
	{GameMessage::MSG_GET_REPAIRED, "O", 0, 0}, {GameMessage::MSG_DOCK, "O", 0, 0},
	{GameMessage::MSG_GET_HEALED, "O", 0, 0}, {GameMessage::MSG_DO_REPAIR, "O", 0, 0},
	{GameMessage::MSG_RESUME_CONSTRUCTION, "O", 0, 0}, {GameMessage::MSG_COMBATDROP_AT_OBJECT, "O", 0, 0},
	{GameMessage::MSG_EXIT, "O", 0, 0}, {GameMessage::MSG_ENTER, "OO", 0, 0},
	{GameMessage::MSG_DO_STOP, "", 0, 0}, {GameMessage::MSG_DO_SCATTER, "", 0, 0},
	{GameMessage::MSG_CREATE_FORMATION, "", 0, 0}, {GameMessage::MSG_DO_CHEER, "", 0, 0},
	{GameMessage::MSG_EVACUATE, "", 0, 0}, {GameMessage::MSG_EXECUTE_RAILED_TRANSPORT, "", 0, 0},
	{GameMessage::MSG_INTERNET_HACK, "", 0, 0}, {GameMessage::MSG_SELL, "", 0, 0},
	{GameMessage::MSG_TOGGLE_OVERCHARGE, "", 0, 0}, {GameMessage::MSG_SET_MINE_CLEARING_DETAIL, "", 0, 0},
	{GameMessage::MSG_DOZER_CANCEL_CONSTRUCT, "", 0, 0}, {GameMessage::MSG_REMOVE_BEACON, "", 0, 0},
	{GameMessage::MSG_DO_GUARD_POSITION, "LI", 0, 0}, {GameMessage::MSG_DO_GUARD_OBJECT, "OI", 0, 0},
	{GameMessage::MSG_DO_WEAPON, "II", 0, 0}, {GameMessage::MSG_DO_WEAPON_AT_LOCATION, "ILI", 0, 0},
	{GameMessage::MSG_DO_WEAPON_AT_OBJECT, "IOI", 0, 0}, {GameMessage::MSG_SWITCH_WEAPONS, "I", 0, 0},
	{GameMessage::MSG_DO_SPECIAL_POWER, "IIO", 0, 0},
	{GameMessage::MSG_DO_SPECIAL_POWER_AT_LOCATION, "ILROIO", 0, 0},
	{GameMessage::MSG_DO_SPECIAL_POWER_AT_OBJECT, "IOIO", 0, 0},
	{GameMessage::MSG_DO_SPECIAL_POWER_OVERRIDE_DESTINATION, "LIO", 0, 0},
	{GameMessage::MSG_SET_RALLY_POINT, "OL", 0, 0},
	{GameMessage::MSG_PURCHASE_SCIENCE, "I", 0, 0},
	{GameMessage::MSG_QUEUE_UPGRADE, "OI", 0, 0}, {GameMessage::MSG_CANCEL_UPGRADE, "I", 0, 0},
	{GameMessage::MSG_QUEUE_UNIT_CREATE, "II", 0, 0}, {GameMessage::MSG_CANCEL_UNIT_CREATE, "I", 0, 0},
	{GameMessage::MSG_DOZER_CONSTRUCT, "ILR", 0, 0}, {GameMessage::MSG_DOZER_CONSTRUCT_LINE, "ILRL", 0, 0},
	{GameMessage::MSG_SET_BEACON_TEXT, "W*", 0, 64},
	{GameMessage::MSG_LOGIC_CRC, "IB", 0, 0},
	{GameMessage::MSG_SELF_DESTRUCT, "B", 0, 0},
	{GameMessage::MSG_ENABLE_RETALIATION_MODE, "IB", 0, 0},
};

const Shape *shapeOf(int32_t type)
{
	for (const Shape &s : SHAPES) if (s.type == type) return &s;
	return nullptr;
}

uint8_t argLetter(uint8_t t)
{
	switch (t) {
		case A_INT: return 'I'; case A_REAL: return 'R'; case A_BOOL: return 'B'; case A_OBJECT: return 'O';
		case A_LOCATION: return 'L'; case A_WIDECHAR: return 'W'; default: return '?';
	}
}

bool shapeMatches(const WireCmd &c, std::string &why)
{
	const Shape *s = shapeOf(c.gameType);
	if (!s) { why = "game message not allowed"; return false; }
	const char *a = s->args;
	const size_t n = strlen(a);
	const bool rep = n > 0 && a[n - 1] == '*';
	const size_t fixed = rep ? n - 2 : n;	// letters before the repeated one
	if (!rep) {
		if (c.argCount != fixed) { why = "wrong argument count"; return false; }
	} else {
		const int r = (int)c.argCount - (int)fixed;
		if (r < s->minRep || r > s->maxRep) { why = "wrong argument count"; return false; }
	}
	for (int k = 0; k < c.argCount; ++k) {
		const char want = (size_t)k < fixed ? a[k] : a[fixed];
		if (argLetter(c.args[k].type) != (uint8_t)want) { why = "wrong argument type"; return false; }
	}
	// value ranges that don't depend on the game's state
	auto intArg = [&](int k) { return c.args[k].i[0]; };
	switch (c.gameType) {
		case GameMessage::MSG_DO_WEAPON: case GameMessage::MSG_DO_WEAPON_AT_LOCATION:
		case GameMessage::MSG_DO_WEAPON_AT_OBJECT: case GameMessage::MSG_SWITCH_WEAPONS:
			if (intArg(0) < 0 || intArg(0) >= WEAPONSLOT_COUNT) { why = "weapon slot out of range"; return false; }
			break;
		case GameMessage::MSG_DO_GUARD_POSITION: case GameMessage::MSG_DO_GUARD_OBJECT:
			if (intArg(1) < GUARDMODE_NORMAL || intArg(1) > GUARDMODE_GUARD_FLYING_UNITS_ONLY) { why = "guard mode out of range"; return false; }
			break;
		case GameMessage::MSG_ENABLE_RETALIATION_MODE:
			if (intArg(0) < 0 || intArg(0) >= 16) { why = "player index out of range"; return false; }
			break;
		default: break;
	}
	return true;
}

// ---------------------------------------------------------------- byte helpers
struct Out {
	std::vector<uint8_t> &v;
	void u8(uint32_t x) { v.push_back((uint8_t)x); }
	void u16(uint32_t x) { u8(x); u8(x >> 8); }
	void u32(uint32_t x) { u16(x); u16(x >> 16); }
	void u64(uint64_t x) { u32((uint32_t)x); u32((uint32_t)(x >> 32)); }
	void f32(float f) { uint32_t x; memcpy(&x, &f, 4); u32(x); }
	void bytes(const uint8_t *p, size_t n) { v.insert(v.end(), p, p + n); }
};
struct In {
	const uint8_t *p; size_t n; size_t pos; bool ok = true;
	bool need(size_t k) { if (!ok || n - pos < k || pos > n) { ok = false; return false; } return true; }
	uint32_t u8() { if (!need(1)) return 0; return p[pos++]; }
	uint32_t u16() { if (!need(2)) return 0; uint32_t x = p[pos] | (p[pos + 1] << 8); pos += 2; return x; }
	uint32_t u32() { if (!need(4)) return 0; uint32_t x = p[pos] | (p[pos + 1] << 8) | (p[pos + 2] << 16) | ((uint32_t)p[pos + 3] << 24); pos += 4; return x; }
	uint64_t u64() { uint64_t lo = u32(); uint64_t hi = u32(); return lo | (hi << 32); }
	float f32() { uint32_t x = u32(); float f; memcpy(&f, &x, 4); return f; }
};

void encodeArg(Out &o, const WireArg &a)
{
	o.u8(a.type);
	switch (a.type) {
		case A_REAL: o.f32(a.f[0]); break;
		case A_LOCATION: o.f32(a.f[0]); o.f32(a.f[1]); o.f32(a.f[2]); break;
		case A_PIXEL: o.u32((uint32_t)a.i[0]); o.u32((uint32_t)a.i[1]); break;
		case A_REGION: for (int k = 0; k < 4; ++k) o.u32((uint32_t)a.i[k]); break;
		case A_WIDECHAR: o.u16((uint32_t)a.i[0]); break;
		default: o.u32((uint32_t)a.i[0]); break;
	}
}

bool decodeArg(In &in, WireArg &a)
{
	a = WireArg();
	a.type = (uint8_t)in.u8();
	switch (a.type) {
		case A_REAL: a.f[0] = in.f32(); if (!std::isfinite(a.f[0])) return false; break;
		case A_LOCATION:
			for (int k = 0; k < 3; ++k) { a.f[k] = in.f32(); if (!std::isfinite(a.f[k]) || std::fabs(a.f[k]) > 1.0e6f) return false; }
			break;
		case A_PIXEL: a.i[0] = (int32_t)in.u32(); a.i[1] = (int32_t)in.u32(); break;
		case A_REGION: for (int k = 0; k < 4; ++k) a.i[k] = (int32_t)in.u32(); break;
		case A_WIDECHAR: a.i[0] = (int32_t)in.u16(); break;
		case A_BOOL: a.i[0] = (int32_t)in.u32(); if (a.i[0] != 0 && a.i[0] != 1) return false; break;
		case A_INT: case A_OBJECT: case A_DRAWABLE: case A_TEAM: case A_TIMESTAMP: a.i[0] = (int32_t)in.u32(); break;
		default: return false;
	}
	return in.ok;
}

bool textOk(uint32_t ch)
{
	return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == ' ' || ch == '.' || ch == '_' || ch == '-';
}

void encodeBody(Out &o, const WireCmd &c)
{
	switch (c.type) {
		case W_FRAMEINFO: o.u16(c.count); break;
		case W_GAMECOMMAND:
			o.u32((uint32_t)c.gameType);
			o.u8(c.argCount);
			for (int k = 0; k < c.argCount && k < MAX_ARGS; ++k) encodeArg(o, c.args[k]);
			break;
		case W_PLAYERLEAVE: case W_PROGRESS: o.u8(c.slotArg); break;
		case W_RUNAHEADMETRICS: o.f32(c.latency); o.u32((uint32_t)c.fps); break;
		case W_RUNAHEAD: o.u16(c.runAhead); o.u8(c.frameRate); break;
		case W_DESTROYPLAYER: o.u32(c.u32); break;
		case W_CHAT: o.u32((uint32_t)c.playerMask); // fall through
		case W_DISCONNECTCHAT:
			o.u8(c.textLen);
			for (int k = 0; k < c.textLen && k < MAX_TEXT; ++k) o.u16(c.text[k]);
			break;
		case W_DISCONNECTPLAYER: case W_DISCONNECTVOTE: o.u8(c.slotArg); o.u32(c.u32); break;
		case W_DISCONNECTFRAME: case W_DISCONNECTSCREENOFF: case W_FRAMERESENDREQUEST: o.u32(c.u32); break;
		default: break;
	}
}

void encodeUnsigned(Out &o, const WireCmd &c, bool withRelay)
{
	o.u8(c.type); o.u8(c.slot); o.u8(withRelay ? c.relay : 0); o.u8(c.signedBy ? 1 : 0);
	o.u16(c.id); o.u32(c.frame); o.u64(c.seq);
	encodeBody(o, c);
}
} // namespace

// ---------------------------------------------------------------- public
bool allowedGameMessage(int32_t gameType) { return shapeOf(gameType) != nullptr; }

bool checkGameCommand(WireCmd &c, std::string &why)
{
	if (c.argCount > MAX_ARGS) { why = "too many arguments"; return false; }
	for (int k = 0; k < c.argCount; ++k) {
		const WireArg &a = c.args[k];
		if (a.type == A_REAL && !std::isfinite(a.f[0])) { why = "bad argument"; return false; }
		if (a.type == A_LOCATION)
			for (int i = 0; i < 3; ++i) if (!std::isfinite(a.f[i]) || std::fabs(a.f[i]) > 1.0e6f) { why = "bad argument"; return false; }
		if (a.type == A_BOOL && a.i[0] != 0 && a.i[0] != 1) { why = "bad argument"; return false; }
	}
	if (!shapeMatches(c, why)) return false;
	if (c.gameType == GameMessage::MSG_SET_BEACON_TEXT)
		for (int k = 0; k < c.argCount; ++k) if (!textOk((uint32_t)c.args[k].i[0])) c.args[k].i[0] = ' ';
	return true;
}

bool allowedType(uint8_t type, bool fromHost)
{
	switch (type) {
		case W_FRAMEINFO: case W_GAMECOMMAND: case W_PLAYERLEAVE: case W_PROGRESS: case W_LOADCOMPLETE:
		case W_KEEPALIVE: case W_CHAT: case W_DISCONNECTCHAT: case W_DISCONNECTKEEPALIVE:
		case W_DISCONNECTVOTE: case W_DISCONNECTFRAME: case W_DISCONNECTSCREENOFF:
			return true;
		case W_RUNAHEADMETRICS: case W_FRAMERESENDREQUEST:
			return !fromHost;	// (joiner to host only; checked again where they arrive)
		case W_RUNAHEAD: case W_DESTROYPLAYER: case W_TIMEOUTSTART: case W_DISCONNECTPLAYER:
			return fromHost;
		default: return false;
	}
}

void encode(const WireCmd &c, std::vector<uint8_t> &out)
{
	Out o{out};
	encodeUnsigned(o, c, true);
	if (c.signedBy) o.bytes(c.sig, 64);
}

bool decode(const uint8_t *data, size_t len, size_t &pos, WireCmd &c, std::string &why)
{
	In in{data, len, pos};
	c = WireCmd();
	c.type = (uint8_t)in.u8();
	c.slot = (uint8_t)in.u8();
	c.relay = (uint8_t)in.u8();
	const uint32_t flags = in.u8();
	c.id = (uint16_t)in.u16();
	c.frame = in.u32();
	c.seq = in.u64();
	if (!in.ok) { why = "truncated"; return false; }
	if (flags & ~1u) { why = "unknown flags"; return false; }
	c.signedBy = (flags & 1) != 0;
	if (c.slot >= 8) { why = "slot out of range"; return false; }
	switch (c.type) {
		case W_FRAMEINFO:
			c.count = (uint16_t)in.u16();
			if (c.count > MAX_COMMANDS_PER_FRAME) { why = "too many commands in a frame"; return false; }
			break;
		case W_GAMECOMMAND: {
			c.gameType = (int32_t)in.u32();
			c.argCount = (uint16_t)in.u8();
			if (c.argCount > MAX_ARGS) { why = "too many arguments"; return false; }
			for (int k = 0; k < c.argCount; ++k)
				if (!decodeArg(in, c.args[k])) { why = "bad argument"; return false; }
			if (!in.ok) break;
			if (!shapeMatches(c, why)) return false;
			if (c.gameType == GameMessage::MSG_SET_BEACON_TEXT)
				for (int k = 0; k < c.argCount; ++k) if (!textOk((uint32_t)c.args[k].i[0])) c.args[k].i[0] = ' ';
			break;
		}
		case W_PLAYERLEAVE: c.slotArg = (uint8_t)in.u8(); if (c.slotArg >= 8) { why = "slot out of range"; return false; } break;
		case W_PROGRESS: c.slotArg = (uint8_t)in.u8(); if (c.slotArg > 100) { why = "progress out of range"; return false; } break;
		case W_RUNAHEADMETRICS:
			c.latency = in.f32(); c.fps = (int32_t)in.u32();
			if (in.ok && (!std::isfinite(c.latency) || c.latency < 0 || c.latency > 5.0f || c.fps < 1 || c.fps > 60)) { why = "metrics out of range"; return false; }
			break;
		case W_RUNAHEAD:
			c.runAhead = (uint16_t)in.u16(); c.frameRate = (uint8_t)in.u8();
			if (in.ok && (c.runAhead < 1 || c.runAhead > 128 || c.frameRate < 1 || c.frameRate > 60)) { why = "run-ahead out of range"; return false; }
			break;
		case W_DESTROYPLAYER: c.u32 = in.u32(); if (in.ok && c.u32 >= 8) { why = "player out of range"; return false; } break;
		case W_CHAT: c.playerMask = (int32_t)in.u32(); // fall through
		case W_DISCONNECTCHAT:
			c.textLen = (uint16_t)in.u8();
			if (c.textLen > MAX_TEXT) { why = "text too long"; return false; }
			for (int k = 0; k < c.textLen; ++k) { const uint32_t ch = in.u16(); c.text[k] = (uint16_t)(textOk(ch) ? ch : ' '); }
			break;
		case W_DISCONNECTPLAYER: case W_DISCONNECTVOTE:
			c.slotArg = (uint8_t)in.u8(); c.u32 = in.u32();
			if (in.ok && c.slotArg >= 8) { why = "slot out of range"; return false; }
			break;
		case W_DISCONNECTFRAME: case W_DISCONNECTSCREENOFF: case W_FRAMERESENDREQUEST: c.u32 = in.u32(); break;
		case W_KEEPALIVE: case W_LOADCOMPLETE: case W_TIMEOUTSTART: case W_DISCONNECTKEEPALIVE: break;
		default: why = "command type not allowed"; return false;
	}
	if (c.signedBy) {
		if (!in.need(64)) { why = "truncated"; return false; }
		memcpy(c.sig, data + in.pos, 64);
		in.pos += 64;
	}
	if (!in.ok) { why = "truncated"; return false; }
	pos = in.pos;
	return true;
}

void signingHash(const uint8_t matchId[32], const WireCmd &c, uint8_t out[32])
{
	std::vector<uint8_t> b;
	static const char DOMAIN_TAG[] = "generals-terminal/cmd/1";
	b.insert(b.end(), DOMAIN_TAG, DOMAIN_TAG + sizeof(DOMAIN_TAG));
	b.insert(b.end(), matchId, matchId + 32);
	Out o{b};
	WireCmd t = c;
	t.signedBy = true;	// (the flag byte is signed as set)
	encodeUnsigned(o, t, false);
	Crypto::sha256(b.data(), b.size(), out);
}

bool sign(const uint8_t matchId[32], const uint8_t secret[32], WireCmd &c)
{
	uint8_t h[32];
	signingHash(matchId, c, h);
	if (!Crypto::schnorrSign(secret, h, c.sig)) return false;
	c.signedBy = true;
	return true;
}

bool verify(const uint8_t matchId[32], const uint8_t xonlyPub[32], const WireCmd &c)
{
	if (!c.signedBy) return false;
	uint8_t h[32];
	signingHash(matchId, c, h);
	return Crypto::schnorrVerify(xonlyPub, h, c.sig);
}

std::string sanitize(const std::string &in, size_t max)
{
	std::string out;
	for (unsigned char ch : in) {
		if (out.size() >= max) break;
		out += textOk(ch) ? (char)ch : (ch == '\t' ? ' ' : (ch >= 0x80 ? '\0' : ' '));
		if (!out.empty() && out.back() == '\0') out.pop_back();	// (multi-byte characters are dropped)
	}
	return out;
}

std::string sanitizeText(const std::string &in, size_t max)
{
	std::string out;
	for (unsigned char ch : in) {
		if (out.size() >= max) break;
		if (ch >= 0x20 && ch < 0x7F) out += (char)ch;
		else if (ch == '\t') out += ' ';
	}
	return out;
}

} // namespace P2P

/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pwire.h: the engine's lockstep commands on the network (ONLINEPLAN.md sections 5 and 8).
**
**	The engine's own packet code (NetPacket, Transport) is never given bytes from the network.
**	Instead every command travels in this strict, fixed format, as a plain struct (WireCmd):
**	the online thread decodes, checks and verifies it; the main thread turns it into the
**	engine's NetCommandMsg (p2pengine.cpp). Only plain data crosses between the threads.
**
**	Each command is signed by the player who made it (BIP-340, the player's identity key),
**	over the match ID and everything in the command except the relay mask (which the host's
**	router changes). Every computer checks every signature against the signed slot table of
**	the match, so the host, which passes everything on, can't forge or change anyone's orders.
*/
#pragma once
#ifndef PORT_P2PWIRE_H
#define PORT_P2PWIRE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace P2P {

/// The engine's NetCommandType values used on the network (networkdefs.h).
enum WireType : uint8_t {
	W_FRAMEINFO = 3, W_GAMECOMMAND = 4, W_PLAYERLEAVE = 5, W_RUNAHEADMETRICS = 6, W_RUNAHEAD = 7,
	W_DESTROYPLAYER = 8, W_KEEPALIVE = 9, W_DISCONNECTCHAT = 10, W_CHAT = 11, W_PROGRESS = 14,
	W_LOADCOMPLETE = 15, W_TIMEOUTSTART = 16, W_FRAMERESENDREQUEST = 21,
	W_DISCONNECTKEEPALIVE = 23, W_DISCONNECTPLAYER = 24, W_DISCONNECTVOTE = 27,
	W_DISCONNECTFRAME = 28, W_DISCONNECTSCREENOFF = 29
};

/// A game message argument (messagestream.h GameMessageArgumentDataType values).
enum ArgType : uint8_t { A_INT = 0, A_REAL = 1, A_BOOL = 2, A_OBJECT = 3, A_DRAWABLE = 4, A_TEAM = 5,
	A_LOCATION = 6, A_PIXEL = 7, A_REGION = 8, A_TIMESTAMP = 9, A_WIDECHAR = 10 };

struct WireArg {
	uint8_t type = 0;
	int32_t i[4] = {};	///< INT, BOOL, OBJECT, DRAWABLE, TEAM, TIMESTAMP, WIDECHAR: i[0]; PIXEL: i[0..1]; REGION: i[0..3]
	float f[3] = {};	///< REAL: f[0]; LOCATION: f[0..2]
};

static const int MAX_ARGS = 128;		///< (a selection of 100 objects plus its flag fits)
static const int MAX_TEXT = 120;		///< chat characters
static const int MAX_SELECTION = 100;	///< object IDs in one selection command
static const int MAX_COMMANDS_PER_FRAME = 64;

/// One engine command, as plain data.
struct WireCmd {
	uint8_t type = 0;			///< WireType
	uint8_t slot = 0;			///< the player who made it (0..7)
	uint8_t relay = 0;			///< the engine's relay mask (not signed)
	uint16_t id = 0;			///< the engine's command ID
	uint32_t frame = 0;			///< execution frame
	uint64_t seq = 0;			///< the maker's own counter: strictly increasing per player
	// ---- by type
	int32_t gameType = 0;		///< GAMECOMMAND: the GameMessage type
	uint16_t argCount = 0;
	WireArg args[MAX_ARGS];
	uint16_t count = 0;			///< FRAMEINFO: command count
	uint8_t slotArg = 0;		///< PLAYERLEAVE leaving slot, DISCONNECTPLAYER/VOTE slot, PROGRESS percent
	uint32_t u32 = 0;			///< DESTROYPLAYER player index; DISCONNECT* frames; FRAMERESENDREQUEST frame
	float latency = 0;			///< RUNAHEADMETRICS
	int32_t fps = 0;			///< RUNAHEADMETRICS
	uint16_t runAhead = 0;		///< RUNAHEAD
	uint8_t frameRate = 0;		///< RUNAHEAD
	int32_t playerMask = 0;		///< CHAT
	uint16_t textLen = 0;
	uint16_t text[MAX_TEXT] = {};
	// ---- signature
	bool signedBy = false;
	uint8_t sig[64] = {};
};

/// Append the command's bytes (with its signature, if signed) to `out`.
void encode(const WireCmd &c, std::vector<uint8_t> &out);
/// Decode one command from `data` at `pos` (advanced past it). Strict: every length, type,
/// count and value range is checked (shape check of plan 8.2: the argument list must match
/// the allowed shape of its GameMessage type exactly; reals finite; booleans 0/1; text
/// filtered). False on anything wrong: the caller then treats the sender as sending invalid
/// data.
bool decode(const uint8_t *data, size_t len, size_t &pos, WireCmd &out, std::string &why);

/// The bytes that are signed (the 32-byte match ID, then the command without relay mask or
/// signature), hashed with SHA-256.
void signingHash(const uint8_t matchId[32], const WireCmd &c, uint8_t out[32]);
bool sign(const uint8_t matchId[32], const uint8_t secret[32], WireCmd &c);
bool verify(const uint8_t matchId[32], const uint8_t xonlyPub[32], const WireCmd &c);

/// Plan 5.4: who may send each type. `fromHost`: the maker is the host.
bool allowedType(uint8_t type, bool fromHost);
/// The GameMessage types allowed on the network (plan 8.3).
bool allowedGameMessage(int32_t gameType);

/// The shape check of plan 8.2 for a game message (types, counts, value ranges; reals finite).
/// Used for commands from the network (inside decode) and for commands read from replays.
bool checkGameCommand(WireCmd &c, std::string &why);

/// Text from another player made safe for the terminal: only [A-Za-z0-9 ._-], at most `max`.
std::string sanitize(const std::string &in, size_t max);
/// Chat and messages: printable ASCII only (no control characters: nothing that moves the
/// terminal's cursor or changes its colours), at most `max` bytes. Names use sanitize().
std::string sanitizeText(const std::string &in, size_t max);

} // namespace P2P

#endif

/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pnet.h: online play (ONLINEPLAN.md). Nothing here touches the network until the player
**	presses GO ONLINE (goOnline()); it stays online until GO OFFLINE (goOffline()) or the game
**	is closed.
**
**	All network work runs on one online thread. The UI (termui.cpp) talks to it with the
**	calls below and reads a copy of its state (snapshot()). During a match the engine's
**	commands cross between the threads as plain structs (p2pwire.h) through bounded queues.
*/
#pragma once
#ifndef PORT_P2PNET_H
#define PORT_P2PNET_H

#include "p2pwire.h"
#include "servicerecord.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Online {

// ---------------------------------------------------------------- the game setup (plan 8.1)
enum SlotKind : uint8_t { KIND_OPEN, KIND_CLOSED, KIND_PLAYER, KIND_EASY, KIND_MEDIUM, KIND_HARD };
struct SetupSlot {
	uint8_t kind = KIND_CLOSED;
	uint8_t army = 0;		///< 0 = random (the host picks before the match), else 1..armies
	int8_t color = -1;		///< -1 = random
	uint8_t team = 0;		///< 0 = none
	uint8_t start = 0;		///< 0 = random
	std::string name;		///< players: their name (sanitised)
	std::string key;		///< players: identity key (64 hex)
};
struct Setup {
	uint8_t map = 0;			///< index in the game's map list; RANDOM_MAP = generated from randomSeed
	uint32_t randomSeed = 0;
	uint16_t randomSize = 2400;	///< the random map's size (1200..20000)
	uint8_t mapHash[32] = {};	///< SHA-256 of the map file (each side checks its own copy)
	std::string mapName;
	uint8_t cash = 0, speed = 0, superweapons = 0;
	uint8_t maxObservers = 0;	///< always MAX_OBSERVERS (watchers are not limited)
	SetupSlot slots[8];
	std::vector<std::pair<std::string, std::string>> observers;	///< name, key
	bool operator==(const Setup &o) const;
};
static const uint8_t RANDOM_MAP = 255;
static const int MAX_OBSERVERS = 120;	// (no limit is set by the host: this is only a safety ceiling, with the transport's sessions)

// ---------------------------------------------------------------- state for the UI
enum State {
	OFFLINE,		///< nothing is sent
	CONNECTING,		///< GO ONLINE pressed, relays connecting
	LOBBY,			///< online: browsing
	HOSTING,		///< hosting a game (setup)
	JOINING,		///< waiting for a host's answer, or connecting to it
	JOINED,			///< in someone's game setup
	STARTING,		///< the match is being started (slot table signatures)
	IN_MATCH,		///< playing (or watching)
	FAILED			///< online play could not start (see message)
};

struct PlayerEntry {
	std::string name, key, fingerprint;	///< fingerprint: 16 hex digits
	std::string status;					///< online / idle (no key for 3 minutes) / hosting / in a game / watching
	bool known = false, newKey = false;	///< known player; a known name with another key
	int elo = 1000;						///< their Service Record score (1000: no rated match yet)
};
struct GameEntry {
	std::string id;					///< host key + game ID
	std::string hostName, hostKey, hostFingerprint;
	std::string mapName;
	int players = 0, maxPlayers = 0, observers = 0, maxObservers = 0;
	bool inMatch = false;
	int64_t startedAt = 0;			///< the match's start (unix time), when inMatch
	bool compatible = true;			///< same version and content
	std::string version;
};
struct Request {
	int id = 0;
	std::string name, key, fingerprint;
	bool watch = false;
	bool known = false, newKey = false;
};
struct Snapshot {
	State state = OFFLINE;
	std::string message;			///< the latest status or error, for the status line
	std::string publicIp;			///< your public IPv4 address as a STUN server saw it (empty: still asking; "unknown")
	int relaysConnected = 0, relaysTotal = 0;
	std::vector<std::string> relaysDown;	///< the relays not connected (their host names)
	int clockSkewMinutes = 0;		///< non-zero: "your clock is wrong by about N minutes"
	std::string myKey, myFingerprint;
	int myElo = 1000;				///< your Service Record score
	std::vector<PlayerEntry> players;
	std::vector<GameEntry> games;
	// hosting / joined
	bool amHost = false, privateGame = false, autoAccept = false;
	std::string joinCode;			///< private games
	std::vector<Request> requests;	///< waiting for accept / decline
	Setup setup;
	int mySlot = -1;				///< -1: observer or not in a game
	int watchers = 0;				///< how many watch the game now
	bool observer = false;
	std::vector<std::string> chat;	///< the latest lobby chat lines, sanitised
	bool askPortMapping = false;	///< the host must answer "open a port on your router?"
	bool askPermanentMapping = false;
	int version = 0;				///< changes whenever anything above changes
};

/// Start online play (GO ONLINE): reads or creates the identity, starts the online thread.
/// False (with snapshot().message) if online play can't start.
bool goOnline(const std::string &name);
/// GO OFFLINE: stops the thread, closes every socket, removes router mappings.
void goOffline();
bool isOnline();
/// Your public IPv4 address as a STUN server saw it on going online (empty: not known yet).
std::string publicIp();
/// In an online match (playing or watching): how many are watching it; else -1.
int watcherCount();
Snapshot snapshot();

void setName(const std::string &name);
void setIdle(bool idle);	///< no key pressed for 3 minutes: shown as idle to the others
/// Host a game with this setup (slot 0 is the host). The map hash must be filled in.
void host(const Setup &setup, bool privateGame);
/// The host changes the setup (the players' own choices are merged in by the online thread).
void updateSetup(const Setup &setup);
void join(const std::string &gameId, bool watch);
/// Join a private game by its code (plan 13.6).
void joinCode(const std::string &code, bool watch);
void accept(int requestId);
void decline(int requestId);
void setAutoAccept(bool on);
/// The joiner's own slot choices.
void setMyChoices(uint8_t army, int8_t color, uint8_t team, uint8_t start);
void chat(const std::string &text);
/// Answer the router questions (plan 14.3).
void answerPortMapping(bool yes);
void answerPermanentMapping(bool yes);
/// Leave the game (host: ends it).
void leave();
/// The host starts the match (every slot filled). `resolved`: the same setup with the random
/// armies already picked (the main thread knows the armies); colours and start positions
/// stay random and are picked by the engine from the shared seed, the same on every computer.
void start(const Setup &resolved);
/// The setup's map can't be found here (or its hash differs): leave with this reason.
void mapMismatch();

// ---------------------------------------------------------------- the match (main thread)
struct MatchStart {
	uint8_t matchId[32] = {};
	uint32_t seed = 0;
	Setup setup;			///< random choices already made by the host
	int localSlot = -1;		///< -1 for an observer
	bool observer = false;
	std::string startSigs[8];	///< every player's signature of the start (hex; Service Record's proof of who played)
};
/// The host's game frame, for the observers' delay (main thread, every frame).
void matchFrame(uint32_t frame);
/// The match can start now (every player signed the slot table): true once.
bool takeMatchStart(MatchStart &out);
/// Sign (if it was made here) and send a command to the player in `destSlot`.
void matchSend(int destSlot, P2P::WireCmd &cmd);
/// The next command from another player: checked, verified, its slot proven by signature.
bool matchReceive(P2P::WireCmd &cmd);
/// Why the match connection ended ("" while it is fine): e.g. "host left".
/// A player who left the match (the host: destroy their side, Network::selfDestructPlayer); false: none.
bool takeDeparture(int &slot, std::string &name);
std::string matchProblem();
/// The match is over (back to the lobby).
void matchEnded();

// ---------------------------------------------------------------- Service Record (servicerecord.h)
/// How the match ended for you (a player, not a watcher): signed, sent to the relays and kept in
/// user/online/records.txt. Once per match (the first call counts). `leftAlive`: the players you
/// saw leave while they were still in the match (their slots).
void reportResult(ServiceRecord::Status status, const std::vector<int> &leftAlive);
/// A player's record (score, counts, history) from every statement seen so far.
ServiceRecord::Record serviceRecord(const std::string &key);

} // namespace Online

#endif

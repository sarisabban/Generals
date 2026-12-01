/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	lobby_server.h: self-hostable lobby / matchmaking / stats server for the
**	game's online mode (replaces the GameSpy services). Speaks the protocol in
**	Port/Online/PROTOCOL.md and plain HTTP/1.0 GET/HEAD on the same port for
**	the MOTD / config / patch-check files. Single-threaded poll loop.
**
**	Besides TCP it runs UDP services for the game's NAT negotiation: a
**	"mangler" (reports the source address a packet arrived from, the
**	FirewallHelper protocol) and a relay that forwards game traffic between
**	two players who cannot reach each other directly. A built-in QuickMatch
**	bot sits in the "QuickMatch" group room and pairs players.
*/
#pragma once
#ifndef PORT_SERVER_LOBBY_SERVER_H
#define PORT_SERVER_LOBBY_SERVER_H

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

namespace PortServer {

struct Options {
	uint16_t port = 28910;			///< 0 picks a free port
	std::string bindAddress;		///< empty = all interfaces
	std::string dataDir = ".";		///< accounts.db, rooms.txt, gamereports.log (port_lobby_server: <DataRoot>/Server)
	std::string wwwDir;				///< HTTP document root (default: <dataDir>/www)
	bool verbose = false;

	// NAT traversal (UDP)
	int manglerPort = 4321;			///< UDP port of the mangler service (the game uses 4321); 0 picks a free port, -1 disables
	bool relay = true;				///< allocate UDP relays for players whose NAT punch-through failed
	std::string relayAddress;		///< IPv4 address advertised for relays (default: the address the client connected to)
	uint16_t relayPortMin = 0, relayPortMax = 0;	///< relay port range (0/0: any free port)
	int relayIdleMs = 60000;		///< a relay closes after this long without traffic
	int relaysPerPlayer = 8;		///< limit of open relays one player may hold

	// QuickMatch
	bool quickMatch = true;
	std::string qmRoomName = "QuickMatch";	///< group room the game treats as the QuickMatch channel (created if missing)
	std::string qmBotNick = "QMBot";
	int qmBotProfile = 1;			///< must match <QMBot> id in config.txt
	int qmPingTimeoutMs = 1000;		///< the games' ping timeout (config.txt <PingDuration> timeout)
	int qmWidenMs = 60000;			///< after this long in the pool a player's rank / disconnect limits are relaxed
};

class LobbyServer {
public:
	LobbyServer();
	~LobbyServer();
	bool start(const Options &options);
	/// Actual listening port (after start).
	uint16_t port() const;
	/// Actual UDP mangler port (after start; 0 when disabled or unavailable).
	uint16_t manglerPort() const;
	/// One iteration of the event loop.
	void poll(int timeoutMs);
	/// Runs until `stop` becomes true.
	void run(const std::atomic<bool> &stop);
	void shutdown();

private:
	struct Impl;
	std::unique_ptr<Impl> m;
};

} // namespace PortServer

#endif

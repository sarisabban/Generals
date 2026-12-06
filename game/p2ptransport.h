/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2ptransport.h: encrypted, authenticated, reliable connections between two players over
**	UDP (ONLINEPLAN.md sections 3, 5.5, 11, 14).
**
**	- Handshake: Noise_KKpsk0_25519_ChaChaPoly_BLAKE2b (p2pcrypto.h). Both sides know each
**	  other's X25519 key and a 32-byte PSK (exchanged through Nostr after the host accepted).
**	  The joiner is always the initiator. Every first message carries mac1, keyed from the PSK:
**	  anything without a valid mac1 is dropped silently, with no state and no reply. Under load
**	  the host answers with a cookie (mac2, WireGuard's method). Replies are never bigger than
**	  the message they answer.
**	- Transport: ChaCha20-Poly1305 with an explicit 64-bit counter per packet and a 2048-packet
**	  sliding replay window (WireGuard's method). Packets are at most 1200 bytes.
**	- Reliable, ordered messages up to 64 KB (fragmented), selective acknowledgements, resends
**	  timed from the measured round trip (50 ms - 1 s), a 256-packet send window and at most
**	  1 MB unacknowledged per connection; a connection stuck over the limit for 10 s is closed.
**	- Hole punching with fixed roles (plan 14.2): the host sends small punch packets (MAC'd
**	  with the PSK) to the joiner's candidate addresses; the joiner sends handshake message 1 to
**	  the host's candidates every 200 ms, for up to 10 s. Candidates must pass acceptableRemote()
**	  (p2pbase.h); a candidate silent for 3 s is no longer tried; at most 4 per side.
**	- Keepalives every 5 s (measured: routers and firewalls on the way forget an idle UDP path
**	  in 15-30 s); a connection silent for 30 s is closed.
**	- STUN datagrams on the same socket are handed to a callback (p2pnat.h needs them).
**
**	Single-threaded: all calls from the online thread.
*/
#pragma once
#ifndef PORT_P2PTRANSPORT_H
#define PORT_P2PTRANSPORT_H

#include "p2pbase.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace P2P {

class Transport {
public:
	/// The sockets to use (either may be null: no IPv4 or no IPv6), this player's static
	/// X25519 secret key, and the prologue both sides must share (protocol version and the game
	/// content hash: a different one fails the handshake).
	Transport(UdpSocket *v4, UdpSocket *v6, const uint8_t staticSecret[32], const std::string &prologue);
	~Transport();
	Transport(const Transport &) = delete;
	Transport &operator=(const Transport &) = delete;

	/// Host side: allow one joiner to connect. Returns the connection's ID (> 0), or 0 when
	/// the limits (64 pending handshakes, 16 sessions) are reached. The joiner's candidate
	/// addresses are punched towards (empty when the joiner connects to a mapped
	/// port). The permission expires after `expireMs` if no handshake completes.
	int expect(const uint8_t peerStatic[32], const uint8_t psk[32], const std::vector<Addr> &peerCandidates,
		uint64_t expireMs = 30000);
	/// Joiner side: connect to a host at its candidate addresses. Returns the connection's ID
	/// (0 on the same limits as expect()). CONNECTED comes once both sides have proved their
	/// keys; CLOSED(REASON_CONNECT_FAILED) after 10 s without success.
	/// holdMs: no handshake message for this long (or until the host's first punch packet comes):
	/// the host's punches must leave its router first. (A Linux router that sees our packets
	/// before its host has sent any keeps a record of them, and then sends the host's packets
	/// from another port, which our router refuses: the two never meet.)
	int connect(const uint8_t peerStatic[32], const uint8_t psk[32], const std::vector<Addr> &hostCandidates, uint64_t holdMs = 0);
	/// Joiner: hold the handshake messages for `ms` from now (as connect's holdMs), if they have
	/// not started yet.
	void holdInits(int id, uint64_t ms);
	/// Candidates learned later (through Nostr), for a connection that is not open yet. Host
	/// (expect()): starts or restarts the punch packets towards them (10 s, 3 s silent rule).
	/// Joiner (connect()): adds host candidates to send handshake messages to (each new one is
	/// tried for up to 10 s; the attempt's deadline moves accordingly). At most 4 per side; new
	/// ones beyond that are ignored. False if `id` is not a pending connection.
	bool punchTo(int id, const std::vector<Addr> &peerCandidates);

	/// Queue a reliable, ordered message (1..65536 bytes). False if the connection is not open
	/// or its send limits are exceeded (the connection is then closed with REASON_OVERLOAD).
	bool send(int id, const void *data, size_t len);

	enum Reason { REASON_NONE, REASON_CLOSED_BY_US, REASON_CLOSED_BY_PEER, REASON_TIMEOUT,
		REASON_CONNECT_FAILED, REASON_OVERLOAD, REASON_PROTOCOL };
	struct Event {
		enum Type { CONNECTED, MESSAGE, CLOSED } type;
		int id = 0;
		Addr addr;				///< CONNECTED: the address that worked
		std::vector<uint8_t> data;	///< MESSAGE
		Reason reason = REASON_NONE;	///< CLOSED
	};
	/// The next event, if any.
	bool poll(Event &ev);

	/// Read the sockets and run the timers. Call often (every few ms); `waitMs` lets it sleep
	/// on the sockets when there is nothing to do.
	void update(int waitMs = 0);

	/// Close a connection (a close notice is sent, best effort). Pending expect()/connect()
	/// entries are cancelled too. A CLOSED event (REASON_CLOSED_BY_US) follows.
	void close(int id);
	/// Close everything.
	void closeAll();

	struct Stats { uint32_t rttMs = 0; uint64_t bytesSent = 0, bytesReceived = 0; size_t unacked = 0; };
	bool stats(int id, Stats &out) const;
	bool isOpen(int id) const;

	/// Datagrams on the sockets that look like STUN (p2pnat.h) are given to this callback
	/// instead of being dropped.
	std::function<void(const Addr &from, const uint8_t *data, size_t len)> onStun;

	// ---- limits (plan 11.4); public for the tests
	static const size_t MAX_PACKET = 1200;
	static const size_t MAX_MESSAGE = 65536;
	static const int MAX_PENDING_HANDSHAKES = 64;

private:
	struct Impl;
	std::unique_ptr<Impl> m;
};

} // namespace P2P

#endif

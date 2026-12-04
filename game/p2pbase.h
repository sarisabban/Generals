/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pbase.h: the basic networking pieces of online play: addresses, a monotonic clock, UDP
**	and TCP sockets (non-blocking), and the facts about this computer's network (local
**	addresses, the default gateway, temporary IPv6 addresses).
**
**	Everything here is used only on the online thread (p2pnet.cpp), after the player pressed
**	GO ONLINE. Sockets are behind small interfaces so the tests can run the online code over a
**	simulated network (routers of each kind, loss, reordering) instead of the real one.
*/
#pragma once
#ifndef PORT_P2PBASE_H
#define PORT_P2PBASE_H

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace P2P {

/// Milliseconds from a monotonic clock (never goes back; unrelated to the wall clock).
uint64_t nowMs();
/// Seconds since 1970 from the wall clock (Nostr timestamps).
int64_t unixTime();

// ---------------------------------------------------------------- addresses
/// An IPv4 or IPv6 address and port. IPv4 is kept as 4 bytes (not IPv4-mapped).
struct Addr {
	uint8_t family = 0;		///< 0 = none, 4 or 6
	uint8_t ip[16] = {};	///< 4 bytes used for IPv4
	uint16_t port = 0;		///< host byte order

	bool valid() const { return family == 4 || family == 6; }
	bool sameIp(const Addr &o) const;
	bool operator==(const Addr &o) const;
	bool operator!=(const Addr &o) const { return !(*this == o); }
	bool operator<(const Addr &o) const;
	/// "1.2.3.4:5" or "[2001:db8::1]:5".
	std::string str() const;
	/// The address without the port.
	std::string ipStr() const;

	static Addr v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port);
	/// Parses "1.2.3.4", "1.2.3.4:5", "2001:db8::1", "[2001:db8::1]:5" (no names). An IPv4-mapped
	/// IPv6 address becomes IPv4. False if malformed.
	static bool parse(const std::string &text, Addr &out);
};

/// The kind of an address (RFC 6890 and friends).
enum AddrClass {
	ADDR_GLOBAL,			///< public unicast: the only kind accepted from other players (plan 14.0)
	ADDR_UNSPECIFIED, ADDR_LOOPBACK, ADDR_PRIVATE, ADDR_SHARED_CGNAT, ADDR_LINK_LOCAL, ADDR_MULTICAST,
	ADDR_BROADCAST, ADDR_DOCUMENTATION, ADDR_RESERVED, ADDR_ULA, ADDR_INVALID
};
AddrClass classify(const Addr &a);
/// Plan 14.0: an address from another player may be used only if it is global unicast, with a
/// port of at least 1024.
bool acceptableRemote(const Addr &a);

// ---------------------------------------------------------------- UDP
class UdpSocket {
public:
	virtual ~UdpSocket() {}
	/// Send one datagram; false if it could not be queued (the datagram is simply lost).
	virtual bool sendTo(const Addr &to, const void *data, size_t len) = 0;
	/// Receive one waiting datagram into buf: its length, or -1 when nothing is waiting.
	/// Datagrams longer than cap are dropped, never truncated into buf.
	virtual int recvFrom(Addr &from, void *buf, size_t cap) = 0;
	/// The local address and port the socket is bound to.
	virtual Addr localAddr() const = 0;
	/// Wait up to `ms` for a datagram (0 = just check). True if one is waiting.
	virtual bool wait(int ms) = 0;
};
/// A real non-blocking UDP socket of the given family (4 or 6), bound to `bind` (its port 0
/// picks a free port; its address may be a specific local address, e.g. a temporary IPv6
/// address, or unspecified). Null on failure. IPv6 sockets are IPv6-only (IPV6_V6ONLY).
std::unique_ptr<UdpSocket> openUdp(const Addr &bind);

// ---------------------------------------------------------------- TCP (client only)
class TcpSocket {
public:
	virtual ~TcpSocket() {}
	enum State { CONNECTING, OPEN, CLOSED };
	virtual State state() = 0;	///< (updates a connecting socket)
	/// Send what fits: the number of bytes taken (0 when the socket buffer is full), -1 when
	/// closed.
	virtual int send(const void *data, size_t len) = 0;
	/// Receive what is waiting: bytes read, 0 when nothing is waiting, -1 when closed.
	virtual int recv(void *buf, size_t cap) = 0;
	virtual void close() = 0;
	virtual Addr remoteAddr() const = 0;
};
/// Start a non-blocking TCP connection. Null if the socket can't be created.
std::unique_ptr<TcpSocket> connectTcp(const Addr &to);

/// Resolve a host name to addresses (IPv6 and IPv4), on a helper thread with a time limit
/// (getaddrinfo itself can't be interrupted). Returns an empty list on failure or timeout.
/// Only for relay and STUN server names from the game's own lists.
std::vector<Addr> resolve(const std::string &host, uint16_t port, int timeoutMs);

// ---------------------------------------------------------------- this computer's network
struct LocalAddr {
	Addr addr;					///< port 0
	bool temporary = false;		///< an IPv6 temporary (privacy) address (RFC 8981)
	bool eui64 = false;			///< an IPv6 address made from the network card's MAC address
	bool deprecated = false;	///< an IPv6 address the system no longer uses for new connections
	std::string interfaceName;
};
/// The addresses of the network interfaces that are up (no loopback).
std::vector<LocalAddr> localAddresses();
/// The best IPv6 address for online play (plan 14.1): a global temporary address that is not
/// deprecated. False if there is none (IPv6 is then not used).
bool chooseIpv6(Addr &out);
/// The IPv4 default gateway (the home router), from the system's routing table. False if
/// unknown.
bool defaultGatewayV4(Addr &out);
/// The local IPv4 address used to reach the internet (a UDP "connect" that sends nothing).
bool primaryLocalV4(Addr &out);

} // namespace P2P

#endif

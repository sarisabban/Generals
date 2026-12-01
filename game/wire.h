/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	wire.h: the open lobby protocol (see PROTOCOL.md) shared by the client
**	library (Port/Online) and the lobby server (Port/Server): line framing
**	with TAB-separated escaped fields, a TCP line connection, a request /
**	reply client, MD5, and the configured server address.
*/
#pragma once
#ifndef PORT_ONLINE_WIRE_H
#define PORT_ONLINE_WIRE_H

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace PortOnline {

typedef std::vector<std::string> Fields;

// ------------------------------------------------------------------ framing
std::string Escape(const std::string &s);
std::string Unescape(const std::string &s);
/// Joins fields into one protocol line (with trailing '\n').
std::string EncodeLine(const Fields &f);
/// Splits one line (without '\n') into fields.
Fields DecodeLine(const std::string &line);

int ToInt(const std::string &s, int def = 0);
unsigned ToUInt(const std::string &s, unsigned def = 0);
std::string Str(long long v);

// ------------------------------------------------------------------ sockets
/// Process-wide socket library init (Winsock); safe to call repeatedly.
void SocketsInit();
/// Resolves an IPv4 host name or dotted address (network byte order). Returns false on failure.
bool ResolveIPv4(const std::string &host, uint32_t &addrNetworkOrder);

/// A TCP connection carrying protocol lines. Non-blocking after connect.
class LineConn {
public:
	LineConn() = default;
	~LineConn() { close(); }
	LineConn(const LineConn &) = delete;
	LineConn &operator=(const LineConn &) = delete;

	/// Blocking connect with timeout.
	bool connect(const std::string &host, uint16_t port, int timeoutMs);
	/// Takes ownership of an accepted socket.
	void adopt(intptr_t sock);
	void close();
	bool isOpen() const { return m_sock != -1; }
	intptr_t socket() const { return m_sock; }

	/// Queues a line and tries to flush it.
	void send(const Fields &f);
	void sendRaw(const std::string &bytes);
	/// Writes pending output; false when the connection broke.
	bool flush();
	/// Reads what is available (waits up to waitMs). Complete lines are appended to `out`.
	/// Returns false when the peer closed or the connection failed.
	bool pump(std::deque<Fields> &out, int waitMs);
	/// Raw byte access for the server's HTTP mode.
	std::string &inBuffer() { return m_in; }
	bool hasPendingOutput() const { return !m_out.empty(); }
	/// Local address of the connection (network order).
	uint32_t localAddress() const;
	/// Remote address/port of the connection (address network order, port host order).
	uint32_t remoteAddress() const;
	uint16_t remotePort() const;

	bool readSome();	///< non-blocking read into the input buffer; false on close/error
	bool takeLine(std::string &line);

private:
	intptr_t m_sock = -1;
	std::string m_in, m_out;
};

// ------------------------------------------------------------------ request / reply client
/// Messages from the server are either replies ("A", id, status, ...) or
/// events ("E", name, ...). Requests are ("R", id, command, ...).
class Client {
public:
	typedef std::function<void(const Fields &reply)> ReplyFn;

	bool connect(int timeoutMs = 3000);
	bool connectTo(const std::string &host, uint16_t port, int timeoutMs);
	void close();
	bool isConnected() const { return m_conn.isOpen(); }

	/// Sends a request and waits for its reply (other traffic stays queued).
	/// Returns false on timeout / disconnect. `reply` gets [status, values...].
	bool call(const std::string &cmd, const Fields &args, Fields &reply, int timeoutMs = 10000);
	/// Sends a request; `fn` (may be empty) runs from dispatch() when the reply arrives.
	void post(const std::string &cmd, const Fields &args, ReplyFn fn = ReplyFn());
	/// Reads the network and handles queued replies / events in arrival order.
	/// Events go to `onEvent`. Returns false when the connection was lost
	/// (the first time it is noticed).
	bool dispatch(const std::function<void(const Fields &event)> &onEvent);
	/// Server's view of our public address (network order); learnt on connect.
	uint32_t publicAddress() const { return m_publicIP; }
	/// Per-connection random challenge sent by the server in its greeting.
	const std::string &challenge() const { return m_challenge; }
	uint32_t localAddress() const { return m_conn.localAddress(); }

private:
	bool pumpOnce(int waitMs);
	LineConn m_conn;
	int m_nextId = 1;
	std::deque<Fields> m_incoming;
	std::map<int, ReplyFn> m_pending;
	uint32_t m_publicIP = 0;
	std::string m_challenge;
	bool m_lostReported = false;
};

// ------------------------------------------------------------------ configuration
/// Lobby server address: PORT_LOBBY_SERVER (host[:port]) environment variable,
/// else the "LobbyServer" setting, else localhost:28910.
void ServerAddress(std::string &host, uint16_t &port);
/// Overrides the address for this process (tests, command line).
void SetServerAddress(const std::string &host, uint16_t port);
const uint16_t kDefaultPort = 28910;

// ------------------------------------------------------------------ hashing
std::string Md5Hex(const std::string &data);

/// Milliseconds from a monotonic clock.
uint64_t NowMs();
void SleepMs(int ms);

} // namespace PortOnline

#endif

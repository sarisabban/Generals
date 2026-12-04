/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pnat.h: the router helpers of online play (ONLINEPLAN.md 14.2 and 14.3):
**	- StunClient: this computer's public IPv4 address and port as two STUN servers see it
**	  (RFC 8489, Binding request only), over the game's own UDP socket, and whether the
**	  router changes ports per destination ("symmetric NAT");
**	- PortMapper: one UDP port opened on the home router while hosting, with PCP (RFC 6887),
**	  then NAT-PMP (RFC 6886), then UPnP IGD, only with the player's permission.
**
**	Both are poll-driven and never block (except PortMapper::close() and deleteRecorded(),
**	which have short time limits), and are used from the online thread only. Every reply is
**	hostile until checked: STUN replies only from the exact server address and port with our
**	transaction ID, router replies only from the default gateway; all parsers check every length
**	and size nothing from a received value.
*/
#pragma once
#ifndef PORT_P2PNAT_H
#define PORT_P2PNAT_H

#include "p2pbase.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace P2P {

// ---------------------------------------------------------------- STUN (plan 14.2)
class StunClient {
public:
	static constexpr int TRIES = 3;				///< requests per server
	static constexpr int RETRY_MS = 500;		///< between requests (and after the last one)
	static constexpr size_t MAX_REPLY = 548;	///< longer replies are dropped

	struct Server {
		Addr addr;				///< the server's address and port
		bool finished = false;	///< answered, failed or gave up
		bool ok = false;		///< answered with a mapped address
		Addr mapped;			///< our public address and port as this server sees it
		int sent = 0;
		uint64_t nextAt = 0;
		uint8_t txid[12] = {};
	};

	/// `sock` is the game's UDP socket (not owned; must outlive this object). Replies arrive
	/// through handle(): the socket's owner passes every datagram for which isStun() is true.
	explicit StunClient(UdpSocket &sock);

	/// Start querying up to two servers (of the socket's family; others are ignored). False if
	/// there is no usable server or the random generator failed.
	bool start(const std::vector<Addr> &servers, uint64_t now);
	/// Sends requests that are due and gives up on silent servers. Call at least every 100 ms.
	void poll(uint64_t now);

	/// True if the datagram looks like a STUN message: magic cookie 0x2112A442 at offset 4,
	/// first two bits zero, length field consistent with the size.
	static bool isStun(const uint8_t *data, size_t len);
	/// Offer a received datagram. True if it was the valid reply to one of our requests (from
	/// the exact server address and port, our transaction ID, at most 548 bytes, well formed).
	bool handle(const Addr &from, const uint8_t *data, size_t len);

	bool done() const;			///< every server finished (or start() failed)
	int answered() const;		///< servers that reported an address
	/// Our public address and port (from the first server that answered).
	bool mapped(Addr &out) const;
	/// Two servers answered with different addresses or ports: the router changes ports per
	/// destination and hole punching will fail (go to port mapping).
	bool symmetric() const;
	const std::vector<Server> &servers() const { return m_servers; }

private:
	void send(Server &s);
	UdpSocket &m_sock;
	std::vector<Server> m_servers;
	bool m_started = false;
};

/// Resolve "host:port" entries (user/online/stun.txt) to one address each of `family` (4 or 6),
/// with a time limit per name. Entries that don't parse or resolve are skipped.
std::vector<Addr> resolveServers(const std::vector<std::string> &hostPorts, uint8_t family, int timeoutMs);

// ---------------------------------------------------------------- port mapping (plan 14.3)
class PortMapper {
public:
	enum State {
		IDLE,			///< not started, or closed
		WORKING,		///< trying PCP, NAT-PMP, UPnP in turn
		MAPPED,			///< the port is open: external() is the public address and port
		ASK_PERMANENT,	///< the router allows only permanent mappings (UPnP error 725): ask the
						///< player; allowPermanent() goes on, close() gives up
		DOUBLE_NAT,		///< the router's own external address is private or carrier-grade NAT
		FAILED			///< no protocol worked (detail() says why)
	};
	enum Method { NONE, PCP, NATPMP, UPNP };

	struct Config {
		uint16_t internalPort = 0;	///< the game's UDP port on this computer
		std::string recordFile;		///< user/online/mappings.txt: permanent mappings
		Addr gateway;				///< the router; when not valid, defaultGatewayV4()
		Addr local;					///< this computer's IPv4; when not valid, primaryLocalV4()
		int timeLimitMs = 10000;	///< for the whole attempt (not counting ASK_PERMANENT)
		// Test hooks (the defaults are the protocols' ports and addresses).
		uint16_t pcpPort = 5351;	///< PCP and NAT-PMP server port on the gateway
		Addr ssdpTo = Addr::v4(239, 255, 255, 250, 1900);
	};

	static constexpr uint32_t LEASE_SECONDS = 3600;	///< renewed at half

	explicit PortMapper(const Config &cfg);
	/// Calls close().
	~PortMapper();
	PortMapper(const PortMapper &) = delete;
	PortMapper &operator=(const PortMapper &) = delete;

	/// Start an attempt (only from IDLE).
	void start(uint64_t now);
	/// Advance: read replies, send retries, renew the lease while MAPPED. Call every <= 100 ms.
	void poll(uint64_t now);
	/// After ASK_PERMANENT, the player allowed a permanent mapping: it is recorded in the record
	/// file first, then made.
	void allowPermanent(uint64_t now);
	/// Delete the mapping (best effort: PCP/NAT-PMP lifetime-0 requests, UPnP DeletePortMapping
	/// waiting at most ~1 s) and go back to IDLE. A deleted permanent mapping leaves the record
	/// file.
	void close();

	State state() const { return m_state; }
	Method method() const { return m_method; }
	/// The public address and port of the mapping (MAPPED only).
	Addr external() const { return m_external; }
	bool permanent() const { return m_permanent; }
	/// Why it failed (or what it is doing), for the log.
	const std::string &detail() const { return m_detail; }

	/// Delete every permanent mapping recorded in `recordFile` whose router is `gateway` (when
	/// not valid, defaultGatewayV4()), and remove the lines of those deleted. Blocks at most
	/// `timeLimitMs`. Called at GO ONLINE and at game start. Returns the number deleted.
	static int deleteRecorded(const std::string &recordFile, const Addr &gateway, int timeLimitMs = 3000);

	struct Impl;
private:
	void fail(const std::string &why);
	State m_state = IDLE;
	Method m_method = NONE;
	Addr m_external;
	bool m_permanent = false;
	std::string m_detail;
	std::unique_ptr<Impl> m;
};

// ---------------------------------------------------------------- parsers (exposed for tests)
namespace NatParse {

/// A STUN Binding response for transaction `txid`: the XOR-MAPPED-ADDRESS (other attributes
/// skipped). Returns 1 = success with `mapped`, 0 = error response, -1 = malformed / not ours.
int stunResponse(const uint8_t *d, size_t n, const uint8_t txid[12], Addr &mapped);

struct PcpReply {
	uint8_t result = 0;
	uint32_t lifetime = 0;
	Addr external;
};
enum { REPLY_IGNORE, REPLY_UNSUPPORTED, REPLY_ERROR, REPLY_OK };
/// A PCP MAP reply for our nonce and internal port; REPLY_UNSUPPORTED is a NAT-PMP server's
/// "unsupported version" answer (try NAT-PMP next).
int pcpReply(const uint8_t *d, size_t n, const uint8_t nonce[12], uint16_t internalPort, PcpReply &out);
/// NAT-PMP external address reply (12 bytes) and UDP mapping reply (16 bytes).
int natpmpExternal(const uint8_t *d, size_t n, Addr &ext);
int natpmpMap(const uint8_t *d, size_t n, uint16_t internalPort, uint16_t &extPort, uint32_t &lifetime);

/// SSDP search reply: its LOCATION, if it is an InternetGatewayDevice:1 or :2 answer.
bool ssdpReply(const char *d, size_t n, std::string &location);

/// "http://<gateway IPv4>[:port]/path" with the host exactly the gateway's address.
struct HttpUrl {
	Addr host;	///< IPv4 and port
	std::string path;
	std::string str() const;
};
bool httpUrl(const std::string &url, const Addr &gateway, HttpUrl &out);
/// A controlURL: an absolute http URL on the gateway, or a path relative to `base`.
bool controlUrl(const std::string &ref, const HttpUrl &base, const Addr &gateway, HttpUrl &out);

enum { HTTP_MORE, HTTP_OK, HTTP_BAD };
/// An HTTP/1.x response (Content-Length, chunked, or ended by close), at most 16 KB.
int httpResponse(const std::string &data, bool closed, int &status, std::string &body);

/// The strict XML reader: elements with their (direct) text; no DTD, no entities but the five
/// predefined, no CDATA, depth <= 16, attributes checked and ignored.
struct XmlNode {
	std::string name;	///< local name (without a namespace prefix)
	std::string text;
	int parent = -1;
};
bool xml(const char *d, size_t n, std::vector<XmlNode> &nodes);
/// From a device description: the WAN connection service's type and control URL.
bool findWanService(const std::vector<XmlNode> &nodes, std::string &serviceType, std::string &controlUrl, std::string &urlBase);
/// A SOAP reply: 1 = <action>Response (with NewExternalIPAddress text if present), 0 = an
/// UPnPError with `errorCode`, -1 = malformed.
int soapReply(const std::string &body, int status, const std::string &action, int &errorCode, std::string &externalIp);

/// One line of the record file: "UDP <external port> <internal client> <control URL> <service>".
struct Record {
	uint16_t externalPort = 0;
	Addr client;
	std::string controlUrl, serviceType;
	std::string line() const;
};
bool recordLine(const std::string &line, Record &out);

} // namespace NatParse

} // namespace P2P

#endif

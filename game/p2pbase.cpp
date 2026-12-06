/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pbase.cpp: addresses, clock, non-blocking UDP/TCP sockets and the facts about this
**	computer's network (p2pbase.h), for macOS, Linux and Windows.
**
**	Everything parsed here (address text, routing tables, netlink messages) is parsed with
**	checked lengths; nothing is sized from a value read from outside.
*/
#include "p2pbase.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

#ifdef _WIN32
	#ifndef WIN32_LEAN_AND_MEAN
		#define WIN32_LEAN_AND_MEAN
	#endif
	#include <winsock2.h>
	#include <ws2tcpip.h>
	#include <iphlpapi.h>
	#include <windows.h>
	typedef SOCKET SockT;
	#define BAD_SOCK INVALID_SOCKET
	#define closeSock closesocket
	#ifndef SIO_UDP_CONNRESET
		#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
	#endif
#else
	#include <arpa/inet.h>
	#include <errno.h>
	#include <fcntl.h>
	#include <ifaddrs.h>
	#include <net/if.h>
	#include <netdb.h>
	#include <netinet/in.h>
	#include <poll.h>
	#include <sys/ioctl.h>
	#include <sys/socket.h>
	#include <sys/types.h>
	#include <unistd.h>
	typedef int SockT;
	#define BAD_SOCK (-1)
	#define closeSock ::close
	#ifdef __APPLE__
		#include <net/route.h>
		#include <netinet6/in6_var.h>
		#include <sys/sysctl.h>
	#endif
#endif

namespace P2P {

// ---------------------------------------------------------------- clock
uint64_t nowMs()
{
	using namespace std::chrono;
	return (uint64_t)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

int64_t unixTime()
{
	using namespace std::chrono;
	return (int64_t)duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
}

// ---------------------------------------------------------------- platform start
static void netInit()
{
#ifdef _WIN32
	static std::once_flag once;
	std::call_once(once, [] {
		WSADATA wsa;
		WSAStartup(MAKEWORD(2, 2), &wsa);	// never cleaned up: the process ends it
	});
#endif
}

static bool lastErrorWouldBlock()
{
#ifdef _WIN32
	int e = WSAGetLastError();
	return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
#else
	return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == EINTR;
#endif
}

static bool setNonBlocking(SockT s)
{
#ifdef _WIN32
	u_long one = 1;
	return ioctlsocket(s, FIONBIO, &one) == 0;
#else
	int fl = fcntl(s, F_GETFL, 0);
	if (fl < 0 || fcntl(s, F_SETFL, fl | O_NONBLOCK) != 0)
		return false;
	fcntl(s, F_SETFD, FD_CLOEXEC);
	return true;
#endif
}

// ---------------------------------------------------------------- addresses
static const uint8_t MAPPED_PREFIX[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };

static size_t ipLen(uint8_t family) { return family == 4 ? 4 : family == 6 ? 16 : 0; }

bool Addr::sameIp(const Addr &o) const
{
	return family == o.family && valid() && memcmp(ip, o.ip, ipLen(family)) == 0;
}

bool Addr::operator==(const Addr &o) const
{
	if (family != o.family || port != o.port)
		return false;
	return memcmp(ip, o.ip, ipLen(family)) == 0;
}

bool Addr::operator<(const Addr &o) const
{
	if (family != o.family)
		return family < o.family;
	int c = memcmp(ip, o.ip, ipLen(family));
	if (c != 0)
		return c < 0;
	return port < o.port;
}

Addr Addr::v4(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint16_t port)
{
	Addr r;
	r.family = 4;
	r.ip[0] = a; r.ip[1] = b; r.ip[2] = c; r.ip[3] = d;
	r.port = port;
	return r;
}

std::string Addr::ipStr() const
{
	char buf[64];
	if (family == 4) {
		snprintf(buf, sizeof buf, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
		return buf;
	}
	if (family != 6)
		return "-";
	// RFC 5952: lower case, no leading zeros, the longest run (>= 2) of zero groups as "::".
	uint16_t g[8];
	for (int i = 0; i < 8; ++i)
		g[i] = (uint16_t)((ip[2 * i] << 8) | ip[2 * i + 1]);
	int bestAt = -1, bestLen = 0;
	for (int i = 0; i < 8;) {
		if (g[i] != 0) { ++i; continue; }
		int j = i;
		while (j < 8 && g[j] == 0)
			++j;
		if (j - i > bestLen && j - i >= 2) { bestAt = i; bestLen = j - i; }
		i = j;
	}
	std::string s;
	for (int i = 0; i < 8; ++i) {
		if (i == bestAt) {
			s += "::";
			i += bestLen - 1;
			continue;
		}
		if (!s.empty() && s.back() != ':')
			s += ':';
		snprintf(buf, sizeof buf, "%x", g[i]);
		s += buf;
	}
	return s;
}

std::string Addr::str() const
{
	if (family == 6)
		return "[" + ipStr() + "]:" + std::to_string(port);
	return ipStr() + ":" + std::to_string(port);
}

static bool isDigit(char c) { return c >= '0' && c <= '9'; }
static int hexVal(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

/// Exactly four decimal octets, no leading zeros (so "010" can't mean octal or decimal).
static bool parseV4(const char *s, size_t n, uint8_t out[4])
{
	size_t i = 0;
	for (int part = 0; part < 4; ++part) {
		if (part > 0) {
			if (i >= n || s[i] != '.')
				return false;
			++i;
		}
		size_t start = i;
		unsigned v = 0;
		while (i < n && isDigit(s[i]) && i - start < 4) {
			v = v * 10 + (unsigned)(s[i] - '0');
			++i;
		}
		size_t len = i - start;
		if (len == 0 || len > 3 || v > 255 || (len > 1 && s[start] == '0'))
			return false;
		out[part] = (uint8_t)v;
	}
	return i == n;
}

static bool parseV6(const char *s, size_t n, uint8_t out[16])
{
	if (n < 2 || n > 45)
		return false;
	uint16_t head[8], tail[8];
	int nh = 0, nt = 0;
	bool dbl = false;
	size_t i = 0;
	if (s[0] == ':') {
		if (s[1] != ':')
			return false;
		dbl = true;
		i = 2;
	}
	while (i < n) {
		size_t j = i;
		while (j < n && s[j] != ':')
			++j;
		if (j == i)
			return false;
		uint16_t *dst = dbl ? tail : head;
		int &cnt = dbl ? nt : nh;
		bool dotted = false;
		for (size_t k = i; k < j; ++k)
			if (s[k] == '.')
				dotted = true;
		if (dotted) {
			uint8_t v4[4];
			if (j != n || !parseV4(s + i, j - i, v4) || nh + nt + 2 > 8)
				return false;
			dst[cnt++] = (uint16_t)((v4[0] << 8) | v4[1]);
			dst[cnt++] = (uint16_t)((v4[2] << 8) | v4[3]);
			i = n;
			break;
		}
		if (j - i > 4 || nh + nt >= 8)
			return false;
		unsigned v = 0;
		for (size_t k = i; k < j; ++k) {
			int h = hexVal(s[k]);
			if (h < 0)
				return false;
			v = (v << 4) | (unsigned)h;
		}
		dst[cnt++] = (uint16_t)v;
		if (j == n) {
			i = n;
			break;
		}
		if (j + 1 < n && s[j + 1] == ':') {
			if (dbl)
				return false;
			dbl = true;
			i = j + 2;
		} else {
			i = j + 1;
			if (i == n)
				return false;	// a single trailing colon
		}
	}
	int total = nh + nt;
	if (dbl ? total > 7 : total != 8)
		return false;
	memset(out, 0, 16);
	for (int k = 0; k < nh; ++k) {
		out[2 * k] = (uint8_t)(head[k] >> 8);
		out[2 * k + 1] = (uint8_t)head[k];
	}
	for (int k = 0; k < nt; ++k) {
		int at = 8 - nt + k;
		out[2 * at] = (uint8_t)(tail[k] >> 8);
		out[2 * at + 1] = (uint8_t)tail[k];
	}
	return true;
}

static bool parsePort(const char *s, size_t n, uint16_t &port)
{
	if (n == 0 || n > 5 || s[0] == '0')
		return false;
	unsigned v = 0;
	for (size_t i = 0; i < n; ++i) {
		if (!isDigit(s[i]))
			return false;
		v = v * 10 + (unsigned)(s[i] - '0');
	}
	if (v < 1 || v > 65535)
		return false;
	port = (uint16_t)v;
	return true;
}

bool Addr::parse(const std::string &text, Addr &out)
{
	out = Addr();
	const char *s = text.data();
	size_t n = text.size();
	if (n == 0 || n > 64)
		return false;
	Addr r;
	if (s[0] == '[') {
		size_t close = 1;
		while (close < n && s[close] != ']')
			++close;
		if (close >= n || !parseV6(s + 1, close - 1, r.ip))
			return false;
		r.family = 6;
		if (close + 1 < n) {
			if (s[close + 1] != ':' || !parsePort(s + close + 2, n - close - 2, r.port))
				return false;
		}
	} else {
		size_t colons = 0, lastColon = 0;
		for (size_t i = 0; i < n; ++i)
			if (s[i] == ':') {
				++colons;
				lastColon = i;
			}
		if (colons == 0) {
			if (!parseV4(s, n, r.ip))
				return false;
			r.family = 4;
		} else if (colons == 1) {
			if (!parseV4(s, lastColon, r.ip) || !parsePort(s + lastColon + 1, n - lastColon - 1, r.port))
				return false;
			r.family = 4;
		} else {
			if (!parseV6(s, n, r.ip))
				return false;
			r.family = 6;
		}
	}
	if (r.family == 6 && memcmp(r.ip, MAPPED_PREFIX, 12) == 0) {
		uint8_t v4[4];
		memcpy(v4, r.ip + 12, 4);
		memset(r.ip, 0, 16);
		memcpy(r.ip, v4, 4);
		r.family = 4;
	}
	out = r;
	return true;
}

static AddrClass classifyV4(const uint8_t *a)
{
	uint8_t b0 = a[0], b1 = a[1], b2 = a[2];
	if (b0 == 0)
		return (a[1] | a[2] | a[3]) == 0 ? ADDR_UNSPECIFIED : ADDR_RESERVED;	// 0/8 "this network"
	if (b0 == 127)
		return ADDR_LOOPBACK;
	if (b0 == 10 || (b0 == 172 && (b1 & 0xf0) == 16) || (b0 == 192 && b1 == 168))
		return ADDR_PRIVATE;
	if (b0 == 100 && (b1 & 0xc0) == 64)
		return ADDR_SHARED_CGNAT;
	if (b0 == 169 && b1 == 254)
		return ADDR_LINK_LOCAL;
	if ((b0 & 0xf0) == 224)
		return ADDR_MULTICAST;
	if (b0 == 255 && b1 == 255 && b2 == 255 && a[3] == 255)
		return ADDR_BROADCAST;
	if ((b0 & 0xf0) == 240)
		return ADDR_RESERVED;	// 240/4 (future use)
	if ((b0 == 192 && b1 == 0 && b2 == 2) || (b0 == 198 && b1 == 51 && b2 == 100) || (b0 == 203 && b1 == 0 && b2 == 113))
		return ADDR_DOCUMENTATION;
	if (b0 == 198 && (b1 & 0xfe) == 18)
		return ADDR_RESERVED;	// 198.18/15 benchmarking
	if (b0 == 192 && b1 == 0 && b2 == 0)
		return ADDR_RESERVED;	// 192.0.0/24 IETF protocol assignments
	if (b0 == 192 && b1 == 88 && b2 == 99)
		return ADDR_RESERVED;	// 192.88.99/24 deprecated 6to4 relay anycast
	return ADDR_GLOBAL;
}

AddrClass classify(const Addr &a)
{
	if (a.family == 4)
		return classifyV4(a.ip);
	if (a.family != 6)
		return ADDR_INVALID;
	const uint8_t *p = a.ip;
	static const uint8_t zero[16] = {};
	if (memcmp(p, zero, 16) == 0)
		return ADDR_UNSPECIFIED;
	if (memcmp(p, zero, 15) == 0 && p[15] == 1)
		return ADDR_LOOPBACK;
	if (memcmp(p, MAPPED_PREFIX, 12) == 0)
		return classifyV4(p + 12);	// ::ffff:0:0/96, IPv4-mapped: the IPv4 address decides
	if (memcmp(p, zero, 12) == 0) {
		// ::/96 IPv4-compatible (deprecated, never routed): the class of the IPv4 address
		// when it is a special one, otherwise reserved.
		AddrClass c = classifyV4(p + 12);
		return c == ADDR_GLOBAL ? ADDR_RESERVED : c;
	}
	if (p[0] == 0xff)
		return ADDR_MULTICAST;
	if (p[0] == 0xfe && (p[1] & 0xc0) == 0x80)
		return ADDR_LINK_LOCAL;
	if ((p[0] & 0xfe) == 0xfc)
		return ADDR_ULA;
	if (p[0] == 0x00 && p[1] == 0x64 && p[2] == 0xff && p[3] == 0x9b) {
		static const uint8_t z8[8] = {};
		if (memcmp(p + 4, z8, 8) == 0)
			return classifyV4(p + 12);	// 64:ff9b::/96 NAT64: global only if the IPv4 is
		return ADDR_RESERVED;	// 64:ff9b:1::/48 local-use NAT64 and the rest
	}
	if (p[0] == 0x20 && p[1] == 0x01 && p[2] == 0x0d && p[3] == 0xb8)
		return ADDR_DOCUMENTATION;	// 2001:db8::/32
	if (p[0] == 0x3f && p[1] == 0xff && (p[2] & 0xf0) == 0)
		return ADDR_DOCUMENTATION;	// 3fff::/20 (RFC 9637)
	if (p[0] == 0x20 && p[1] == 0x01 && (p[2] & 0xfe) == 0)
		return ADDR_RESERVED;	// 2001::/23 IETF protocol assignments, incl. Teredo 2001::/32
	if (p[0] == 0x20 && p[1] == 0x02) {
		AddrClass c = classifyV4(p + 2);	// 2002::/16 6to4: global only if the IPv4 is
		return c;
	}
	if ((p[0] & 0xe0) != 0x20)
		return ADDR_RESERVED;	// outside 2000::/3, the only global unicast block
	return ADDR_GLOBAL;
}

bool acceptableRemote(const Addr &a)
{
	// (tests only, PORT_TEST_LOOPBACK=1: two copies of the game on one computer reach each other
	// through 127.0.0.1; a player can't turn this on in someone else's game)
	static const bool loopback = getenv("PORT_TEST_LOOPBACK") != NULL;
	if (loopback && a.valid() && a.port >= 1024 && classify(a) == ADDR_LOOPBACK) return true;
	return a.valid() && a.port >= 1024 && classify(a) == ADDR_GLOBAL;
}

// ---------------------------------------------------------------- sockaddr conversion
static bool toSockaddr(const Addr &a, sockaddr_storage &ss, socklen_t &len)
{
	memset(&ss, 0, sizeof ss);
	if (a.family == 4) {
		sockaddr_in *s4 = (sockaddr_in *)&ss;
		s4->sin_family = AF_INET;
		s4->sin_port = htons(a.port);
		memcpy(&s4->sin_addr, a.ip, 4);
		len = sizeof(sockaddr_in);
#ifdef __APPLE__
		s4->sin_len = sizeof(sockaddr_in);
#endif
		return true;
	}
	if (a.family == 6) {
		sockaddr_in6 *s6 = (sockaddr_in6 *)&ss;
		s6->sin6_family = AF_INET6;
		s6->sin6_port = htons(a.port);
		memcpy(&s6->sin6_addr, a.ip, 16);
		len = sizeof(sockaddr_in6);
#ifdef __APPLE__
		s6->sin6_len = sizeof(sockaddr_in6);
#endif
		return true;
	}
	return false;
}

static Addr fromSockaddr(const sockaddr *sa, size_t len)
{
	Addr a;
	if (!sa)
		return a;
	if (sa->sa_family == AF_INET && len >= sizeof(sockaddr_in)) {
		const sockaddr_in *s4 = (const sockaddr_in *)sa;
		a.family = 4;
		memcpy(a.ip, &s4->sin_addr, 4);
		a.port = ntohs(s4->sin_port);
	} else if (sa->sa_family == AF_INET6 && len >= sizeof(sockaddr_in6)) {
		const sockaddr_in6 *s6 = (const sockaddr_in6 *)sa;
		a.family = 6;
		memcpy(a.ip, &s6->sin6_addr, 16);
		a.port = ntohs(s6->sin6_port);
		if (memcmp(a.ip, MAPPED_PREFIX, 12) == 0) {
			uint8_t v4[4];
			memcpy(v4, a.ip + 12, 4);
			memset(a.ip, 0, 16);
			memcpy(a.ip, v4, 4);
			a.family = 4;
		}
	}
	return a;
}

/// Wait until the socket is readable (or writable), up to ms. True if ready.
static bool waitSock(SockT s, int ms, bool write)
{
	if (ms < 0)
		ms = 0;
#ifdef _WIN32
	fd_set fs, es;
	FD_ZERO(&fs);
	FD_ZERO(&es);
	FD_SET(s, &fs);
	FD_SET(s, &es);
	timeval tv;
	tv.tv_sec = ms / 1000;
	tv.tv_usec = (ms % 1000) * 1000;
	int r = select(0, write ? nullptr : &fs, write ? &fs : nullptr, &es, &tv);
	return r > 0;
#else
	pollfd p;
	p.fd = s;
	p.events = write ? POLLOUT : POLLIN;
	p.revents = 0;
	int r;
	do
		r = poll(&p, 1, ms);
	while (r < 0 && errno == EINTR);
	return r > 0;
#endif
}

// ---------------------------------------------------------------- UDP
namespace {

class RealUdp : public UdpSocket {
public:
	RealUdp(SockT s, uint8_t fam) : m_s(s), m_family(fam) {}
	~RealUdp() override { closeSock(m_s); }

	bool sendTo(const Addr &to, const void *data, size_t len) override
	{
		if (to.family != m_family || len > 65000)
			return false;
		sockaddr_storage ss;
		socklen_t sl;
		if (!toSockaddr(to, ss, sl))
			return false;
#ifdef _WIN32
		int r = ::sendto(m_s, (const char *)data, (int)len, 0, (const sockaddr *)&ss, sl);
#else
		ssize_t r;
		do
			r = ::sendto(m_s, data, len, 0, (const sockaddr *)&ss, sl);
		while (r < 0 && errno == EINTR);
#endif
		return r == (decltype(r))len;
	}

	int recvFrom(Addr &from, void *buf, size_t cap) override
	{
		// At most a bounded number of oversized or broken datagrams are skipped per call.
		for (int tries = 0; tries < 64; ++tries) {
			uint8_t tmp[2048];
			sockaddr_storage ss;
			memset(&ss, 0, sizeof ss);
			bool trunc = false;
			long n;
#ifdef _WIN32
			int sl = sizeof ss;
			n = ::recvfrom(m_s, (char *)tmp, (int)sizeof tmp, 0, (sockaddr *)&ss, &sl);
			if (n < 0) {
				int e = WSAGetLastError();
				if (e == WSAEMSGSIZE)
					continue;	// longer than our buffer: dropped
				if (e == WSAECONNRESET)
					continue;	// an ICMP report about an earlier send
				return -1;
			}
			size_t slen = (size_t)sl;
#else
			iovec iov;
			iov.iov_base = tmp;
			iov.iov_len = sizeof tmp;
			msghdr mh;
			memset(&mh, 0, sizeof mh);
			mh.msg_name = &ss;
			mh.msg_namelen = sizeof ss;
			mh.msg_iov = &iov;
			mh.msg_iovlen = 1;
			n = (long)::recvmsg(m_s, &mh, 0);
			if (n < 0) {
				if (errno == EINTR)
					continue;
				if (errno == ECONNREFUSED)
					continue;
				return -1;
			}
			trunc = (mh.msg_flags & MSG_TRUNC) != 0;
			size_t slen = mh.msg_namelen;
#endif
			if (trunc || (size_t)n > cap || (size_t)n > sizeof tmp)
				continue;	// never delivered truncated
			from = fromSockaddr((const sockaddr *)&ss, slen);
			if (!from.valid())
				continue;
			if (n > 0)
				memcpy(buf, tmp, (size_t)n);
			return (int)n;
		}
		return -1;
	}

	Addr localAddr() const override
	{
		sockaddr_storage ss;
		memset(&ss, 0, sizeof ss);
		socklen_t sl = sizeof ss;
		if (getsockname(m_s, (sockaddr *)&ss, &sl) != 0)
			return Addr();
		return fromSockaddr((const sockaddr *)&ss, (size_t)sl);
	}

	bool wait(int ms) override { return waitSock(m_s, ms, false); }

private:
	SockT m_s;
	uint8_t m_family;
};

} // namespace

std::unique_ptr<UdpSocket> openUdp(const Addr &bind)
{
	netInit();
	if (!bind.valid())
		return nullptr;
	SockT s = ::socket(bind.family == 6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s == BAD_SOCK)
		return nullptr;
	if (bind.family == 6) {
		int one = 1;
		if (setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&one, sizeof one) != 0) {
			closeSock(s);
			return nullptr;
		}
	}
#ifdef _WIN32
	{
		BOOL off = FALSE;
		DWORD ret = 0;
		WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof off, nullptr, 0, &ret, nullptr, nullptr);
	}
#endif
	sockaddr_storage ss;
	socklen_t sl;
	if (!setNonBlocking(s) || !toSockaddr(bind, ss, sl) || ::bind(s, (const sockaddr *)&ss, sl) != 0) {
		closeSock(s);
		return nullptr;
	}
	return std::unique_ptr<UdpSocket>(new RealUdp(s, bind.family));
}

// ---------------------------------------------------------------- TCP
namespace {

class RealTcp : public TcpSocket {
public:
	RealTcp(SockT s, const Addr &to, State st) : m_s(s), m_remote(to), m_state(st) {}
	~RealTcp() override { close(); }

	State state() override
	{
		if (m_state == CONNECTING && waitSock(m_s, 0, true)) {
			int err = 0;
			socklen_t len = sizeof err;
			if (getsockopt(m_s, SOL_SOCKET, SO_ERROR, (char *)&err, &len) != 0 || err != 0)
				close();
			else
				m_state = OPEN;
		}
		return m_state;
	}

	int send(const void *data, size_t len) override
	{
		State st = state();
		if (st == CLOSED)
			return -1;
		if (st == CONNECTING || len == 0)
			return 0;
		if (len > 65536)
			len = 65536;
#ifdef _WIN32
		int r = ::send(m_s, (const char *)data, (int)len, 0);
#elif defined(MSG_NOSIGNAL)
		ssize_t r = ::send(m_s, data, len, MSG_NOSIGNAL);
#else
		ssize_t r = ::send(m_s, data, len, 0);
#endif
		if (r < 0) {
			if (lastErrorWouldBlock())
				return 0;
			close();
			return -1;
		}
		return (int)r;
	}

	int recv(void *buf, size_t cap) override
	{
		State st = state();
		if (st == CLOSED)
			return -1;
		if (st == CONNECTING || cap == 0)
			return 0;
		if (cap > 65536)
			cap = 65536;
#ifdef _WIN32
		int r = ::recv(m_s, (char *)buf, (int)cap, 0);
#else
		ssize_t r = ::recv(m_s, buf, cap, 0);
#endif
		if (r < 0) {
			if (lastErrorWouldBlock())
				return 0;
			close();
			return -1;
		}
		if (r == 0) {
			close();
			return -1;
		}
		return (int)r;
	}

	void close() override
	{
		if (m_s != BAD_SOCK) {
			closeSock(m_s);
			m_s = BAD_SOCK;
		}
		m_state = CLOSED;
	}

	Addr remoteAddr() const override { return m_remote; }

private:
	SockT m_s;
	Addr m_remote;
	State m_state;
};

} // namespace

std::unique_ptr<TcpSocket> connectTcp(const Addr &to)
{
	netInit();
	if (!to.valid() || to.port == 0)
		return nullptr;
	SockT s = ::socket(to.family == 6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == BAD_SOCK)
		return nullptr;
#ifdef SO_NOSIGPIPE
	{
		int one = 1;
		setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
	}
#endif
	sockaddr_storage ss;
	socklen_t sl;
	if (!setNonBlocking(s) || !toSockaddr(to, ss, sl)) {
		closeSock(s);
		return nullptr;
	}
	TcpSocket::State st = TcpSocket::CONNECTING;
	if (::connect(s, (const sockaddr *)&ss, sl) == 0)
		st = TcpSocket::OPEN;
	else if (!lastErrorWouldBlock())
		st = TcpSocket::CLOSED;
	return std::unique_ptr<TcpSocket>(new RealTcp(s, to, st));
}

// ---------------------------------------------------------------- name resolution
namespace {
struct ResolveState {
	std::mutex mu;
	std::condition_variable cv;
	bool done = false;
	std::vector<Addr> result;
};
} // namespace

static bool plausibleHostName(const std::string &h)
{
	if (h.empty() || h.size() > 253 || h[0] == '-' || h[0] == '.')
		return false;
	for (char c : h)
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || isDigit(c) || c == '-' || c == '.'))
			return false;
	return true;
}

std::vector<Addr> resolve(const std::string &host, uint16_t port, int timeoutMs)
{
	std::vector<Addr> out;
	Addr lit;
	if (Addr::parse(host, lit)) {
		if (lit.port == 0)
			lit.port = port;
		out.push_back(lit);
		return out;
	}
	if (!plausibleHostName(host))
		return out;
	netInit();
	std::shared_ptr<ResolveState> st = std::make_shared<ResolveState>();
	try {
		// The thread owns a reference to the shared state and copies of its inputs, so it can
		// finish alone after we stopped waiting.
		std::thread([st, host, port] {
			std::vector<Addr> res;
			addrinfo hints;
			memset(&hints, 0, sizeof hints);
			hints.ai_family = AF_UNSPEC;
			hints.ai_socktype = SOCK_DGRAM;
			hints.ai_protocol = IPPROTO_UDP;
			addrinfo *ai = nullptr;
			if (getaddrinfo(host.c_str(), nullptr, &hints, &ai) == 0 && ai) {
				int count = 0;
				for (addrinfo *p = ai; p && count < 64; p = p->ai_next, ++count) {
					Addr a = fromSockaddr(p->ai_addr, (size_t)p->ai_addrlen);
					if (!a.valid())
						continue;
					a.port = port;
					if (std::find(res.begin(), res.end(), a) == res.end() && res.size() < 16)
						res.push_back(a);
				}
				freeaddrinfo(ai);
			}
			std::lock_guard<std::mutex> lk(st->mu);
			st->result.swap(res);
			st->done = true;
			st->cv.notify_all();
		}).detach();
	} catch (...) {
		return out;
	}
	std::unique_lock<std::mutex> lk(st->mu);
	st->cv.wait_for(lk, std::chrono::milliseconds(timeoutMs < 0 ? 0 : timeoutMs), [&] { return st->done; });
	if (st->done)
		out = st->result;
	return out;
}

// ---------------------------------------------------------------- local network facts
namespace Detail {

struct NlAddr {
	uint32_t index = 0;
	uint8_t family = 0;	// AF_INET6 value of the platform is not needed: 10 on Linux
	uint8_t addr[16] = {};
	uint32_t flags = 0;
};

static uint16_t rd16(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

/// Parses one buffer of netlink RTM_NEWADDR messages (host byte order, 4-byte aligned) for
/// IPv6 addresses (ifa_family 10). Sets `done` on NLMSG_DONE or NLMSG_ERROR. Returns false if
/// the buffer is malformed. Compiled everywhere so it can be fuzzed.
bool parseNetlinkAddrs(const uint8_t *buf, size_t len, std::vector<NlAddr> &out, bool &done)
{
	const size_t NLHDR = 16, IFA = 8;
	size_t off = 0;
	while (off + NLHDR <= len) {
		uint32_t mlen = rd32(buf + off);
		uint16_t type = rd16(buf + off + 4);
		if (mlen < NLHDR || mlen > len - off)
			return false;
		if (type == 3 /*NLMSG_DONE*/ || type == 2 /*NLMSG_ERROR*/) {
			done = true;
			return true;
		}
		if (type == 20 /*RTM_NEWADDR*/ && mlen >= NLHDR + IFA) {
			const uint8_t *ifa = buf + off + NLHDR;
			NlAddr a;
			a.family = ifa[0];
			a.flags = ifa[2];
			a.index = rd32(ifa + 4);
			bool have = false;
			size_t ao = NLHDR + IFA;
			while (ao + 4 <= mlen) {
				const uint8_t *rta = buf + off + ao;
				uint16_t rlen = rd16(rta), rtype = rd16(rta + 2);
				if (rlen < 4 || rlen > mlen - ao)
					return false;
				if (rtype == 1 /*IFA_ADDRESS*/ && rlen == 4 + 16) {
					memcpy(a.addr, rta + 4, 16);
					have = true;
				} else if (rtype == 8 /*IFA_FLAGS*/ && rlen == 4 + 4) {
					a.flags = rd32(rta + 4);
				}
				size_t step = ((size_t)rlen + 3) & ~(size_t)3;
				if (step > mlen - ao)
					break;
				ao += step;
			}
			if (have && a.family == 10 && out.size() < 1024)
				out.push_back(a);
		}
		size_t step = ((size_t)mlen + 3) & ~(size_t)3;
		if (step > len - off)
			break;
		off += step;
	}
	return true;
}

/// Parses /proc/net/route text: the gateway of the IPv4 default route with the lowest metric.
bool parseProcNetRoute(const std::string &text, uint8_t gw[4])
{
	bool found = false;
	unsigned long bestMetric = 0;
	size_t pos = 0;
	int lineNo = 0;
	while (pos < text.size() && lineNo < 4096) {
		size_t eol = text.find('\n', pos);
		if (eol == std::string::npos)
			eol = text.size();
		std::string line = text.substr(pos, eol - pos);
		pos = eol + 1;
		if (lineNo++ == 0)
			continue;	// header
		// Iface Destination Gateway Flags RefCnt Use Metric Mask MTU Window IRTT
		std::vector<std::string> f;
		size_t i = 0;
		while (i < line.size() && f.size() < 12) {
			while (i < line.size() && (line[i] == ' ' || line[i] == '\t'))
				++i;
			size_t st = i;
			while (i < line.size() && line[i] != ' ' && line[i] != '\t')
				++i;
			if (i > st)
				f.push_back(line.substr(st, i - st));
		}
		if (f.size() < 8)
			continue;
		auto hex32 = [](const std::string &s, unsigned long &v) {
			if (s.empty() || s.size() > 8)
				return false;
			v = 0;
			for (char c : s) {
				int h = hexVal(c);
				if (h < 0)
					return false;
				v = (v << 4) | (unsigned long)h;
			}
			return true;
		};
		auto dec = [](const std::string &s, unsigned long &v) {
			if (s.empty() || s.size() > 9)
				return false;
			v = 0;
			for (char c : s) {
				if (!isDigit(c))
					return false;
				v = v * 10 + (unsigned long)(c - '0');
			}
			return true;
		};
		unsigned long dst, gwv, flags, metric, mask;
		if (!hex32(f[1], dst) || !hex32(f[2], gwv) || !hex32(f[3], flags) || !dec(f[6], metric) || !hex32(f[7], mask))
			continue;
		if (dst != 0 || mask != 0 || (flags & 0x3) != 0x3 || gwv == 0)
			continue;	// not an up default route through a gateway
		if (found && metric >= bestMetric)
			continue;
		// The kernel prints the address as the 32-bit value in host byte order (little-endian
		// on every machine this runs on): "0101A8C0" is 192.168.1.1.
		uint32_t v = (uint32_t)gwv;
		gw[0] = (uint8_t)v;
		gw[1] = (uint8_t)(v >> 8);
		gw[2] = (uint8_t)(v >> 16);
		gw[3] = (uint8_t)(v >> 24);
		found = true;
		bestMetric = metric;
	}
	return found;
}

#ifdef __APPLE__
/// Parses a routing table dump (sysctl NET_RT_FLAGS) for the IPv4 default gateway. Routes
/// without an interface scope are preferred.
bool parseRouteDump(const uint8_t *buf, size_t len, uint8_t gw[4])
{
	bool found = false, foundUnscoped = false;
	size_t off = 0;
	int count = 0;
	while (off + sizeof(rt_msghdr) <= len && count++ < 100000) {
		rt_msghdr rtm;
		memcpy(&rtm, buf + off, sizeof rtm);
		if (rtm.rtm_msglen < sizeof(rt_msghdr) || rtm.rtm_msglen > len - off)
			return found;
		if (rtm.rtm_version == RTM_VERSION && (rtm.rtm_flags & RTF_GATEWAY) && (rtm.rtm_flags & RTF_UP)) {
			const uint8_t *sp = buf + off + sizeof(rt_msghdr);
			const uint8_t *end = buf + off + rtm.rtm_msglen;
			const uint8_t *sas[RTAX_MAX] = {};
			size_t salen[RTAX_MAX] = {};
			bool ok = true;
			for (int i = 0; i < RTAX_MAX && ok; ++i) {
				if (!(rtm.rtm_addrs & (1 << i)))
					continue;
				if (sp >= end) { ok = false; break; }
				size_t l = sp[0];	// sa_len
				size_t step = l == 0 ? 4 : ((l + 3) & ~(size_t)3);
				if (step > (size_t)(end - sp)) { ok = false; break; }
				sas[i] = sp;
				salen[i] = l;
				sp += step;
			}
			if (ok && sas[RTAX_DST] && sas[RTAX_GATEWAY]) {
				const uint8_t *d = sas[RTAX_DST], *g = sas[RTAX_GATEWAY];
				bool dstDefault = salen[RTAX_DST] >= 8 && d[1] == AF_INET && (d[4] | d[5] | d[6] | d[7]) == 0;
				bool maskZero = true;
				if (sas[RTAX_NETMASK]) {
					const uint8_t *m = sas[RTAX_NETMASK];
					for (size_t i = 4; i < salen[RTAX_NETMASK] && i < 8; ++i)
						if (m[i])
							maskZero = false;
				}
				bool gwV4 = salen[RTAX_GATEWAY] >= 8 && g[1] == AF_INET;
				if (dstDefault && maskZero && gwV4) {
					bool unscoped = !(rtm.rtm_flags & RTF_IFSCOPE);
					if (!found || (unscoped && !foundUnscoped)) {
						memcpy(gw, g + 4, 4);
						found = true;
						foundUnscoped = unscoped;
					}
				}
			}
		}
		off += rtm.rtm_msglen;
	}
	return found;
}
#endif

} // namespace Detail

static bool isEui64(const uint8_t *ip) { return ip[11] == 0xff && ip[12] == 0xfe; }

#if defined(__linux__)
/// The flags of every IPv6 address, from netlink (getifaddrs doesn't give them).
static std::vector<Detail::NlAddr> netlinkV6Flags()
{
	std::vector<Detail::NlAddr> out;
	int s = ::socket(16 /*AF_NETLINK*/, SOCK_RAW | SOCK_CLOEXEC, 0 /*NETLINK_ROUTE*/);
	if (s < 0)
		return out;
	struct {
		uint32_t len; uint16_t type, flags; uint32_t seq, pid;
		uint8_t family, prefixlen, aflags, scope; uint32_t index;
	} req;
	memset(&req, 0, sizeof req);
	req.len = sizeof req;
	req.type = 22;	// RTM_GETADDR
	req.flags = 0x1 | 0x300;	// NLM_F_REQUEST | NLM_F_DUMP
	req.seq = 1;
	req.family = AF_INET6;
	sockaddr_storage kern;
	memset(&kern, 0, sizeof kern);
	kern.ss_family = 16;
	if (::sendto(s, &req, sizeof req, 0, (sockaddr *)&kern, 12 /*sizeof sockaddr_nl*/) != (ssize_t)sizeof req) {
		::close(s);
		return out;
	}
	bool done = false;
	uint64_t deadline = nowMs() + 1000;
	std::vector<uint8_t> buf(32768);
	while (!done && nowMs() < deadline) {
		pollfd p = { s, POLLIN, 0 };
		if (poll(&p, 1, 200) <= 0)
			continue;
		ssize_t n = ::recv(s, buf.data(), buf.size(), MSG_DONTWAIT);
		if (n <= 0)
			break;
		if (!Detail::parseNetlinkAddrs(buf.data(), (size_t)n, out, done))
			break;
	}
	::close(s);
	return out;
}
#endif

std::vector<LocalAddr> localAddresses()
{
	std::vector<LocalAddr> out;
#ifdef _WIN32
	ULONG size = 16384;
	std::vector<uint8_t> buf;
	ULONG r = ERROR_BUFFER_OVERFLOW;
	for (int tries = 0; tries < 4 && r == ERROR_BUFFER_OVERFLOW; ++tries) {
		if (size > 4 * 1024 * 1024)
			break;
		buf.assign(size, 0);
		r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
			nullptr, (IP_ADAPTER_ADDRESSES *)buf.data(), &size);
	}
	if (r != NO_ERROR)
		return out;
	for (IP_ADAPTER_ADDRESSES *ad = (IP_ADAPTER_ADDRESSES *)buf.data(); ad; ad = ad->Next) {
		if (ad->OperStatus != IfOperStatusUp || ad->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
			continue;
		std::string name;
		if (ad->FriendlyName) {
			char tmp[256];
			int n = WideCharToMultiByte(CP_UTF8, 0, ad->FriendlyName, -1, tmp, sizeof tmp, nullptr, nullptr);
			if (n > 0)
				name.assign(tmp, (size_t)n - 1);
		}
		for (IP_ADAPTER_UNICAST_ADDRESS *u = ad->FirstUnicastAddress; u; u = u->Next) {
			if (u->DadState == IpDadStateTentative || u->DadState == IpDadStateDuplicate || u->DadState == IpDadStateInvalid)
				continue;
			LocalAddr la;
			la.addr = fromSockaddr(u->Address.lpSockaddr, (size_t)u->Address.iSockaddrLength);
			if (!la.addr.valid() || classify(la.addr) == ADDR_LOOPBACK)
				continue;
			la.addr.port = 0;
			la.interfaceName = name;
			if (la.addr.family == 6) {
				la.temporary = u->SuffixOrigin == IpSuffixOriginRandom;
				la.deprecated = u->DadState == IpDadStateDeprecated || u->PreferredLifetime == 0;
				la.eui64 = isEui64(la.addr.ip) || u->SuffixOrigin == IpSuffixOriginLinkLayerAddress;
			}
			out.push_back(la);
			if (out.size() >= 256)
				return out;
		}
	}
#else
	ifaddrs *ifa = nullptr;
	if (getifaddrs(&ifa) != 0)
		return out;
#if defined(__linux__)
	std::vector<Detail::NlAddr> nl = netlinkV6Flags();
#endif
#if defined(__APPLE__)
	int s6 = ::socket(AF_INET6, SOCK_DGRAM, 0);
#endif
	for (ifaddrs *p = ifa; p; p = p->ifa_next) {
		if (!p->ifa_addr || !(p->ifa_flags & IFF_UP) || (p->ifa_flags & IFF_LOOPBACK))
			continue;
		int fam = p->ifa_addr->sa_family;
		if (fam != AF_INET && fam != AF_INET6)
			continue;
		LocalAddr la;
		la.addr = fromSockaddr(p->ifa_addr, fam == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6));
		if (!la.addr.valid() || classify(la.addr) == ADDR_LOOPBACK)
			continue;
		la.addr.port = 0;
		la.interfaceName = p->ifa_name ? p->ifa_name : "";
		if (la.addr.family == 6) {
			la.eui64 = isEui64(la.addr.ip);
#if defined(__APPLE__)
			if (s6 >= 0 && p->ifa_name) {
				in6_ifreq ifr;
				memset(&ifr, 0, sizeof ifr);
				strlcpy(ifr.ifr_name, p->ifa_name, sizeof ifr.ifr_name);
				memcpy(&ifr.ifr_addr, p->ifa_addr, sizeof(sockaddr_in6));
				if (ioctl(s6, SIOCGIFAFLAG_IN6, &ifr) == 0) {
					int fl = ifr.ifr_ifru.ifru_flags6;
					if (fl & (IN6_IFF_TENTATIVE | IN6_IFF_DUPLICATED | IN6_IFF_DETACHED))
						continue;
					la.temporary = (fl & IN6_IFF_TEMPORARY) != 0;
					la.deprecated = (fl & IN6_IFF_DEPRECATED) != 0;
				}
			}
#elif defined(__linux__)
			unsigned idx = p->ifa_name ? if_nametoindex(p->ifa_name) : 0;
			for (const Detail::NlAddr &n : nl) {
				if (n.index == idx && memcmp(n.addr, la.addr.ip, 16) == 0) {
					if (n.flags & (0x08 /*DADFAILED*/ | 0x40 /*TENTATIVE*/))
						la.deprecated = true;	// not usable yet (or ever)
					la.temporary = (n.flags & 0x01 /*IFA_F_TEMPORARY*/) != 0;
					la.deprecated = la.deprecated || (n.flags & 0x20 /*IFA_F_DEPRECATED*/) != 0;
					break;
				}
			}
#endif
		}
		out.push_back(la);
		if (out.size() >= 256)
			break;
	}
#if defined(__APPLE__)
	if (s6 >= 0)
		::close(s6);
#endif
	freeifaddrs(ifa);
#endif
	return out;
}

bool chooseIpv6(Addr &out)
{
	for (const LocalAddr &la : localAddresses()) {
		if (la.addr.family == 6 && la.temporary && !la.deprecated && !la.eui64 && classify(la.addr) == ADDR_GLOBAL) {
			out = la.addr;
			out.port = 0;
			return true;
		}
	}
	return false;
}

bool defaultGatewayV4(Addr &out)
{
	uint8_t gw[4] = {};
	bool ok = false;
#ifdef _WIN32
	ULONG size = 0;
	if (GetIpForwardTable(nullptr, &size, FALSE) == ERROR_INSUFFICIENT_BUFFER && size > 0 && size < 16 * 1024 * 1024) {
		std::vector<uint8_t> buf(size);
		MIB_IPFORWARDTABLE *t = (MIB_IPFORWARDTABLE *)buf.data();
		if (GetIpForwardTable(t, &size, TRUE) == NO_ERROR) {
			DWORD best = 0;
			for (DWORD i = 0; i < t->dwNumEntries; ++i) {
				const MIB_IPFORWARDROW &r = t->table[i];
				if (r.dwForwardDest != 0 || r.dwForwardMask != 0 || r.dwForwardNextHop == 0)
					continue;
				if (ok && r.dwForwardMetric1 >= best)
					continue;
				memcpy(gw, &r.dwForwardNextHop, 4);	// network byte order in memory
				best = r.dwForwardMetric1;
				ok = true;
			}
		}
	}
#elif defined(__APPLE__)
	int mib[6] = { CTL_NET, PF_ROUTE, 0, AF_INET, NET_RT_FLAGS, RTF_GATEWAY };
	size_t len = 0;
	if (sysctl(mib, 6, nullptr, &len, nullptr, 0) == 0 && len > 0 && len < 64 * 1024 * 1024) {
		len += len / 4 + 1024;	// the table can grow between the two calls
		std::vector<uint8_t> buf(len);
		if (sysctl(mib, 6, buf.data(), &len, nullptr, 0) == 0)
			ok = Detail::parseRouteDump(buf.data(), std::min(len, buf.size()), gw);
	}
#else
	FILE *f = fopen("/proc/net/route", "r");
	if (f) {
		std::string text;
		char tmp[4096];
		size_t n;
		while ((n = fread(tmp, 1, sizeof tmp, f)) > 0 && text.size() < 1024 * 1024)
			text.append(tmp, n);
		fclose(f);
		ok = Detail::parseProcNetRoute(text, gw);
	}
#endif
	if (!ok)
		return false;
	out = Addr::v4(gw[0], gw[1], gw[2], gw[3], 0);
	return classify(out) != ADDR_UNSPECIFIED;
}

bool primaryLocalV4(Addr &out)
{
	netInit();
	SockT s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s == BAD_SOCK)
		return false;
	sockaddr_storage ss;
	socklen_t sl;
	toSockaddr(Addr::v4(8, 8, 8, 8, 53), ss, sl);	// connect only picks a route; nothing is sent
	bool ok = false;
	if (::connect(s, (const sockaddr *)&ss, sl) == 0) {
		sockaddr_storage me;
		memset(&me, 0, sizeof me);
		socklen_t ml = sizeof me;
		if (getsockname(s, (sockaddr *)&me, &ml) == 0) {
			Addr a = fromSockaddr((const sockaddr *)&me, (size_t)ml);
			if (a.family == 4 && classify(a) != ADDR_UNSPECIFIED) {
				a.port = 0;
				out = a;
				ok = true;
			}
		}
	}
	closeSock(s);
	return ok;
}

} // namespace P2P

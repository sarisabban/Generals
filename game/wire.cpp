#include "compat.h"
/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
*/
#include "wire.h"
#include "sockets.h"
#include "psettings.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#if !defined(_WIN32)
#	include <poll.h>
#	include <signal.h>
#endif

namespace PortOnline {

// ================================================================== framing
std::string Escape(const std::string &s)
{
	std::string o;
	o.reserve(s.size());
	for (char c : s) {
		switch (c) {
		case '\\': o += "\\\\"; break;
		case '\t': o += "\\t"; break;
		case '\n': o += "\\n"; break;
		case '\r': o += "\\r"; break;
		default: o += c; break;
		}
	}
	return o;
}

std::string Unescape(const std::string &s)
{
	std::string o;
	o.reserve(s.size());
	for (size_t i = 0; i < s.size(); ++i) {
		if (s[i] != '\\' || i + 1 >= s.size()) { o += s[i]; continue; }
		char n = s[++i];
		o += n == 't' ? '\t' : n == 'n' ? '\n' : n == 'r' ? '\r' : n;
	}
	return o;
}

std::string EncodeLine(const Fields &f)
{
	std::string line;
	for (size_t i = 0; i < f.size(); ++i) {
		if (i) line += '\t';
		line += Escape(f[i]);
	}
	line += '\n';
	return line;
}

Fields DecodeLine(const std::string &line)
{
	Fields f;
	size_t start = 0;
	for (;;) {
		size_t tab = line.find('\t', start);
		f.push_back(Unescape(line.substr(start, tab == std::string::npos ? std::string::npos : tab - start)));
		if (tab == std::string::npos) break;
		start = tab + 1;
	}
	return f;
}

int ToInt(const std::string &s, int def)
{
	if (s.empty()) return def;
	char *end = nullptr;
	long v = strtol(s.c_str(), &end, 10);
	return (end && *end == 0) ? (int)v : def;
}

unsigned ToUInt(const std::string &s, unsigned def)
{
	if (s.empty()) return def;
	char *end = nullptr;
	unsigned long v = strtoul(s.c_str(), &end, 10);
	return (end && *end == 0) ? (unsigned)v : def;
}

std::string Str(long long v) { return std::to_string(v); }

// ================================================================== sockets
void SocketsInit()
{
	static std::once_flag once;
	std::call_once(once, [] {
#if defined(_WIN32)
		WSADATA d;
		WSAStartup(MAKEWORD(2, 2), &d);
#else
		signal(SIGPIPE, SIG_IGN);	// writes to closed sockets must not kill the game
#endif
	});
}

bool ResolveIPv4(const std::string &host, uint32_t &addr)
{
	SocketsInit();
	in_addr a;
	if (inet_pton(AF_INET, host.c_str(), &a) == 1) { addr = a.s_addr; return true; }
	addrinfo hints;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET;
	hints.ai_socktype = SOCK_STREAM;
	addrinfo *res = nullptr;
	if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) return false;
	addr = ((sockaddr_in *)res->ai_addr)->sin_addr.s_addr;
	freeaddrinfo(res);
	return true;
}

static void setNonBlocking(SOCKET s, bool on)
{
	unsigned long v = on ? 1 : 0;
	ioctlsocket(s, (long)FIONBIO, &v);
}

static int lastSockError()
{
#if defined(_WIN32)
	return WSAGetLastError();
#else
	return errno;
#endif
}

static bool wouldBlock(int e)
{
#if defined(_WIN32)
	return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS;
#else
	return e == EWOULDBLOCK || e == EAGAIN || e == EINPROGRESS || e == EINTR;
#endif
}

/// Waits until the socket is readable (or writable); false on timeout.
static bool waitSocket(SOCKET s, bool forWrite, int timeoutMs)
{
	fd_set set;
	FD_ZERO(&set);
	FD_SET(s, &set);
	timeval tv;
	tv.tv_sec = timeoutMs / 1000;
	tv.tv_usec = (timeoutMs % 1000) * 1000;
	int r = select((int)s + 1, forWrite ? nullptr : &set, forWrite ? &set : nullptr, nullptr, &tv);
	return r > 0;
}

bool LineConn::connect(const std::string &host, uint16_t port, int timeoutMs)
{
	close();
	SocketsInit();
	uint32_t addr;
	if (!ResolveIPv4(host, addr)) return false;
	SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (s == INVALID_SOCKET) return false;
#if defined(__APPLE__)
	int one = 1;
	setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
	int nodelay = 1;
	setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
	setNonBlocking(s, true);
	sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(port);
	sa.sin_addr.s_addr = addr;
	int r = ::connect(s, (sockaddr *)&sa, sizeof(sa));
	if (r != 0) {
		if (!wouldBlock(lastSockError()) || !waitSocket(s, true, timeoutMs)) { closesocket(s); return false; }
		int err = 0;
		socklen_t len = sizeof(err);
		getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&err, &len);
		if (err != 0) { closesocket(s); return false; }
	}
	m_sock = (intptr_t)s;
	m_in.clear();
	m_out.clear();
	return true;
}

void LineConn::adopt(intptr_t sock)
{
	close();
	m_sock = sock;
	setNonBlocking((SOCKET)sock, true);
#if defined(__APPLE__)
	int one = 1;
	setsockopt((SOCKET)sock, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
	int nodelay = 1;
	setsockopt((SOCKET)sock, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
}

void LineConn::close()
{
	if (m_sock != -1) closesocket((SOCKET)m_sock);
	m_sock = -1;
}

void LineConn::send(const Fields &f) { sendRaw(EncodeLine(f)); }

void LineConn::sendRaw(const std::string &bytes)
{
	if (m_sock == -1) return;
	m_out += bytes;
	flush();
}

bool LineConn::flush()
{
	if (m_sock == -1) return false;
	while (!m_out.empty()) {
#if defined(__linux__)
		const int flags = MSG_NOSIGNAL;
#else
		const int flags = 0;
#endif
		long n = (long)::send((SOCKET)m_sock, m_out.data(), (int)m_out.size(), flags);
		if (n > 0) { m_out.erase(0, (size_t)n); continue; }
		if (n < 0 && wouldBlock(lastSockError())) {
			// keep the rest for later; bound the wait so a stalled peer cannot hang us forever
			if (!waitSocket((SOCKET)m_sock, true, 50)) return true;
			continue;
		}
		close();
		return false;
	}
	return true;
}

bool LineConn::readSome()
{
	if (m_sock == -1) return false;
	char buf[8192];
	for (;;) {
		long n = (long)::recv((SOCKET)m_sock, buf, sizeof(buf), 0);
		if (n > 0) { m_in.append(buf, (size_t)n); if (n < (long)sizeof(buf)) return true; continue; }
		if (n == 0) { close(); return false; }
		if (wouldBlock(lastSockError())) return true;
		close();
		return false;
	}
}

bool LineConn::takeLine(std::string &line)
{
	size_t nl = m_in.find('\n');
	if (nl == std::string::npos) return false;
	line.assign(m_in, 0, nl);
	if (!line.empty() && line.back() == '\r') line.pop_back();
	m_in.erase(0, nl + 1);
	return true;
}

bool LineConn::pump(std::deque<Fields> &out, int waitMs)
{
	if (m_sock == -1) return false;
	flush();
	if (m_sock == -1) return false;
	bool ok = true;
	if (waitMs <= 0 || waitSocket((SOCKET)m_sock, false, waitMs)) ok = readSome();
	std::string line;
	while (takeLine(line)) out.push_back(DecodeLine(line));
	return ok;
}

uint32_t LineConn::localAddress() const
{
	if (m_sock == -1) return 0;
	sockaddr_in sa;
	socklen_t len = sizeof(sa);
	if (getsockname((SOCKET)m_sock, (sockaddr *)&sa, &len) != 0) return 0;
	return sa.sin_addr.s_addr;
}

uint32_t LineConn::remoteAddress() const
{
	if (m_sock == -1) return 0;
	sockaddr_in sa;
	socklen_t len = sizeof(sa);
	if (getpeername((SOCKET)m_sock, (sockaddr *)&sa, &len) != 0) return 0;
	return sa.sin_addr.s_addr;
}

uint16_t LineConn::remotePort() const
{
	if (m_sock == -1) return 0;
	sockaddr_in sa;
	socklen_t len = sizeof(sa);
	if (getpeername((SOCKET)m_sock, (sockaddr *)&sa, &len) != 0) return 0;
	return ntohs(sa.sin_port);
}

// ================================================================== client
bool Client::connect(int timeoutMs)
{
	std::string host;
	uint16_t port;
	ServerAddress(host, port);
	return connectTo(host, port, timeoutMs);
}

bool Client::connectTo(const std::string &host, uint16_t port, int timeoutMs)
{
	close();
	if (!m_conn.connect(host, port, timeoutMs)) return false;
	m_lostReported = false;
	// Greeting: we announce the protocol, the server answers "E hello <publicIP> <publicPort> <challenge>".
	m_conn.send(Fields{ "LOBBY", "1" });
	uint64_t deadline = NowMs() + (uint64_t)timeoutMs;
	while (NowMs() < deadline) {
		if (!pumpOnce(50)) { close(); return false; }
		for (auto it = m_incoming.begin(); it != m_incoming.end(); ++it) {
			if (it->size() >= 3 && (*it)[0] == "E" && (*it)[1] == "hello") {
				m_publicIP = (uint32_t)strtoul((*it)[2].c_str(), nullptr, 10);
				m_challenge = it->size() >= 5 ? (*it)[4] : std::string();
				m_incoming.erase(it);
				return true;
			}
		}
	}
	close();
	return false;
}

void Client::close()
{
	m_conn.close();
	m_incoming.clear();
	m_pending.clear();
}

bool Client::pumpOnce(int waitMs) { return m_conn.pump(m_incoming, waitMs); }

bool Client::call(const std::string &cmd, const Fields &args, Fields &reply, int timeoutMs)
{
	if (!m_conn.isOpen()) return false;
	int id = m_nextId++;
	Fields f{ "R", Str(id), cmd };
	f.insert(f.end(), args.begin(), args.end());
	m_conn.send(f);
	const std::string ids = Str(id);
	uint64_t deadline = NowMs() + (uint64_t)timeoutMs;
	for (;;) {
		for (auto it = m_incoming.begin(); it != m_incoming.end(); ++it) {
			if (it->size() >= 3 && (*it)[0] == "A" && (*it)[1] == ids) {
				reply.assign(it->begin() + 2, it->end());
				m_incoming.erase(it);
				return true;
			}
		}
		if (NowMs() >= deadline) return false;
		if (!pumpOnce(20)) return false;
	}
}

void Client::post(const std::string &cmd, const Fields &args, ReplyFn fn)
{
	if (!m_conn.isOpen()) return;
	int id = m_nextId++;
	Fields f{ "R", Str(id), cmd };
	f.insert(f.end(), args.begin(), args.end());
	if (fn) m_pending[id] = std::move(fn);
	m_conn.send(f);
}

bool Client::dispatch(const std::function<void(const Fields &)> &onEvent)
{
	bool ok = m_conn.isOpen() && pumpOnce(0);
	// Handle what is queued now; handlers may queue more by making calls.
	size_t n = m_incoming.size();
	while (n-- && !m_incoming.empty()) {
		Fields msg = std::move(m_incoming.front());
		m_incoming.pop_front();
		if (msg.size() >= 3 && msg[0] == "A") {
			auto it = m_pending.find(ToInt(msg[1]));
			if (it != m_pending.end()) {
				ReplyFn fn = std::move(it->second);
				m_pending.erase(it);
				Fields reply(msg.begin() + 2, msg.end());
				if (fn) fn(reply);
			}
		} else if (msg.size() >= 2 && msg[0] == "E") {
			if (onEvent) onEvent(Fields(msg.begin() + 1, msg.end()));
		}
	}
	if (!ok && !m_lostReported) {
		m_lostReported = true;
		m_pending.clear();
		return false;
	}
	return true;
}

// ================================================================== configuration
namespace {
std::mutex g_addrMutex;
std::string g_overrideHost;
uint16_t g_overridePort = 0;
}

void SetServerAddress(const std::string &host, uint16_t port)
{
	std::lock_guard<std::mutex> l(g_addrMutex);
	g_overrideHost = host;
	g_overridePort = port;
}

static void parseHostPort(const std::string &s, std::string &host, uint16_t &port)
{
	size_t c = s.rfind(':');
	if (c == std::string::npos) { host = s; port = kDefaultPort; return; }
	host = s.substr(0, c);
	int p = ToInt(s.substr(c + 1), kDefaultPort);
	port = (uint16_t)(p > 0 && p < 65536 ? p : kDefaultPort);
}

void ServerAddress(std::string &host, uint16_t &port)
{
	{
		std::lock_guard<std::mutex> l(g_addrMutex);
		if (!g_overrideHost.empty()) { host = g_overrideHost; port = g_overridePort ? g_overridePort : kDefaultPort; return; }
	}
	if (const char *env = getenv("PORT_LOBBY_SERVER")) {
		if (*env) { parseHostPort(env, host, port); return; }
	}
	std::string s;
	if (Platform::Settings::GetString("SOFTWARE\\Electronic Arts\\EA Games\\Command and Conquer Generals Zero Hour\\Online", "LobbyServer", s) && !s.empty()) {
		parseHostPort(s, host, port);
		return;
	}
	host = "127.0.0.1";
	port = kDefaultPort;
}

// ================================================================== time
uint64_t NowMs()
{
	using namespace std::chrono;
	return (uint64_t)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

void SleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// ================================================================== MD5 (RFC 1321)
namespace {
inline uint32_t rotl32(uint32_t x, int c) { return (x << c) | (x >> (32 - c)); }
}

std::string Md5Hex(const std::string &data)
{
	static const uint32_t K[64] = {
		0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
		0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
		0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
		0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
		0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
		0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
		0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
		0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391 };
	static const int R[64] = {
		7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
		5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20, 5, 9, 14, 20,
		4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
		6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21 };
	uint32_t h0 = 0x67452301, h1 = 0xefcdab89, h2 = 0x98badcfe, h3 = 0x10325476;
	std::string msg = data;
	uint64_t bitLen = (uint64_t)data.size() * 8;
	msg += (char)0x80;
	while (msg.size() % 64 != 56) msg += (char)0;
	for (int i = 0; i < 8; ++i) msg += (char)((bitLen >> (8 * i)) & 0xFF);
	for (size_t off = 0; off < msg.size(); off += 64) {
		uint32_t w[16];
		for (int i = 0; i < 16; ++i) {
			const unsigned char *p = (const unsigned char *)msg.data() + off + 4 * i;
			w[i] = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
		}
		uint32_t a = h0, b = h1, c = h2, d = h3;
		for (int i = 0; i < 64; ++i) {
			uint32_t f;
			int g;
			if (i < 16) { f = (b & c) | (~b & d); g = i; }
			else if (i < 32) { f = (d & b) | (~d & c); g = (5 * i + 1) % 16; }
			else if (i < 48) { f = b ^ c ^ d; g = (3 * i + 5) % 16; }
			else { f = c ^ (b | ~d); g = (7 * i) % 16; }
			uint32_t tmp = d;
			d = c;
			c = b;
			b = b + rotl32(a + f + K[i] + w[g], R[i]);
			a = tmp;
		}
		h0 += a; h1 += b; h2 += c; h3 += d;
	}
	static const char *hex = "0123456789abcdef";
	std::string out;
	for (uint32_t h : { h0, h1, h2, h3 })
		for (int i = 0; i < 4; ++i) {
			unsigned char byte = (unsigned char)((h >> (8 * i)) & 0xFF);
			out += hex[byte >> 4];
			out += hex[byte & 15];
		}
	return out;
}

} // namespace PortOnline

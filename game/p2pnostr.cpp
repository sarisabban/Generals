/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pnostr.cpp: see p2pnostr.h (ONLINEPLAN.md section 13).
**
**	Layers, bottom up:
**	- Stream: bytes over a TcpSocket, through Mbed TLS (certificate and host name always
**	  checked against the bundled list; TLS 1.2 minimum).
**	- WsCodec: the WebSocket protocol (RFC 6455) as a pure byte-in/byte-out state machine, so
**	  it can be tested without sockets.
**	- Json, NostrEvent, gift wrap: NIP-01, NIP-13, NIP-40, NIP-44 v2, NIP-59.
**	- NostrRelays: up to 5 relay connections, subscriptions, publishing, NIP-42 answers, and
**	  the checks of plan 13.8 on every event.
**
**	Documented deviations from NIP-59: rumor, seal and wrap all use created_at = now (no
**	random back-dating, so the 10-minute window of plan 13.8 works), and the wrap carries our
**	`t` tag so relays and clients can filter on it.
**
**	JSON strictness beyond RFC 8259: strings may not contain the control characters U+0000 to
**	U+001F except \b \t \n \f \r. NIP-01 says other characters are serialised "verbatim" while
**	most clients use JSON.stringify (which writes \u00XX); refusing them makes both agree.
**
**	Nothing here writes to disk or logs anything; secrets never leave the function using them.
*/
#include "p2pnostr.h"
#include "p2pbase.h"
#include "p2pcrypto.h"

// Mbed TLS with the game's configuration (game/vendor/mbedtls-config), as in p2pcrypto.cpp:
// named relative to the upstream build_info.h that includes it
#if !defined(MBEDTLS_CONFIG_FILE)
#	define MBEDTLS_CONFIG_FILE "../../../mbedtls-config/p2p_mbedtls_config.h"
#endif
#include "mbedtls/build_info.h"
#if !defined(P2P_MBEDTLS_CONFIG)
#	error "Mbed TLS is not using the game's configuration (game/vendor/mbedtls-config)"
#endif
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <future>
#include <set>
#include <unordered_set>

namespace P2P {

namespace {

// ---------------------------------------------------------------- limits
const size_t MAX_MESSAGE = 65536;			///< a WebSocket message or frame, and a JSON text
const int JSON_MAX_DEPTH = 8;
const size_t MAX_TAGS = 256;
const size_t MAX_TAG_VALUES = 16;
const size_t MAX_TAG_VALUE = 4096;
const size_t MAX_DECRYPTED = 16384;			///< a decrypted seal or rumor
/// The content of a wrap: base64 of a NIP-44 payload holding at most 16 KB.
const size_t WRAP_MAX_CONTENT = 22000;
/// The longest string in a relay message (a wrap's content).
const size_t RELAY_MAX_STRING = 24576;
const int64_t TIME_WINDOW = 600;			///< plan 13.8 step 6
const size_t MAX_RELAYS = 5;
const size_t MAX_SUBS = 4;	///< the lobby, your own messages, Service Record, and a private game looked for by its join code
const size_t ARCHIVE_MAX_CONTENT = 4096;	///< kinds kept for good (allowKind archival): their content
const size_t SEEN_IDS = 10000;
const size_t SEEN_KEYS = 10000;
const int NEW_KEYS_PER_MINUTE = 30;
const int MAX_STRIKES = 3;
const size_t MAX_STATUS_TEXT = 200;
const size_t MAX_QUEUED = 16;				///< events waiting for a connecting relay
const size_t MAX_RECEIVED = 2048;
const size_t MAX_OUT = 1 << 20;				///< WebSocket bytes waiting to be sent
const size_t MAX_HTTP_RESPONSE = 8192;
const int CONNECT_MS = 10000;
const int ADDRESS_MS = 4000;
const int RESOLVE_MS = 5000;
const int BACKOFF_MIN_MS = 5000;
const int BACKOFF_MAX_MS = 300000;
const int KINDS_MAX = 65535;

#ifdef P2P_NOSTR_TEST
// Test hooks (compiled only into the tests, which #include this file): ws:// (no TLS) for the
// fake relays, and fixed answers for host names.
bool g_testAllowPlain = false;
std::map<std::string, std::vector<Addr>> g_testResolve;
#endif

// ---------------------------------------------------------------- UTF-8
/// Length of the valid UTF-8 sequence at p (n bytes available), or 0 if invalid (overlong forms,
/// surrogates and code points above U+10FFFF are invalid).
size_t utf8Seq(const unsigned char *p, size_t n)
{
	unsigned c = p[0];
	if (c < 0x80) return 1;
	size_t len;
	unsigned cp;
	if (c >= 0xC2 && c <= 0xDF) { len = 2; cp = c & 0x1F; }
	else if (c >= 0xE0 && c <= 0xEF) { len = 3; cp = c & 0x0F; }
	else if (c >= 0xF0 && c <= 0xF4) { len = 4; cp = c & 0x07; }
	else return 0;
	if (n < len) return 0;
	for (size_t k = 1; k < len; k++) {
		unsigned d = p[k];
		if ((d & 0xC0) != 0x80) return 0;
		cp = (cp << 6) | (d & 0x3F);
	}
	if (len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) return 0;
	if (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) return 0;
	return len;
}

bool validUtf8(const std::string &s)
{
	const unsigned char *p = (const unsigned char *)s.data();
	size_t i = 0, n = s.size();
	while (i < n) {
		size_t k = utf8Seq(p + i, n - i);
		if (!k) return false;
		i += k;
	}
	return true;
}

void appendUtf8(std::string &o, unsigned cp)
{
	if (cp < 0x80) o += (char)cp;
	else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
	else if (cp < 0x10000) {
		o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F));
	} else {
		o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F));
		o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F));
	}
}

/// At most `n` bytes of s, cut on a character boundary (for status texts; the caller sanitises).
std::string capText(const std::string &s, size_t n)
{
	if (s.size() <= n) return s;
	size_t k = n;
	while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) k--;
	return s.substr(0, k);
}

bool isLowerHex(const std::string &s, size_t len)
{
	if (s.size() != len) return false;
	for (char c : s)
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
	return true;
}

/// A strict decimal integer (what we write into tags): optional '-', no leading zeros.
bool parseInt(const std::string &s, int64_t &out)
{
	Json j;
	if (s.empty() || s.size() > 20 || !(s[0] == '-' || (s[0] >= '0' && s[0] <= '9')) || s.back() < '0' || s.back() > '9')
		return false;
	if (!Json::parse(s, j) || j.type != Json::INT) return false;
	out = j.i;
	return true;
}

// ---------------------------------------------------------------- JSON
void dumpString(const std::string &s, std::string &o)
{
	o += '"';
	for (unsigned char c : s) {
		switch (c) {
		case '"': o += "\\\""; break;
		case '\\': o += "\\\\"; break;
		case '\n': o += "\\n"; break;
		case '\r': o += "\\r"; break;
		case '\t': o += "\\t"; break;
		case '\b': o += "\\b"; break;
		case '\f': o += "\\f"; break;
		default:
			if (c < 0x20) {
				// never in a parsed string (refused); only in text we were given to send
				char b[8];
				snprintf(b, sizeof b, "\\u%04x", c);
				o += b;
			} else
				o += (char)c;
		}
	}
	o += '"';
}

void dumpValue(const Json &j, std::string &o)
{
	switch (j.type) {
	case Json::NUL: o += "null"; break;
	case Json::BOOL: o += j.b ? "true" : "false"; break;
	case Json::INT: o += std::to_string(j.i); break;
	case Json::STRING: dumpString(j.s, o); break;
	case Json::ARRAY:
		o += '[';
		for (size_t k = 0; k < j.a.size(); k++) {
			if (k) o += ',';
			dumpValue(j.a[k], o);
		}
		o += ']';
		break;
	case Json::OBJECT:
		o += '{';
		for (size_t k = 0; k < j.o.size(); k++) {
			if (k) o += ',';
			dumpString(j.o[k].first, o);
			o += ':';
			dumpValue(j.o[k].second, o);
		}
		o += '}';
		break;
	}
}

struct JsonParser {
	const char *p, *end;
	size_t maxString;
	/// The text failed only one of our own limits (a long string, a control character), not
	/// the JSON grammar: a relay passing on someone's event is not misbehaving.
	bool policy = false;

	void space()
	{
		while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
	}
	bool literal(const char *w)
	{
		size_t n = strlen(w);
		if ((size_t)(end - p) < n || memcmp(p, w, n) != 0) return false;
		p += n;
		return true;
	}
	bool hex4(unsigned &v)
	{
		if (end - p < 4) return false;
		v = 0;
		for (int k = 0; k < 4; k++) {
			char c = *p++;
			v <<= 4;
			if (c >= '0' && c <= '9') v |= c - '0';
			else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
			else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
			else return false;
		}
		return true;
	}
	bool string(std::string &out)
	{
		if (p >= end || *p != '"') return false;
		p++;
		out.clear();
		for (;;) {
			if (p >= end) return false;
			unsigned char c = (unsigned char)*p;
			if (c == '"') { p++; break; }
			if (c < 0x20) return false;
			if (c == '\\') {
				p++;
				if (p >= end) return false;
				char e = *p++;
				switch (e) {
				case '"': out += '"'; break;
				case '\\': out += '\\'; break;
				case '/': out += '/'; break;
				case 'b': out += '\b'; break;
				case 'f': out += '\f'; break;
				case 'n': out += '\n'; break;
				case 'r': out += '\r'; break;
				case 't': out += '\t'; break;
				case 'u': {
					unsigned cp;
					if (!hex4(cp)) return false;
					if (cp >= 0xDC00 && cp <= 0xDFFF) return false;
					if (cp >= 0xD800 && cp <= 0xDBFF) {
						unsigned lo;
						if (end - p < 2 || p[0] != '\\' || p[1] != 'u') return false;
						p += 2;
						if (!hex4(lo) || lo < 0xDC00 || lo > 0xDFFF) return false;
						cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
					}
					if (cp < 0x20 && cp != '\b' && cp != '\t' && cp != '\n' && cp != '\f' && cp != '\r') {
						policy = true;
						return false;
					}
					appendUtf8(out, cp);
					break;
				}
				default: return false;
				}
			} else if (c < 0x80) {
				out += (char)c;
				p++;
			} else {
				size_t k = utf8Seq((const unsigned char *)p, end - p);
				if (!k) return false;
				out.append(p, k);
				p += k;
			}
			if (out.size() > maxString) { policy = true; return false; }
		}
		return true;
	}
	bool number(int64_t &out)
	{
		bool neg = false;
		if (p < end && *p == '-') { neg = true; p++; }
		if (p >= end || *p < '0' || *p > '9') return false;
		uint64_t v = 0;
		const uint64_t limit = neg ? (uint64_t)1 << 63 : (uint64_t)INT64_MAX;
		if (*p == '0') p++;
		else {
			while (p < end && *p >= '0' && *p <= '9') {
				unsigned d = *p++ - '0';
				if (v > (limit - d) / 10) return false;
				v = v * 10 + d;
			}
		}
		// fractions and exponents (floating point) are refused
		if (p < end && (*p == '.' || *p == 'e' || *p == 'E' || (*p >= '0' && *p <= '9'))) return false;
		out = neg ? (int64_t)(0 - v) : (int64_t)v;
		return true;
	}
	bool value(Json &out, int depth)
	{
		space();
		if (p >= end) return false;
		char c = *p;
		if (c == '{' || c == '[') {
			if (depth >= JSON_MAX_DEPTH) return false;
			p++;
			bool obj = c == '{';
			out.type = obj ? Json::OBJECT : Json::ARRAY;
			std::unordered_set<std::string> keys;
			space();
			if (p < end && *p == (obj ? '}' : ']')) { p++; return true; }
			for (;;) {
				space();
				if (obj) {
					std::string key;
					if (!string(key)) return false;
					// duplicate keys refuse the whole text (a hash set once the object is big)
					if (keys.empty() && out.o.size() < 16) {
						for (auto &kv : out.o)
							if (kv.first == key) return false;
					} else {
						if (keys.empty())
							for (auto &kv : out.o) keys.insert(kv.first);
						if (!keys.insert(key).second) return false;
					}
					space();
					if (p >= end || *p != ':') return false;
					p++;
					out.o.emplace_back(std::move(key), Json());
					if (!value(out.o.back().second, depth + 1)) return false;
				} else {
					out.a.emplace_back();
					if (!value(out.a.back(), depth + 1)) return false;
				}
				space();
				if (p >= end) return false;
				if (*p == ',') { p++; continue; }
				if (*p == (obj ? '}' : ']')) { p++; return true; }
				return false;
			}
		}
		if (c == '"') { out.type = Json::STRING; return string(out.s); }
		if (c == 't') { out.type = Json::BOOL; out.b = true; return literal("true"); }
		if (c == 'f') { out.type = Json::BOOL; out.b = false; return literal("false"); }
		if (c == 'n') { out.type = Json::NUL; return literal("null"); }
		if (c == '-' || (c >= '0' && c <= '9')) { out.type = Json::INT; return number(out.i); }
		return false;
	}
};

// ---------------------------------------------------------------- events (internal)
std::string tagsJson(const std::vector<std::vector<std::string>> &tags)
{
	std::string o = "[";
	for (size_t k = 0; k < tags.size(); k++) {
		if (k) o += ',';
		o += '[';
		for (size_t v = 0; v < tags[k].size(); v++) {
			if (v) o += ',';
			dumpString(tags[k][v], o);
		}
		o += ']';
	}
	o += ']';
	return o;
}

/// NIP-01: [0,pubkey,created_at,kind,tags,content].
std::string canonical(const NostrEvent &e)
{
	std::string o = "[0,";
	dumpString(e.pubkey, o);
	o += ',' + std::to_string(e.created_at) + ',' + std::to_string(e.kind) + ',' + tagsJson(e.tags) + ',';
	dumpString(e.content, o);
	o += ']';
	return o;
}

void eventHash(const NostrEvent &e, uint8_t out[32])
{
	std::string c = canonical(e);
	Crypto::sha256(c.data(), c.size(), out);
}

int leadingZeroBits(const uint8_t h[32])
{
	int n = 0;
	for (int k = 0; k < 32; k++) {
		if (h[k] == 0) { n += 8; continue; }
		uint8_t b = h[k];
		while (!(b & 0x80)) { n++; b <<= 1; }
		break;
	}
	return n;
}

/// The strict field checks of fromJson; `rumor` = no "sig" (NIP-59 rumors are unsigned).
bool eventFromJson(const Json &j, NostrEvent &out, size_t maxContent, bool rumor)
{
	if (j.type != Json::OBJECT || j.o.size() != (rumor ? 6u : 7u)) return false;
	const Json *id = j.get("id"), *pk = j.get("pubkey"), *ca = j.get("created_at"), *kind = j.get("kind"),
		*tags = j.get("tags"), *content = j.get("content"), *sig = j.get("sig");
	if (!id || !pk || !ca || !kind || !tags || !content || (!rumor && !sig)) return false;
	if (id->type != Json::STRING || !isLowerHex(id->s, 64)) return false;
	if (pk->type != Json::STRING || !isLowerHex(pk->s, 64)) return false;
	if (!rumor && (sig->type != Json::STRING || !isLowerHex(sig->s, 128))) return false;
	if (ca->type != Json::INT || ca->i < 0 || ca->i > ((int64_t)1 << 40)) return false;
	if (kind->type != Json::INT || kind->i < 0 || kind->i > KINDS_MAX) return false;
	if (content->type != Json::STRING || content->s.size() > maxContent) return false;
	if (tags->type != Json::ARRAY || tags->a.size() > MAX_TAGS) return false;
	NostrEvent e;
	e.tags.reserve(tags->a.size());
	for (const Json &t : tags->a) {
		if (t.type != Json::ARRAY || t.a.empty() || t.a.size() > MAX_TAG_VALUES) return false;
		std::vector<std::string> v;
		v.reserve(t.a.size());
		for (const Json &s : t.a) {
			if (s.type != Json::STRING || s.s.size() > MAX_TAG_VALUE) return false;
			v.push_back(s.s);
		}
		e.tags.push_back(std::move(v));
	}
	e.id = id->s;
	e.pubkey = pk->s;
	if (!rumor) e.sig = sig->s;
	e.created_at = ca->i;
	e.kind = (int)kind->i;
	e.content = content->s;
	out = std::move(e);
	return true;
}

/// The NIP-01 shape of an event, without our size limits.
bool nip01Shape(const Json &j)
{
	if (j.type != Json::OBJECT) return false;
	static const char *const names[] = {"id", "pubkey", "created_at", "kind", "tags", "content", "sig"};
	for (const char *n : names)
		if (!j.get(n)) return false;
	const Json *id = j.get("id"), *pk = j.get("pubkey"), *sig = j.get("sig"), *tags = j.get("tags");
	if (id->type != Json::STRING || !isLowerHex(id->s, 64) || pk->type != Json::STRING || !isLowerHex(pk->s, 64) ||
		sig->type != Json::STRING || !isLowerHex(sig->s, 128) || j.get("created_at")->type != Json::INT ||
		j.get("kind")->type != Json::INT || j.get("content")->type != Json::STRING || tags->type != Json::ARRAY)
		return false;
	for (const Json &t : tags->a) {
		if (t.type != Json::ARRAY) return false;
		for (const Json &s : t.a)
			if (s.type != Json::STRING) return false;
	}
	return true;
}

Json rumorJson(const NostrEvent &e)
{
	Json j = e.toJson();
	j.o.erase(std::remove_if(j.o.begin(), j.o.end(), [](const std::pair<std::string, Json> &kv) { return kv.first == "sig"; }),
		j.o.end());
	return j;
}

bool hasTag(const NostrEvent &e, const std::string &name, const std::string &value)
{
	for (auto &t : e.tags)
		if (t.size() >= 2 && t[0] == name && t[1] == value) return true;
	return false;
}

// ---------------------------------------------------------------- SHA-1 (WebSocket handshake only)
// RFC 6455 needs SHA-1 for Sec-WebSocket-Accept, a check that the server speaks WebSocket (no
// security rests on it). Mbed TLS's SHA-1 may be trimmed out of our configuration, so it is
// computed here (FIPS 180-4), checked by the RFC's example in the tests.
void sha1(const void *data, size_t n, uint8_t out[20])
{
	uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
	std::string m((const char *)data, n);
	uint64_t bits = (uint64_t)n * 8;
	m += (char)0x80;
	while (m.size() % 64 != 56) m += (char)0;
	for (int k = 7; k >= 0; k--) m += (char)(bits >> (k * 8));
	auto rol = [](uint32_t x, int s) { return (x << s) | (x >> (32 - s)); };
	for (size_t off = 0; off < m.size(); off += 64) {
		uint32_t w[80];
		for (int t = 0; t < 16; t++)
			w[t] = (uint32_t)(uint8_t)m[off + 4 * t] << 24 | (uint32_t)(uint8_t)m[off + 4 * t + 1] << 16 |
				(uint32_t)(uint8_t)m[off + 4 * t + 2] << 8 | (uint8_t)m[off + 4 * t + 3];
		for (int t = 16; t < 80; t++) w[t] = rol(w[t - 3] ^ w[t - 8] ^ w[t - 14] ^ w[t - 16], 1);
		uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
		for (int t = 0; t < 80; t++) {
			uint32_t f, k;
			if (t < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
			else if (t < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
			else if (t < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
			else { f = b ^ c ^ d; k = 0xCA62C1D6; }
			uint32_t tmp = rol(a, 5) + f + e + k + w[t];
			e = d; d = c; c = rol(b, 30); b = a; a = tmp;
		}
		h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
	}
	for (int k = 0; k < 5; k++)
		for (int b = 0; b < 4; b++) out[4 * k + b] = (uint8_t)(h[k] >> (24 - 8 * b));
}

std::string wsAccept(const std::string &key)
{
	std::string s = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
	uint8_t d[20];
	sha1(s.data(), s.size(), d);
	return Crypto::base64Encode(d, 20);
}

std::string lower(std::string s)
{
	for (char &c : s)
		if (c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
	return s;
}

// ---------------------------------------------------------------- WebSocket (RFC 6455, client)
/// The protocol only: bytes in (feed), bytes out (out), complete text messages (messages).
class WsCodec {
public:
	enum State { HANDSHAKE, OPEN, CLOSED, FAILED };
	State st = HANDSHAKE;
	std::string out;						///< bytes to send
	std::deque<std::string> messages;		///< complete, valid UTF-8 text messages
	std::string error;						///< why FAILED (our words, never the server's)
	bool tooBig = false;					///< FAILED because of the 64 KB limit only

	/// Write the upgrade request. False if the random generator fails.
	bool start(const std::string &hostHeader, const std::string &path)
	{
		uint8_t k[16];
		if (!Crypto::random(k, sizeof k)) return false;
		key = Crypto::base64Encode(k, sizeof k);
		out += "GET " + path + " HTTP/1.1\r\nHost: " + hostHeader +
			"\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + key +
			"\r\nSec-WebSocket-Version: 13\r\n\r\n";
		return true;
	}

	void feed(const void *data, size_t n)
	{
		if (st == CLOSED || st == FAILED) return;
		in.append((const char *)data, n);
		if (st == HANDSHAKE) {
			if (!handshake()) return;
		}
		if (st == OPEN) frames();
		if (out.size() > MAX_OUT) fail("send buffer full", 0);
	}

	bool sendText(const std::string &text)
	{
		if (st != OPEN || closeSent || text.size() > MAX_MESSAGE) return false;
		frame(1, text.data(), text.size());
		return true;
	}
	void sendPing()
	{
		if (st == OPEN && !closeSent) frame(9, "", 0);
	}
	/// Start the closing handshake (we don't wait for the answer).
	void close(uint16_t code)
	{
		if (st == OPEN && !closeSent) {
			uint8_t c[2] = {(uint8_t)(code >> 8), (uint8_t)code};
			frame(8, c, 2);
			closeSent = true;
		}
		if (st == OPEN || st == HANDSHAKE) st = CLOSED;
	}

private:
	std::string key, in, frag, refusal;
	size_t pos = 0;
	bool fragActive = false, closeSent = false;

	void fail(const char *why, uint16_t code)
	{
		if (st == OPEN && !closeSent && code) {
			uint8_t c[2] = {(uint8_t)(code >> 8), (uint8_t)code};
			frame(8, c, 2);
			closeSent = true;
		}
		st = FAILED;
		error = why;
		in.clear();
		frag.clear();
	}

	void frame(uint8_t opcode, const void *data, size_t n)
	{
		uint8_t mask[4];
		if (!Crypto::random(mask, 4)) { fail("no random numbers", 0); return; }
		out += (char)(0x80 | opcode);
		if (n < 126) out += (char)(0x80 | n);
		else if (n < 65536) { out += (char)(0x80 | 126); out += (char)(n >> 8); out += (char)n; }
		else {
			out += (char)(0x80 | 127);
			for (int k = 7; k >= 0; k--) out += (char)((uint64_t)n >> (8 * k));
		}
		out.append((const char *)mask, 4);
		const uint8_t *p = (const uint8_t *)data;
		for (size_t k = 0; k < n; k++) out += (char)(p[k] ^ mask[k & 3]);
	}

	/// The server's answer to the upgrade: true once it is complete and valid.
	bool handshake()
	{
		size_t e = in.find("\r\n\r\n");
		if (e == std::string::npos) {
			if (in.size() > MAX_HTTP_RESPONSE) fail("relay's HTTP answer too long", 0);
			return false;
		}
		if (e + 4 > MAX_HTTP_RESPONSE) { fail("relay's HTTP answer too long", 0); return false; }
		std::string head = in.substr(0, e + 2);
		in.erase(0, e + 4);
		std::vector<std::string> lines;
		size_t s = 0;
		while (s < head.size()) {
			size_t n = head.find("\r\n", s);
			lines.push_back(head.substr(s, n - s));
			s = n + 2;
		}
		// status: exactly 101 (no redirects)
		const std::string &sl = lines[0];
		if (sl.compare(0, 13, "HTTP/1.1 101 ") != 0 && sl != "HTTP/1.1 101") {
			bool http = sl.compare(0, 9, "HTTP/1.1 ") == 0 && sl.size() >= 12 && isdigit((unsigned char)sl[9]) &&
				isdigit((unsigned char)sl[10]) && isdigit((unsigned char)sl[11]);
			if (http) {
				// the status code only (3 digits): never the server's text
				refusal = "relay refused the WebSocket upgrade (HTTP " + sl.substr(9, 3) + ")";
				fail(refusal.c_str(), 0);
			} else
				fail("relay's HTTP answer malformed", 0);
			return false;
		}
		std::string upgrade, connection, accept;
		int accepts = 0;
		for (size_t k = 1; k < lines.size(); k++) {
			const std::string &l = lines[k];
			for (unsigned char c : l)
				if ((c < 0x20 && c != '\t') || c == 0x7F) { fail("relay's HTTP answer malformed", 0); return false; }
			size_t colon = l.find(':');
			if (colon == std::string::npos || colon == 0) { fail("relay's HTTP answer malformed", 0); return false; }
			std::string name = lower(l.substr(0, colon));
			for (char c : name)
				if (!(isalnum((unsigned char)c) || strchr("!#$%&'*+-.^_`|~", c))) {
					fail("relay's HTTP answer malformed", 0);
					return false;
				}
			std::string v = l.substr(colon + 1);
			while (!v.empty() && (v[0] == ' ' || v[0] == '\t')) v.erase(0, 1);
			while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
			if (name == "upgrade") upgrade = lower(v);
			else if (name == "connection") connection += "," + lower(v);
			else if (name == "sec-websocket-accept") { accept = v; accepts++; }
			else if (name == "sec-websocket-extensions" || name == "sec-websocket-protocol") {
				fail("relay insists on a WebSocket extension", 0);
				return false;
			}
		}
		bool connUpgrade = false;
		size_t a = 0;
		while (a <= connection.size()) {
			size_t b = connection.find(',', a);
			if (b == std::string::npos) b = connection.size();
			std::string tok = connection.substr(a, b - a);
			while (!tok.empty() && (tok[0] == ' ' || tok[0] == '\t')) tok.erase(0, 1);
			while (!tok.empty() && (tok.back() == ' ' || tok.back() == '\t')) tok.pop_back();
			if (tok == "upgrade") connUpgrade = true;
			a = b + 1;
		}
		if (upgrade != "websocket" || !connUpgrade || accepts != 1 || accept != wsAccept(key)) {
			fail("relay's WebSocket upgrade invalid", 0);
			return false;
		}
		st = OPEN;
		return true;
	}

	void frames()
	{
		for (;;) {
			if (st != OPEN) return;
			size_t avail = in.size() - pos;
			if (avail < 2) break;
			const uint8_t *h = (const uint8_t *)in.data() + pos;
			bool fin = h[0] & 0x80;
			uint8_t op = h[0] & 0x0F;
			if (h[0] & 0x70) { fail("relay used a WebSocket extension", 1002); return; }
			if (h[1] & 0x80) { fail("relay sent a masked frame", 1002); return; }
			uint64_t len = h[1] & 0x7F;
			size_t hl = 2;
			if (len == 126) {
				if (avail < 4) break;
				len = (uint64_t)h[2] << 8 | h[3];
				hl = 4;
				if (len < 126) { fail("relay sent a malformed frame", 1002); return; }
			} else if (len == 127) {
				if (avail < 10) break;
				len = 0;
				for (int k = 0; k < 8; k++) len = len << 8 | h[2 + k];
				hl = 10;
				if (len >> 63 || len < 65536) { fail("relay sent a malformed frame", 1002); return; }
			}
			bool control = op & 8;
			if (control) {
				if (op != 8 && op != 9 && op != 10) { fail("relay sent an unknown frame", 1002); return; }
				if (!fin || len > 125) { fail("relay sent a malformed control frame", 1002); return; }
			} else {
				if (op != 0 && op != 1 && op != 2) { fail("relay sent an unknown frame", 1002); return; }
				if (op == 2) { fail("relay sent binary data", 1003); return; }
				if (len > MAX_MESSAGE) { tooBig = true; fail("relay sent a message over 64 KB", 1009); return; }
			}
			if (avail < hl + len) break;
			std::string payload(in.data() + pos + hl, (size_t)len);
			pos += hl + (size_t)len;
			if (op == 1 || op == 0) {
				if (op == 1) {
					if (fragActive) { fail("relay sent a malformed fragmented message", 1002); return; }
					frag = std::move(payload);
					fragActive = true;
				} else {
					if (!fragActive) { fail("relay sent a malformed fragmented message", 1002); return; }
					if (frag.size() + payload.size() > MAX_MESSAGE) {
						tooBig = true;
						fail("relay sent a message over 64 KB", 1009);
						return;
					}
					frag += payload;
				}
				if (fin) {
					fragActive = false;
					if (!validUtf8(frag)) { fail("relay sent invalid UTF-8", 1007); return; }
					messages.push_back(std::move(frag));
					frag.clear();
				}
			} else if (op == 9) {
				if (!closeSent) frame(10, payload.data(), payload.size());
				if (out.size() > MAX_OUT) { fail("send buffer full", 0); return; }
			} else if (op == 8) {
				if (payload.size() == 1) { fail("relay sent a malformed close frame", 1002); return; }
				uint16_t code = 1000;
				if (payload.size() >= 2) {
					code = (uint16_t)((uint8_t)payload[0] << 8 | (uint8_t)payload[1]);
					bool ok = (code >= 1000 && code <= 1003) || (code >= 1007 && code <= 1014) || (code >= 3000 && code <= 4999);
					if (!ok || !validUtf8(payload.substr(2))) { fail("relay sent a malformed close frame", 1002); return; }
				}
				if (!closeSent) {
					uint8_t c[2] = {(uint8_t)(code >> 8), (uint8_t)code};
					frame(8, c, 2);
					closeSent = true;
				}
				st = CLOSED;
				in.clear();
				pos = 0;
				return;
			}
			// op 10 (pong): nothing to do (any data counts as a sign of life)
		}
		if (pos > 0) { in.erase(0, pos); pos = 0; }
	}
};

// ---------------------------------------------------------------- streams (TCP, TLS)
class Stream {
public:
	virtual ~Stream() {}
	/// 1 when ready, 0 while in progress, -1 on failure (`error` says why).
	virtual int handshake() = 0;
	/// Bytes taken (0: try again later), or -1 when the connection failed.
	virtual int write(const void *data, size_t n) = 0;
	/// Bytes read (0: nothing yet), or -1 when the connection is closed or failed.
	virtual int read(void *buf, size_t cap) = 0;
	virtual void shutdown() = 0;
	std::string error;
};

#ifdef P2P_NOSTR_TEST
class PlainStream : public Stream {
public:
	explicit PlainStream(std::unique_ptr<TcpSocket> s) : tcp(std::move(s)) {}
	int handshake() override { return 1; }
	int write(const void *d, size_t n) override { return tcp->send(d, n); }
	int read(void *b, size_t cap) override { return tcp->recv(b, cap); }
	void shutdown() override { tcp->close(); }
	std::unique_ptr<TcpSocket> tcp;
};
#endif

/// The configuration shared by every TLS connection: CA list, random generator, settings.
struct TlsShared {
	mbedtls_x509_crt ca;
	mbedtls_ctr_drbg_context drbg;
	mbedtls_ssl_config conf;
	bool ok = false;
	std::string error;

	static int entropy(void *, unsigned char *out, size_t n) { return Crypto::random(out, n) ? 0 : -1; }

	explicit TlsShared(const std::string &caPem)
	{
		mbedtls_x509_crt_init(&ca);
		mbedtls_ctr_drbg_init(&drbg);
		mbedtls_ssl_config_init(&conf);
		// TLS 1.3 needs PSA Crypto started (it seeds its own generator from the platform)
		if (psa_crypto_init() != PSA_SUCCESS) { error = "TLS library failed to start"; return; }
		static const char pers[] = "generals-terminal nostr";
		if (mbedtls_ctr_drbg_seed(&drbg, entropy, nullptr, (const unsigned char *)pers, sizeof pers - 1) != 0) {
			error = "no random numbers";
			return;
		}
		// the PEM parser needs the terminating zero, counted in the length
		int r = mbedtls_x509_crt_parse(&ca, (const unsigned char *)caPem.c_str(), caPem.size() + 1);
		if (r < 0 || ca.version == 0) { error = "certificate list unreadable"; return; }
		if (mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
				MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
			error = "TLS settings failed";
			return;
		}
		mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_REQUIRED);
		mbedtls_ssl_conf_ca_chain(&conf, &ca, nullptr);
		mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
		mbedtls_ssl_conf_min_tls_version(&conf, MBEDTLS_SSL_VERSION_TLS1_2);
		ok = true;
	}
	~TlsShared()
	{
		mbedtls_ssl_config_free(&conf);
		mbedtls_ctr_drbg_free(&drbg);
		mbedtls_x509_crt_free(&ca);
	}
};

class TlsStream : public Stream {
public:
	TlsStream(TlsShared &shared, std::unique_ptr<TcpSocket> s, const std::string &host) : tcp(std::move(s))
	{
		mbedtls_ssl_init(&ssl);
		if (!shared.ok) { error = shared.error; return; }
		if (mbedtls_ssl_setup(&ssl, &shared.conf) != 0) { error = "TLS setup failed"; return; }
		// ALWAYS set: without it Mbed TLS checks no host name at all (CVE-2025-27809)
		if (mbedtls_ssl_set_hostname(&ssl, host.c_str()) != 0) { error = "TLS setup failed"; return; }
		mbedtls_ssl_set_bio(&ssl, tcp.get(), bioSend, bioRecv, nullptr);
		ready = true;
	}
	~TlsStream() override
	{
		mbedtls_ssl_free(&ssl);
	}
	int handshake() override
	{
		if (!ready) return -1;
		int r = mbedtls_ssl_handshake(&ssl);
		if (r == 0) return 1;
		if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return 0;
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
		if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) return 0;
#endif
		if (r == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
			uint32_t f = mbedtls_ssl_get_verify_result(&ssl);
			if (f & MBEDTLS_X509_BADCERT_CN_MISMATCH) error = "certificate is for another host name";
			else if (f & MBEDTLS_X509_BADCERT_EXPIRED) error = "certificate expired";
			else if (f & MBEDTLS_X509_BADCERT_NOT_TRUSTED) error = "certificate not trusted";
			else error = "certificate check failed";
		} else {
			char b[48];
			snprintf(b, sizeof b, "TLS failed (-0x%04x)", (unsigned)-r);
			error = b;
		}
		ready = false;
		return -1;
	}
	int write(const void *d, size_t n) override
	{
		if (!ready) return -1;
		// after WANT_WRITE Mbed TLS must be called again with the same length
		if (pending) n = pending;
		else if (n > 16384) n = 16384;
		int r = mbedtls_ssl_write(&ssl, (const unsigned char *)d, n);
		if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) { pending = n; return 0; }
		pending = 0;
		if (r < 0) { error = "connection lost"; ready = false; return -1; }
		return r;
	}
	int read(void *b, size_t cap) override
	{
		if (!ready) return -1;
		for (int tries = 0; tries < 4; tries++) {
			int r = mbedtls_ssl_read(&ssl, (unsigned char *)b, cap);
			if (r > 0) return r;
			if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) return 0;
#ifdef MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET
			if (r == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) continue;
#endif
			error = r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY ? "connection closed by relay" : "connection lost";
			ready = false;
			return -1;
		}
		return 0;
	}
	void shutdown() override
	{
		if (ready) mbedtls_ssl_close_notify(&ssl);	// best effort
		ready = false;
		tcp->close();
	}

private:
	mbedtls_ssl_context ssl;
	std::unique_ptr<TcpSocket> tcp;
	bool ready = false;
	size_t pending = 0;

	static int bioSend(void *ctx, const unsigned char *b, size_t n)
	{
		int r = ((TcpSocket *)ctx)->send(b, n);
		if (r < 0) return MBEDTLS_ERR_NET_SEND_FAILED;
		if (r == 0) return MBEDTLS_ERR_SSL_WANT_WRITE;
		return r;
	}
	static int bioRecv(void *ctx, unsigned char *b, size_t n)
	{
		int r = ((TcpSocket *)ctx)->recv(b, n);
		if (r < 0) return 0;	// end of stream
		if (r == 0) return MBEDTLS_ERR_SSL_WANT_READ;
		return r;
	}
};

// ---------------------------------------------------------------- relay URLs
struct RelayUrl {
	std::string url, host, path;	///< host without brackets
	uint16_t port = 443;
	bool tls = true;
	bool literal = false;
	Addr addr;						///< when the host is an IP literal
};

/// wss://host[:port][/path] only; host a DNS name or an IP literal.
bool parseRelayUrl(const std::string &u, RelayUrl &out)
{
	if (u.size() > 256) return false;
	RelayUrl r;
	std::string rest;
	if (lower(u.substr(0, 6)) == "wss://") rest = u.substr(6);
#ifdef P2P_NOSTR_TEST
	else if (g_testAllowPlain && lower(u.substr(0, 5)) == "ws://") { rest = u.substr(5); r.tls = false; r.port = 80; }
#endif
	else return false;
	size_t slash = rest.find('/');
	std::string auth = rest.substr(0, slash);
	r.path = slash == std::string::npos ? "/" : rest.substr(slash);
	for (unsigned char c : r.path)
		if (c <= 0x20 || c >= 0x7F || c == '#') return false;
	std::string portText;
	if (!auth.empty() && auth[0] == '[') {
		size_t e = auth.find(']');
		if (e == std::string::npos) return false;
		r.host = auth.substr(1, e - 1);
		std::string after = auth.substr(e + 1);
		if (!after.empty()) {
			if (after[0] != ':') return false;
			portText = after.substr(1);
			if (portText.empty()) return false;
		}
		if (!Addr::parse(r.host, r.addr) || r.addr.family != 6) return false;
		r.literal = true;
	} else {
		size_t colon = auth.find(':');
		r.host = auth.substr(0, colon);
		if (colon != std::string::npos) {
			portText = auth.substr(colon + 1);
			if (portText.empty()) return false;
		}
		if (r.host.empty() || r.host.size() > 253) return false;
		Addr a;
		if (Addr::parse(r.host, a) && a.family == 4) {
			r.literal = true;
			r.addr = a;
		} else {
			r.host = lower(r.host);
			// DNS name: labels of letters, digits and hyphens, 1..63 long, not starting or ending
			// with a hyphen; at least one letter somewhere (so a malformed IPv4 isn't taken as a name)
			bool letter = false;
			size_t s = 0;
			std::string h = r.host;
			if (h.back() == '.') h.pop_back();
			if (h.empty()) return false;
			while (s <= h.size()) {
				size_t e = h.find('.', s);
				if (e == std::string::npos) e = h.size();
				std::string lab = h.substr(s, e - s);
				if (lab.empty() || lab.size() > 63 || lab[0] == '-' || lab.back() == '-') return false;
				for (char c : lab) {
					if (c >= 'a' && c <= 'z') letter = true;
					else if (!((c >= '0' && c <= '9') || c == '-')) return false;
				}
				s = e + 1;
			}
			if (!letter) return false;
			r.host = h;
		}
	}
	if (!portText.empty()) {
		if (portText.size() > 5) return false;
		unsigned p = 0;
		for (char c : portText) {
			if (c < '0' || c > '9') return false;
			p = p * 10 + (c - '0');
		}
		if (p < 1 || p > 65535) return false;
		r.port = (uint16_t)p;
	}
	if (r.literal) r.addr.port = r.port;
	r.url = u;
	out = r;
	return true;
}

std::string hostHeader(const RelayUrl &r)
{
	std::string h = r.literal && r.addr.family == 6 ? "[" + r.host + "]" : r.host;
	if (r.port != (r.tls ? 443 : 80)) h += ":" + std::to_string(r.port);
	return h;
}

} // namespace

// ================================================================ Json
const Json *Json::get(const std::string &key) const
{
	if (type != OBJECT) return nullptr;
	for (auto &kv : o)
		if (kv.first == key) return &kv.second;
	return nullptr;
}
Json Json::str(const std::string &v) { Json j; j.type = STRING; j.s = v; return j; }
Json Json::num(int64_t v) { Json j; j.type = INT; j.i = v; return j; }
Json Json::arr() { Json j; j.type = ARRAY; return j; }
Json Json::obj() { Json j; j.type = OBJECT; return j; }
Json &Json::add(const Json &v)
{
	type = ARRAY;
	a.push_back(v);
	return *this;
}
Json &Json::set(const std::string &k, const Json &v)
{
	type = OBJECT;
	for (auto &kv : o)
		if (kv.first == k) { kv.second = v; return *this; }
	o.emplace_back(k, v);
	return *this;
}
std::string Json::dump() const
{
	std::string s;
	dumpValue(*this, s);
	return s;
}
namespace {
bool parseJson(const std::string &text, Json &out, size_t maxString, bool *policy)
{
	out = Json();
	if (policy) *policy = false;
	if (text.size() > MAX_MESSAGE) return false;
	JsonParser p{text.data(), text.data() + text.size(), maxString};
	Json v;
	bool ok = p.value(v, 0);
	if (!ok) {
		if (policy) *policy = p.policy;
		return false;
	}
	p.space();
	if (p.p != p.end) return false;
	out = std::move(v);
	return true;
}
} // namespace

bool Json::parse(const std::string &text, Json &out, size_t maxString)
{
	return parseJson(text, out, maxString, nullptr);
}

// ================================================================ NostrEvent
std::string NostrEvent::tag(const std::string &name) const
{
	for (auto &t : tags)
		if (t.size() >= 2 && t[0] == name) return t[1];
	return "";
}

Json NostrEvent::toJson() const
{
	Json t = Json::arr();
	for (auto &tg : tags) {
		Json v = Json::arr();
		for (auto &s : tg) v.add(Json::str(s));
		t.add(v);
	}
	Json j = Json::obj();
	j.set("id", Json::str(id));
	j.set("pubkey", Json::str(pubkey));
	j.set("created_at", Json::num(created_at));
	j.set("kind", Json::num(kind));
	j.set("tags", t);
	j.set("content", Json::str(content));
	j.set("sig", Json::str(sig));
	return j;
}

bool NostrEvent::fromJson(const Json &j, NostrEvent &out, size_t maxContent)
{
	return eventFromJson(j, out, maxContent, false);
}

bool NostrEvent::verify() const
{
	uint8_t want[32], pk[32], s[64], h[32];
	if (!Crypto::fromHex(id, want, 32) || !Crypto::fromHex(pubkey, pk, 32) || !Crypto::fromHex(sig, s, 64)) return false;
	eventHash(*this, h);
	if (memcmp(h, want, 32) != 0) return false;
	return Crypto::schnorrVerify(pk, h, s);
}

int NostrEvent::powBits() const
{
	uint8_t h[32];
	if (!Crypto::fromHex(id, h, 32)) return 0;
	return leadingZeroBits(h);
}

bool NostrEvent::sign(const uint8_t secret[32], int bits, int maxMs)
{
	uint8_t pk[32], h[32], s[64];
	if (!Crypto::secpPublic(secret, pk)) return false;
	pubkey = Crypto::toHex(pk, 32);
	if (created_at == 0) created_at = unixTime();
	if (bits > 0) {
		if (bits > 64) bits = 64;
		tags.erase(std::remove_if(tags.begin(), tags.end(),
			[](const std::vector<std::string> &t) { return !t.empty() && t[0] == "nonce"; }), tags.end());
		tags.push_back({"nonce", "0", std::to_string(bits)});
		// the canonical text is prefix + counter + suffix, the nonce tag being last: hash the
		// prefix once and only the rest per attempt
		std::string full = canonical(*this);
		std::string mark = "[\"nonce\",\"0\",\"" + std::to_string(bits) + "\"]]";
		size_t at = full.rfind(mark);
		if (at == std::string::npos) return false;
		std::string prefix = full.substr(0, at + 10), suffix = full.substr(at + 11);
		mbedtls_sha256_context base, c;
		mbedtls_sha256_init(&base);
		mbedtls_sha256_init(&c);
		mbedtls_sha256_starts(&base, 0);
		mbedtls_sha256_update(&base, (const unsigned char *)prefix.data(), prefix.size());
		uint64_t start = nowMs();
		bool found = false;
		uint64_t n;
		char num[24];
		for (n = 0;; n++) {
			if ((n & 4095) == 4095 && nowMs() - start > (uint64_t)maxMs) break;
			int len = snprintf(num, sizeof num, "%llu", (unsigned long long)n);
			mbedtls_sha256_clone(&c, &base);
			mbedtls_sha256_update(&c, (const unsigned char *)num, len);
			mbedtls_sha256_update(&c, (const unsigned char *)suffix.data(), suffix.size());
			mbedtls_sha256_finish(&c, h);
			if (leadingZeroBits(h) >= bits) { found = true; break; }
		}
		mbedtls_sha256_free(&base);
		mbedtls_sha256_free(&c);
		if (!found) return false;
		tags.back()[1] = std::to_string(n);
	}
	eventHash(*this, h);
	if (!Crypto::schnorrSign(secret, h, s)) return false;
	id = Crypto::toHex(h, 32);
	sig = Crypto::toHex(s, 64);
	return true;
}

// ================================================================ gift wrap (NIP-59)
bool giftWrap(const uint8_t senderSecret[32], const std::string &recipientPubHex, int innerKind,
	const std::string &content, const std::vector<std::vector<std::string>> &extraWrapTags,
	const std::string &appTag, int64_t expiresAt, int powBits, NostrEvent &wrap)
{
	uint8_t recipient[32], senderPub[32], conv[32], h[32];
	if (!Crypto::fromHex(recipientPubHex, recipient, 32) || !Crypto::secpPublic(senderSecret, senderPub)) return false;
	if (innerKind < 0 || innerKind > KINDS_MAX) return false;
	int64_t now = unixTime();
	// rumor: unsigned, with its id
	NostrEvent rumor;
	rumor.pubkey = Crypto::toHex(senderPub, 32);
	rumor.created_at = now;
	rumor.kind = innerKind;
	rumor.content = content;
	eventHash(rumor, h);
	rumor.id = Crypto::toHex(h, 32);
	std::string rumorText = rumorJson(rumor).dump();
	if (rumorText.size() > MAX_DECRYPTED) return false;
	// seal: kind 13, signed by the sender, no tags
	if (!Crypto::nip44ConversationKey(senderSecret, recipient, conv)) return false;
	NostrEvent seal;
	seal.kind = 13;
	seal.created_at = now;
	seal.content = Crypto::nip44Encrypt(conv, rumorText);
	Crypto::wipe(conv, 32);
	if (seal.content.empty() || !seal.sign(senderSecret, 0)) return false;
	std::string sealText = seal.toJson().dump();
	if (sealText.size() > MAX_DECRYPTED) return false;
	// wrap: kind 1059, signed by a one-time key
	uint8_t once[32], oncePub[32];
	if (!Crypto::secpGenerate(once, oncePub)) return false;
	bool ok = Crypto::nip44ConversationKey(once, recipient, conv);
	NostrEvent w;
	w.kind = 1059;
	w.created_at = now;
	if (ok) w.content = Crypto::nip44Encrypt(conv, sealText);
	Crypto::wipe(conv, 32);
	w.tags.push_back({"p", recipientPubHex});
	w.tags.push_back({"t", appTag});
	w.tags.push_back({"expiration", std::to_string(expiresAt)});
	for (auto &t : extraWrapTags) w.tags.push_back(t);
	ok = ok && !w.content.empty() && w.content.size() <= WRAP_MAX_CONTENT && w.tags.size() <= MAX_TAGS &&
		w.sign(once, powBits);
	Crypto::wipe(once, 32);
	if (!ok) return false;
	wrap = w;
	return true;
}

bool giftUnwrap(const uint8_t recipientSecret[32], const NostrEvent &wrap, std::string &senderPubHex,
	int &innerKind, std::string &content, int64_t &innerCreatedAt)
{
	uint8_t me[32], other[32], conv[32], h[32];
	if (wrap.kind != 1059 || wrap.content.size() > WRAP_MAX_CONTENT || !Crypto::secpPublic(recipientSecret, me)) return false;
	if (wrap.tag("p") != Crypto::toHex(me, 32) || !wrap.verify()) return false;
	// the seal
	if (!Crypto::fromHex(wrap.pubkey, other, 32) || !Crypto::nip44ConversationKey(recipientSecret, other, conv)) return false;
	std::string sealText;
	bool ok = Crypto::nip44Decrypt(conv, wrap.content, sealText);
	Crypto::wipe(conv, 32);
	Json j;
	NostrEvent seal;
	if (!ok || sealText.size() > MAX_DECRYPTED || !Json::parse(sealText, j, MAX_DECRYPTED) ||
		!eventFromJson(j, seal, MAX_DECRYPTED, false))
		return false;
	if (seal.kind != 13 || !seal.tags.empty() || !seal.verify()) return false;
	// the rumor
	if (!Crypto::fromHex(seal.pubkey, other, 32) || !Crypto::nip44ConversationKey(recipientSecret, other, conv)) return false;
	std::string rumorText;
	ok = Crypto::nip44Decrypt(conv, seal.content, rumorText);
	Crypto::wipe(conv, 32);
	NostrEvent rumor;
	if (!ok || rumorText.size() > MAX_DECRYPTED || !Json::parse(rumorText, j, MAX_DECRYPTED) ||
		!eventFromJson(j, rumor, MAX_DECRYPTED, true))
		return false;
	if (rumor.pubkey != seal.pubkey) return false;
	eventHash(rumor, h);
	if (Crypto::toHex(h, 32) != rumor.id) return false;
	senderPubHex = rumor.pubkey;
	innerKind = rumor.kind;
	content = rumor.content;
	innerCreatedAt = rumor.created_at;
	return true;
}

// ================================================================ NostrFilter
Json NostrFilter::toJson() const
{
	Json j = Json::obj();
	if (!kinds.empty()) {
		Json k = Json::arr();
		for (int v : kinds) k.add(Json::num(v));
		j.set("kinds", k);
	}
	if (!authors.empty()) {
		Json a = Json::arr();
		for (auto &v : authors) a.add(Json::str(v));
		j.set("authors", a);
	}
	for (auto &t : tags) {
		Json a = Json::arr();
		for (auto &v : t.second) a.add(Json::str(v));
		j.set("#" + t.first, a);
	}
	if (since > 0) j.set("since", Json::num(since));
	if (limit > 0) j.set("limit", Json::num(limit));
	return j;
}

// ================================================================ NostrRelays
namespace {

struct Relay {
	RelayUrl u;
	enum St { WAIT, RESOLVING, CONNECTING, TLS, UPGRADING, OPEN, DEAD, STOPPED } st = WAIT;
	std::future<std::vector<Addr>> resolving;
	std::vector<Addr> addrs;
	size_t addrIdx = 0;
	std::unique_ptr<TcpSocket> tcp;			///< while connecting; then owned by the stream
	std::unique_ptr<Stream> stream;
	std::unique_ptr<WsCodec> ws;
	uint64_t deadline = 0, addrDeadline = 0, nextAttempt = 0, openedAt = 0, lastRecv = 0, lastPing = 0;
	int backoffMs = BACKOFF_MIN_MS;
	int strikes = 0;
	std::string lastError;
	// per connection
	bool authAnswered = false, authOk = false;
	std::string authId;
	std::deque<std::pair<std::string, std::string>> queue;	///< event id, EVENT message: for when the connection opens
	std::map<std::string, bool> live;				///< subscription -> EOSE seen
	std::set<std::string> closedSubs;				///< CLOSED by the relay (re-sent after AUTH)
	std::deque<std::pair<std::string, std::string>> awaitingOk;	///< event id, message
	std::deque<std::string> parked;					///< refused before AUTH: re-sent after it
	// across connections
	int64_t lastLive = 0;							///< wall clock when the last connection ended
	uint64_t keyWindowStart = 0;
	int keyWindowCount = 0;
};

/// A bounded set that forgets its oldest members.
struct BoundedSet {
	size_t cap;
	std::unordered_set<std::string> set;
	std::deque<std::string> order;
	explicit BoundedSet(size_t c) : cap(c) {}
	bool has(const std::string &s) const { return set.count(s) != 0; }
	void add(const std::string &s)
	{
		if (!set.insert(s).second) return;
		order.push_back(s);
		if (order.size() > cap) {
			set.erase(order.front());
			order.pop_front();
		}
	}
	void clear() { set.clear(); order.clear(); }
};

} // namespace

struct NostrRelays::Impl {
	TlsShared tls;
	uint8_t identity[32];
	std::string identityPub;
	std::string appTag;
	std::vector<std::unique_ptr<Relay>> relays;
	std::vector<std::pair<std::string, NostrFilter>> subs;
	std::map<int, int> kinds;
	std::set<int> archival;	///< kinds of any age (signed records kept for good): no time window, no new-key limit
	std::deque<Received> received;
	BoundedSet seenIds{SEEN_IDS}, seenKeys{SEEN_KEYS};
	std::deque<int64_t> skew;

	Impl(const std::string &caPem, const uint8_t secret[32], const std::string &tag) : tls(caPem), appTag(tag)
	{
		memcpy(identity, secret, 32);
		uint8_t pk[32];
		if (Crypto::secpPublic(identity, pk)) identityPub = Crypto::toHex(pk, 32);
	}
	~Impl()
	{
		for (auto &r : relays) disconnect(*r);
		Crypto::wipe(identity, 32);
	}

	// ---------------------------------------------------------------- connection
	void disconnect(Relay &r)
	{
		if (r.ws && r.stream) {
			r.ws->close(1000);
			if (!r.ws->out.empty()) r.stream->write(r.ws->out.data(), r.ws->out.size());	// best effort
		}
		if (r.stream) r.stream->shutdown();
		if (r.tcp) r.tcp->close();
		if (r.st == Relay::OPEN) r.lastLive = unixTime();
		r.stream.reset();
		r.tcp.reset();
		r.ws.reset();
		r.addrs.clear();
		r.queue.clear();
		r.live.clear();
		r.closedSubs.clear();
		r.awaitingOk.clear();
		r.parked.clear();
		r.authAnswered = r.authOk = false;
		r.authId.clear();
	}

	void fail(Relay &r, std::string why, bool strike)	// (by value: `why` may live in what is freed)
	{
		bool wasOpen = r.st == Relay::OPEN;
		disconnect(r);
		r.lastError = why;
		if (strike && ++r.strikes >= MAX_STRIKES) {
			r.st = Relay::DEAD;
			r.lastError = why + " (relay dropped)";
			return;
		}
		// a connection that worked for a minute starts the back-off again
		if (wasOpen && nowMs() - r.openedAt >= 60000) r.backoffMs = BACKOFF_MIN_MS;
		r.st = Relay::WAIT;
		r.nextAttempt = nowMs() + r.backoffMs;
		r.backoffMs = std::min(r.backoffMs * 2, BACKOFF_MAX_MS);
	}

	bool nextAddress(Relay &r)
	{
		while (r.addrIdx < r.addrs.size()) {
			r.tcp = connectTcp(r.addrs[r.addrIdx++]);
			if (r.tcp) {
				r.addrDeadline = std::min(nowMs() + ADDRESS_MS, r.deadline);
				return true;
			}
		}
		return false;
	}

	void startConnecting(Relay &r)
	{
		r.deadline = nowMs() + CONNECT_MS;
		r.addrIdx = 0;
		r.st = Relay::CONNECTING;
		if (!nextAddress(r)) fail(r, "could not connect", false);
	}

	void step(Relay &r)
	{
		uint64_t now = nowMs();
		switch (r.st) {
		case Relay::DEAD:
		case Relay::STOPPED:
			return;
		case Relay::WAIT:
			if (now < r.nextAttempt) return;
			r.lastError.clear();
			if (r.u.literal) {
				r.addrs = {r.u.addr};
				startConnecting(r);
				return;
			}
#ifdef P2P_NOSTR_TEST
			if (g_testResolve.count(r.u.host)) {
				r.addrs = g_testResolve[r.u.host];
				for (auto &a : r.addrs) a.port = r.u.port;
				startConnecting(r);
				return;
			}
#endif
			r.resolving = std::async(std::launch::async, resolve, r.u.host, r.u.port, RESOLVE_MS);
			r.st = Relay::RESOLVING;
			return;
		case Relay::RESOLVING:
			if (r.resolving.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
			r.addrs = r.resolving.get();
			if (r.addrs.empty()) { fail(r, "host name not found", false); return; }
			startConnecting(r);
			return;
		case Relay::CONNECTING: {
			TcpSocket::State s = r.tcp->state();
			if (s == TcpSocket::OPEN) {
#ifdef P2P_NOSTR_TEST
				if (!r.u.tls) r.stream.reset(new PlainStream(std::move(r.tcp)));
				else
#endif
				r.stream.reset(new TlsStream(tls, std::move(r.tcp), r.u.host));
				r.st = Relay::TLS;
				break;
			}
			if (s == TcpSocket::CLOSED || now > r.addrDeadline) {
				r.tcp.reset();
				if (now > r.deadline) { fail(r, "connection timed out", false); return; }
				if (!nextAddress(r)) fail(r, "could not connect", false);
			}
			return;
		}
		default:
			break;
		}
		if (r.st == Relay::TLS) {
			int h = r.stream->handshake();
			if (h < 0) { fail(r, r.stream->error, false); return; }
			if (h == 0) {
				if (nowMs() > r.deadline) fail(r, "connection timed out", false);
				return;
			}
			r.ws.reset(new WsCodec);
			if (!r.ws->start(hostHeader(r.u), r.u.path)) { fail(r, "no random numbers", false); return; }
			r.st = Relay::UPGRADING;
		}
		pump(r);
	}

	/// Move bytes for an upgrading or open connection, and handle what arrived.
	void pump(Relay &r)
	{
		uint64_t now = nowMs();
		if (!flush(r)) return;
		uint8_t buf[16384];
		for (int k = 0; k < 16 && r.ws->messages.size() < 256; k++) {
			int n = r.stream->read(buf, sizeof buf);
			if (n < 0) { fail(r, r.st == Relay::OPEN ? "connection closed" : "connection closed during upgrade", false); return; }
			if (n == 0) break;
			r.lastRecv = now;
			r.ws->feed(buf, n);
			if (r.ws->st != WsCodec::OPEN && r.ws->st != WsCodec::HANDSHAKE) break;
		}
		if (r.ws->st == WsCodec::FAILED) {
			flush(r);
			// a message over 64 KB may be someone's event an honest relay passes on: the
			// connection closes (13.2) but it doesn't count against the relay
			// (an upgrade the server refuses or botches is not counted either: rate limits, outages)
			bool open = r.st == Relay::OPEN;
			fail(r, open ? "relay sent invalid data: " + r.ws->error : r.ws->error, open && !r.ws->tooBig);
			return;
		}
		if (r.st == Relay::UPGRADING) {
			if (r.ws->st == WsCodec::OPEN) onOpen(r);
			else if (r.ws->st == WsCodec::CLOSED) { fail(r, "connection closed", false); return; }
			else {
				if (now > r.deadline) fail(r, "connection timed out", false);
				return;
			}
		}
		for (int k = 0; k < 256 && r.st == Relay::OPEN && !r.ws->messages.empty(); k++) {
			std::string m = std::move(r.ws->messages.front());
			r.ws->messages.pop_front();
			handleMessage(r, m);
		}
		if (r.st != Relay::OPEN) return;
		if (r.ws->st == WsCodec::CLOSED) {
			flush(r);
			fail(r, "closed by the relay", false);
			return;
		}
		// keepalive: ping after 30 s of silence, give up after 90 s (a fresh clock reading: the
		// times above may have been set after `now`)
		now = nowMs();
		uint64_t silent = now > r.lastRecv ? now - r.lastRecv : 0, sincePing = now > r.lastPing ? now - r.lastPing : 0;
		if (silent > 90000) { fail(r, "relay not responding", false); return; }
		if (silent > 30000 && sincePing > 30000) {
			r.ws->sendPing();
			r.lastPing = now;
		}
		flush(r);
	}

	bool flush(Relay &r)
	{
		while (!r.ws->out.empty()) {
			int n = r.stream->write(r.ws->out.data(), r.ws->out.size());
			if (n < 0) { fail(r, "connection lost", false); return false; }
			if (n == 0) break;
			r.ws->out.erase(0, n);
		}
		if (r.ws->out.size() > MAX_OUT) { fail(r, "relay not reading", false); return false; }
		return true;
	}

	void send(Relay &r, const std::string &text)
	{
		if (r.st == Relay::OPEN && r.ws) r.ws->sendText(text);
	}

	void sendReq(Relay &r, const std::string &id, const NostrFilter &f)
	{
		NostrFilter g = f;
		// events older than the time window are refused anyway; after a reconnect, ask only for
		// what may have been missed
		int64_t since = unixTime() - TIME_WINDOW;
		if (r.lastLive) since = std::max(since, r.lastLive - 60);
		g.since = std::max(g.since, since);
		Json m = Json::arr();
		m.add(Json::str("REQ")).add(Json::str(id)).add(g.toJson());
		r.live[id] = false;
		r.closedSubs.erase(id);
		send(r, m.dump());
	}

	void onOpen(Relay &r)
	{
		r.st = Relay::OPEN;
		r.openedAt = r.lastRecv = r.lastPing = nowMs();
		r.lastError.clear();
		for (auto &s : subs) sendReq(r, s.first, s.second);
		for (auto &q : r.queue) {
			send(r, q.second);
			r.awaitingOk.push_back(q);
		}
		r.queue.clear();
	}

	// ---------------------------------------------------------------- relay messages
	void handleMessage(Relay &r, const std::string &text)
	{
		Json j;
		bool policy;
		if (!parseJson(text, j, RELAY_MAX_STRING, &policy)) {
			if (!policy) fail(r, "relay sent invalid JSON", true);
			return;
		}
		if (j.type != Json::ARRAY || j.a.empty() || j.a[0].type != Json::STRING) {
			fail(r, "relay sent invalid JSON", true);
			return;
		}
		const std::string &type = j.a[0].s;
		auto isStr = [&](size_t k) { return j.a.size() > k && j.a[k].type == Json::STRING; };
		if (type == "EVENT") {
			if (j.a.size() != 3 || !isStr(1)) { fail(r, "relay sent a malformed message", true); return; }
			bool ours = false;
			for (auto &s : subs) ours |= s.first == j.a[1].s;
			if (!ours) return;	// a subscription we closed: ignore
			handleEvent(r, j.a[1].s, j.a[2]);
		} else if (type == "EOSE") {
			if (j.a.size() != 2 || !isStr(1)) { fail(r, "relay sent a malformed message", true); return; }
			if (r.live.count(j.a[1].s)) r.live[j.a[1].s] = true;
		} else if (type == "OK") {
			if (j.a.size() != 4 || !isStr(1) || j.a[2].type != Json::BOOL || !isStr(3)) {
				fail(r, "relay sent a malformed message", true);
				return;
			}
			const std::string &id = j.a[1].s;
			bool ok = j.a[2].b;
			if (!r.authId.empty() && id == r.authId) {
				if (ok && !r.authOk) {
					r.authOk = true;
					for (auto &s : subs)
						if (r.closedSubs.count(s.first)) sendReq(r, s.first, s.second);
					for (auto &p : r.parked) send(r, p);
					r.parked.clear();
				} else if (!ok)
					r.lastError = "authentication refused: " + capText(j.a[3].s, MAX_STATUS_TEXT);
				return;
			}
			for (auto it = r.awaitingOk.begin(); it != r.awaitingOk.end(); ++it) {
				if (it->first != id) continue;
				if (!ok) {
					r.lastError = "event refused: " + capText(j.a[3].s, MAX_STATUS_TEXT);
					// refused before authentication: try once more after it
					if (!r.authOk && r.parked.size() < MAX_QUEUED) r.parked.push_back(it->second);
				}
				r.awaitingOk.erase(it);
				break;
			}
		} else if (type == "NOTICE") {
			if (j.a.size() < 2 || !isStr(1)) { fail(r, "relay sent a malformed message", true); return; }
			r.lastError = "notice: " + capText(j.a[1].s, MAX_STATUS_TEXT);
		} else if (type == "CLOSED") {
			if (j.a.size() < 2 || !isStr(1)) { fail(r, "relay sent a malformed message", true); return; }
			std::string msg = isStr(2) ? j.a[2].s : "";
			for (auto &s : subs)
				if (s.first == j.a[1].s) {
					r.closedSubs.insert(s.first);
					r.live.erase(s.first);
				}
			r.lastError = "subscription closed: " + capText(msg, MAX_STATUS_TEXT);
		} else if (type == "AUTH") {
			if (j.a.size() != 2 || !isStr(1) || j.a[1].s.empty() || j.a[1].s.size() > 512) {
				fail(r, "relay sent a malformed message", true);
				return;
			}
			// NIP-42: answered for relays in our list only (we connect to no others), once per
			// connection
			if (r.authAnswered) return;
			r.authAnswered = true;
			NostrEvent a;
			a.kind = 22242;
			a.tags = {{"relay", r.u.url}, {"challenge", j.a[1].s}};
			if (!a.sign(identity, 0)) return;
			r.authId = a.id;
			Json m = Json::arr();
			m.add(Json::str("AUTH")).add(a.toJson());
			send(r, m.dump());
		}
		// other message types: ignored
	}

	/// Plan 13.8, steps 1-7 (the message size and JSON were checked by the caller).
	void handleEvent(Relay &r, const std::string &subId, const Json &ej)
	{
		const Json *kj = ej.get("kind");
		size_t maxContent = kj && kj->type == Json::INT && kj->i == 1059 ? WRAP_MAX_CONTENT :
			kj && kj->type == Json::INT && archival.count((int)kj->i) ? ARCHIVE_MAX_CONTENT : 2048;
		NostrEvent e;
		if (!NostrEvent::fromJson(ej, e, maxContent)) {
			// an event any relay should refuse counts against the relay; one that is valid Nostr
			// but over our limits (sizes, tag counts) is only dropped
			if (!nip01Shape(ej)) fail(r, "relay sent a malformed event", true);
			return;
		}
		auto kindIt = kinds.find(e.kind);
		if (kindIt == kinds.end()) return;
		if (!hasTag(e, "t", appTag)) return;
		uint8_t want[32], h[32], pk[32], sig[64];
		Crypto::fromHex(e.id, want, 32);
		eventHash(e, h);
		if (memcmp(h, want, 32) != 0) { fail(r, "relay sent a forged event", true); return; }
		if (!Crypto::fromHex(e.pubkey, pk, 32) || !Crypto::fromHex(e.sig, sig, 64) || !Crypto::schnorrVerify(pk, h, sig)) {
			fail(r, "relay sent a forged event", true);
			return;
		}
		int64_t now = unixTime();
		// clock skew estimate (display only): live events, not our own
		auto lv = r.live.find(subId);
		if (lv != r.live.end() && lv->second && e.pubkey != identityPub) {
			skew.push_back(now - e.created_at);
			if (skew.size() > 63) skew.pop_front();
		}
		const bool archived = archival.count(e.kind) > 0;
		if ((!archived && e.created_at < now - TIME_WINDOW) || e.created_at > now + TIME_WINDOW) return;
		for (auto &t : e.tags) {
			if (t.size() >= 1 && t[0] == "expiration") {
				int64_t exp;
				if (t.size() < 2 || !parseInt(t[1], exp) || exp <= now) return;
			}
		}
		int minPow = kindIt->second;
		if (minPow > 0) {
			if (leadingZeroBits(h) < minPow) return;
			bool committed = false;
			for (auto &t : e.tags) {
				int64_t target;
				if (t.size() >= 3 && t[0] == "nonce" && parseInt(t[2], target) && target >= minPow) committed = true;
			}
			if (!committed) return;
		}
		if (seenIds.has(e.id)) return;
		if (!archived && !seenKeys.has(e.pubkey)) {
			uint64_t ms = nowMs();
			if (ms - r.keyWindowStart >= 60000) {
				r.keyWindowStart = ms;
				r.keyWindowCount = 0;
			}
			if (r.keyWindowCount >= NEW_KEYS_PER_MINUTE) return;
			r.keyWindowCount++;
			seenKeys.add(e.pubkey);
		}
		seenIds.add(e.id);
		if (received.size() >= MAX_RECEIVED) received.pop_front();
		received.push_back(Received{std::move(e), r.u.url});
	}
};

NostrRelays::NostrRelays(const std::string &caPem, const uint8_t identitySecret[32], const std::string &appTag)
	: m(new Impl(caPem, identitySecret, appTag))
{
}

NostrRelays::~NostrRelays() {}

void NostrRelays::setRelays(const std::vector<std::string> &urls)
{
	std::vector<std::unique_ptr<Relay>> next;
	for (auto &u : urls) {
		if (next.size() >= MAX_RELAYS) break;
		RelayUrl p;
		if (!parseRelayUrl(u, p)) continue;
		bool dup = false;
		for (auto &n : next) dup |= n->u.url == p.url;
		if (dup) continue;
		std::unique_ptr<Relay> r;
		for (auto &old : m->relays)
			if (old && old->u.url == p.url) r = std::move(old);
		if (!r) {
			r.reset(new Relay);
			r->u = p;
		}
		// a fresh start: strikes forgiven, relays that are not connected tried again now
		r->strikes = 0;
		if (r->st == Relay::DEAD || r->st == Relay::STOPPED || r->st == Relay::WAIT) {
			r->st = Relay::WAIT;
			r->nextAttempt = 0;
			r->backoffMs = BACKOFF_MIN_MS;
		}
		next.push_back(std::move(r));
	}
	for (auto &old : m->relays)
		if (old) m->disconnect(*old);
	m->relays = std::move(next);
}

void NostrRelays::subscribe(const std::string &subId, const NostrFilter &filter)
{
	if (subId.empty() || subId.size() > 64) return;
	bool found = false;
	for (auto &s : m->subs)
		if (s.first == subId) { s.second = filter; found = true; }
	if (!found) {
		if (m->subs.size() >= MAX_SUBS) return;
		m->subs.emplace_back(subId, filter);
	}
	for (auto &r : m->relays)
		if (r->st == Relay::OPEN) m->sendReq(*r, subId, filter);
}

void NostrRelays::unsubscribe(const std::string &subId)
{
	auto it = std::find_if(m->subs.begin(), m->subs.end(), [&](const std::pair<std::string, NostrFilter> &s) { return s.first == subId; });
	if (it == m->subs.end()) return;
	m->subs.erase(it);
	Json msg = Json::arr();
	msg.add(Json::str("CLOSE")).add(Json::str(subId));
	for (auto &r : m->relays) {
		r->live.erase(subId);
		r->closedSubs.erase(subId);
		m->send(*r, msg.dump());
	}
}

void NostrRelays::publish(const NostrEvent &ev)
{
	Json msg = Json::arr();
	msg.add(Json::str("EVENT")).add(ev.toJson());
	std::string text = msg.dump();
	if (text.size() > MAX_MESSAGE) return;
	for (auto &r : m->relays) {
		switch (r->st) {
		case Relay::OPEN:
			m->send(*r, text);
			r->awaitingOk.emplace_back(ev.id, text);
			if (r->awaitingOk.size() > MAX_QUEUED) r->awaitingOk.pop_front();
			break;
		case Relay::WAIT:
			// about to connect (not waiting out a back-off: the event would be stale)
			if (r->nextAttempt > nowMs()) break;
			[[fallthrough]];
		case Relay::RESOLVING:
		case Relay::CONNECTING:
		case Relay::TLS:
		case Relay::UPGRADING:
			r->queue.emplace_back(ev.id, text);
			if (r->queue.size() > MAX_QUEUED) r->queue.pop_front();
			break;
		default:
			break;
		}
	}
}

void NostrRelays::allowKind(int kind, int minPowBits, bool archival)
{
	m->kinds[kind] = minPowBits;
	if (archival) m->archival.insert(kind); else m->archival.erase(kind);
}

bool NostrRelays::poll(Received &out)
{
	if (m->received.empty()) return false;
	out = std::move(m->received.front());
	m->received.pop_front();
	return true;
}

void NostrRelays::update()
{
	for (auto &r : m->relays) m->step(*r);
}

void NostrRelays::closeAll()
{
	for (auto &r : m->relays) {
		m->disconnect(*r);
		r->st = Relay::STOPPED;
	}
}

std::vector<NostrRelays::Status> NostrRelays::status() const
{
	std::vector<Status> v;
	for (auto &r : m->relays) {
		Status s;
		s.url = r->u.url;
		s.connected = r->st == Relay::OPEN;
		s.lastError = r->lastError;
		v.push_back(s);
	}
	return v;
}

int NostrRelays::connectedCount() const
{
	int n = 0;
	for (auto &r : m->relays) n += r->st == Relay::OPEN;
	return n;
}

int64_t NostrRelays::clockSkew() const
{
	if (m->skew.size() < 3) return 0;
	std::vector<int64_t> v(m->skew.begin(), m->skew.end());
	std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
	return v[v.size() / 2];
}

} // namespace P2P

/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pnat.cpp: STUN client and router port mapping (PCP, NAT-PMP, UPnP IGD), see p2pnat.h and
**	ONLINEPLAN.md 14.2 and 14.3.
**
**	Every parser here reads only inside the buffer it is given, checks every length before using
**	it, and sizes nothing from a received value (all limits are constants of this file).
*/
#include "p2pnat.h"
#include "p2pcrypto.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

namespace P2P {

static const uint32_t STUN_COOKIE = 0x2112A442;
static const size_t HTTP_LIMIT = 16384;		// whole HTTP response (headers + body)
static const size_t HTTP_HEADER_LIMIT = 8192;
static const int HTTP_TIME_MS = 3000;
static const size_t XML_MAX_DEPTH = 16;
static const size_t XML_MAX_NODES = 512;
static const size_t XML_MAX_TEXT = 2048;
static const size_t XML_MAX_NAME = 128;
static const size_t URL_MAX = 256;
static const size_t RECORD_FILE_MAX = 16384;
static const size_t RECORD_LINES_MAX = 64;
static const char *const IGD_DEVICES[2] = {
	"urn:schemas-upnp-org:device:InternetGatewayDevice:1",
	"urn:schemas-upnp-org:device:InternetGatewayDevice:2",
};
static const char *const WAN_SERVICES[3] = {	// in order of preference
	"urn:schemas-upnp-org:service:WANIPConnection:2",
	"urn:schemas-upnp-org:service:WANIPConnection:1",
	"urn:schemas-upnp-org:service:WANPPPConnection:1",
};

static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static bool isDigitC(char c) { return c >= '0' && c <= '9'; }
static char lowerC(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c; }
static bool iequalPrefix(const std::string &s, const char *prefix)
{
	size_t n = strlen(prefix);
	if (s.size() < n)
		return false;
	for (size_t i = 0; i < n; ++i)
		if (lowerC(s[i]) != lowerC(prefix[i]))
			return false;
	return true;
}
static bool iequal(const std::string &a, const char *b) { return a.size() == strlen(b) && iequalPrefix(a, b); }
static std::string trim(const std::string &s)
{
	size_t a = 0, b = s.size();
	while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n'))
		++a;
	while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n'))
		--b;
	return s.substr(a, b - a);
}
/// Decimal 1..65535 without leading zeros.
static bool parsePortText(const std::string &s, uint16_t &port)
{
	if (s.empty() || s.size() > 5 || s[0] == '0')
		return false;
	unsigned v = 0;
	for (char c : s) {
		if (!isDigitC(c))
			return false;
		v = v * 10 + (unsigned)(c - '0');
	}
	if (v < 1 || v > 65535)
		return false;
	port = (uint16_t)v;
	return true;
}

// ================================================================ parsers
namespace NatParse {

int stunResponse(const uint8_t *d, size_t n, const uint8_t txid[12], Addr &mapped)
{
	if (!d || n < 20 || n > StunClient::MAX_REPLY || (d[0] & 0xc0) != 0)
		return -1;
	uint16_t type = be16(d), len = be16(d + 2);
	if ((size_t)len != n - 20 || (len & 3) != 0 || be32(d + 4) != STUN_COOKIE || memcmp(d + 8, txid, 12) != 0)
		return -1;
	if (type == 0x0111)
		return 0;	// Binding error response
	if (type != 0x0101)
		return -1;
	bool found = false;
	size_t off = 20;
	while (off < n) {
		if (n - off < 4)
			return -1;
		uint16_t at = be16(d + off), al = be16(d + off + 2);
		size_t padded = ((size_t)al + 3) & ~(size_t)3;
		if (padded > n - off - 4)
			return -1;
		const uint8_t *v = d + off + 4;
		if (at == 0x0020 && !found) {	// XOR-MAPPED-ADDRESS (only the first one counts)
			Addr a;
			if (al == 8 && v[1] == 0x01) {
				a.family = 4;
				for (int i = 0; i < 4; ++i)
					a.ip[i] = (uint8_t)(v[4 + i] ^ (uint8_t)(STUN_COOKIE >> (24 - 8 * i)));
			} else if (al == 20 && v[1] == 0x02) {
				a.family = 6;
				uint8_t key[16];
				put32(key, STUN_COOKIE);
				memcpy(key + 4, txid, 12);
				for (int i = 0; i < 16; ++i)
					a.ip[i] = (uint8_t)(v[4 + i] ^ key[i]);
			} else {
				return -1;
			}
			a.port = (uint16_t)(be16(v + 2) ^ (uint16_t)(STUN_COOKIE >> 16));
			if (a.port == 0)
				return -1;
			mapped = a;
			found = true;
		}
		off += 4 + padded;
	}
	return found ? 1 : -1;
}

int pcpReply(const uint8_t *d, size_t n, const uint8_t nonce[12], uint16_t internalPort, PcpReply &out)
{
	if (!d || n < 4)
		return REPLY_IGNORE;
	if (d[0] == 0) {
		// A NAT-PMP-only server answers a PCP request with "unsupported version" (RFC 6887 9).
		if ((n == 8 || n == 12 || n == 16) && d[1] >= 128 && be16(d + 2) == 1)
			return REPLY_UNSUPPORTED;
		return REPLY_IGNORE;
	}
	if (d[0] != 2 || d[1] != 0x81)
		return REPLY_IGNORE;
	if (n == 24) {
		// Header-only error (no opcode data): accepted only as a failure.
		return d[3] != 0 ? REPLY_ERROR : REPLY_IGNORE;
	}
	if (n != 60)
		return REPLY_IGNORE;	// options (or garbage): we sent none and accept none
	if (memcmp(d + 24, nonce, 12) != 0 || d[36] != 17 || be16(d + 40) != internalPort)
		return REPLY_IGNORE;
	out.result = d[3];
	out.lifetime = be32(d + 4);
	if (out.result != 0)
		return REPLY_ERROR;
	static const uint8_t mappedPrefix[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
	uint16_t extPort = be16(d + 42);
	if (memcmp(d + 44, mappedPrefix, 12) != 0 || extPort == 0 || out.lifetime == 0)
		return REPLY_IGNORE;
	out.external = Addr::v4(d[56], d[57], d[58], d[59], extPort);
	return REPLY_OK;
}

int natpmpExternal(const uint8_t *d, size_t n, Addr &ext)
{
	if (!d || (n != 8 && n != 12) || d[0] != 0 || d[1] != 128)
		return REPLY_IGNORE;
	if (be16(d + 2) != 0)
		return REPLY_ERROR;
	if (n != 12)
		return REPLY_IGNORE;
	ext = Addr::v4(d[8], d[9], d[10], d[11], 0);
	return REPLY_OK;
}

int natpmpMap(const uint8_t *d, size_t n, uint16_t internalPort, uint16_t &extPort, uint32_t &lifetime)
{
	if (!d || (n != 8 && n != 16) || d[0] != 0 || d[1] != 129)
		return REPLY_IGNORE;
	if (n == 8)
		return be16(d + 2) != 0 ? REPLY_ERROR : REPLY_IGNORE;
	if (be16(d + 8) != internalPort)
		return REPLY_IGNORE;
	if (be16(d + 2) != 0)
		return REPLY_ERROR;
	extPort = be16(d + 10);
	lifetime = be32(d + 12);
	if (extPort == 0 || lifetime == 0)
		return REPLY_IGNORE;
	return REPLY_OK;
}

static bool printableValue(const std::string &v)
{
	for (char c : v)
		if ((unsigned char)c < 0x20 || (unsigned char)c > 0x7e)
			return false;
	return true;
}

bool ssdpReply(const char *d, size_t n, std::string &location)
{
	if (!d || n < 12 || n > 2048)
		return false;
	std::string s(d, n);
	if (s.compare(0, 13, "HTTP/1.1 200 ") != 0 && s.compare(0, 13, "HTTP/1.0 200 ") != 0)
		return false;
	std::string loc, st;
	bool haveLoc = false, haveSt = false;
	size_t pos = s.find('\n');
	int lines = 0;
	while (pos != std::string::npos && pos + 1 < s.size() && lines++ < 64) {
		size_t start = pos + 1;
		size_t eol = s.find('\n', start);
		std::string line = s.substr(start, (eol == std::string::npos ? s.size() : eol) - start);
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		if (line.empty())
			break;
		size_t colon = line.find(':');
		if (colon != std::string::npos) {
			std::string name = trim(line.substr(0, colon)), value = trim(line.substr(colon + 1));
			if (iequal(name, "location")) {
				if (haveLoc)
					return false;	// two different locations: refuse
				loc = value;
				haveLoc = true;
			} else if (iequal(name, "st")) {
				if (haveSt)
					return false;
				st = value;
				haveSt = true;
			}
		}
		pos = eol;
	}
	if (!haveLoc || !haveSt || loc.empty() || loc.size() > URL_MAX || !printableValue(loc))
		return false;
	if (st != IGD_DEVICES[0] && st != IGD_DEVICES[1])
		return false;
	location = loc;
	return true;
}

static bool validPath(const std::string &p)
{
	if (p.empty() || p[0] != '/' || p.size() > URL_MAX || (p.size() > 1 && p[1] == '/'))
		return false;
	for (char c : p) {
		unsigned char u = (unsigned char)c;
		if (u <= 0x20 || u > 0x7e || c == '#' || c == '\\' || c == '"' || c == '<' || c == '>')
			return false;
	}
	return true;
}

std::string HttpUrl::str() const { return "http://" + host.str() + path; }

bool httpUrl(const std::string &url, const Addr &gateway, HttpUrl &out)
{
	if (url.size() > URL_MAX || !iequalPrefix(url, "http://") || gateway.family != 4)
		return false;
	size_t a = 7, slash = url.find('/', a);
	std::string auth = url.substr(a, (slash == std::string::npos ? url.size() : slash) - a);
	if (auth.empty() || auth.size() > 21)
		return false;
	for (char c : auth)
		if (!isDigitC(c) && c != '.' && c != ':')
			return false;	// IPv4 address and port only: no names, no user info
	Addr h;
	if (!Addr::parse(auth, h) || h.family != 4 || !h.sameIp(gateway))
		return false;
	if (h.port == 0)
		h.port = 80;
	std::string path = slash == std::string::npos ? "/" : url.substr(slash);
	if (!validPath(path))
		return false;
	out.host = h;
	out.path = path;
	return true;
}

bool controlUrl(const std::string &refIn, const HttpUrl &base, const Addr &gateway, HttpUrl &out)
{
	std::string ref = trim(refIn);
	if (ref.empty() || ref.size() > URL_MAX)
		return false;
	if (iequalPrefix(ref, "http://"))
		return httpUrl(ref, gateway, out);
	if (ref.find("://") != std::string::npos || ref.find(':') != std::string::npos)
		return false;	// another scheme (or something that looks like one)
	if (!base.host.sameIp(gateway) || base.host.family != 4)
		return false;
	std::string path;
	if (ref[0] == '/') {
		path = ref;
	} else {
		size_t last = base.path.rfind('/');
		path = (last == std::string::npos ? std::string("/") : base.path.substr(0, last + 1)) + ref;
	}
	if (!validPath(path))
		return false;
	out.host = base.host;
	out.path = path;
	return true;
}

int httpResponse(const std::string &data, bool closed, int &status, std::string &body)
{
	if (data.size() > HTTP_LIMIT)
		return HTTP_BAD;
	size_t hend = data.find("\r\n\r\n");
	if (hend == std::string::npos || hend > HTTP_HEADER_LIMIT)
		return (closed || data.size() > HTTP_HEADER_LIMIT) ? HTTP_BAD : HTTP_MORE;
	// Status line.
	if (data.size() < 12 || (data.compare(0, 9, "HTTP/1.1 ") != 0 && data.compare(0, 9, "HTTP/1.0 ") != 0))
		return HTTP_BAD;
	if (!isDigitC(data[9]) || !isDigitC(data[10]) || !isDigitC(data[11]) || (data[12] != ' ' && data[12] != '\r'))
		return HTTP_BAD;
	int st = (data[9] - '0') * 100 + (data[10] - '0') * 10 + (data[11] - '0');
	if (st < 200 || st > 599)
		return HTTP_BAD;
	// Headers.
	size_t pos = data.find("\r\n");
	bool haveLen = false, chunked = false;
	size_t clen = 0;
	int lines = 0;
	while (pos < hend) {
		size_t start = pos + 2;
		size_t eol = data.find("\r\n", start);
		if (eol == std::string::npos || eol > hend || ++lines > 100)
			return HTTP_BAD;
		std::string line = data.substr(start, eol - start);
		pos = eol;
		if (line.empty())
			break;
		if (line[0] == ' ' || line[0] == '\t')
			return HTTP_BAD;	// obsolete line folding
		size_t colon = line.find(':');
		if (colon == std::string::npos || colon == 0)
			return HTTP_BAD;
		std::string name = line.substr(0, colon), value = trim(line.substr(colon + 1));
		for (char c : name)
			if (!(isDigitC(c) || (lowerC(c) >= 'a' && lowerC(c) <= 'z') || c == '-' || c == '_'))
				return HTTP_BAD;
		if (iequal(name, "content-length")) {
			if (value.empty() || value.size() > 6)
				return HTTP_BAD;
			size_t v = 0;
			for (char c : value) {
				if (!isDigitC(c))
					return HTTP_BAD;
				v = v * 10 + (size_t)(c - '0');
			}
			if (v > HTTP_LIMIT || (haveLen && v != clen))
				return HTTP_BAD;
			clen = v;
			haveLen = true;
		} else if (iequal(name, "transfer-encoding")) {
			if (!iequal(value, "chunked"))
				return HTTP_BAD;
			chunked = true;
		}
	}
	if (haveLen && chunked)
		return HTTP_BAD;
	size_t b = hend + 4;
	if (haveLen) {
		if (data.size() - b < clen)
			return closed ? HTTP_BAD : HTTP_MORE;
		body = data.substr(b, clen);
	} else if (chunked) {
		std::string out;
		size_t p = b;
		for (int chunks = 0;; ++chunks) {
			if (chunks > 4096)
				return HTTP_BAD;
			size_t eol = data.find("\r\n", p);
			if (eol == std::string::npos)
				return (closed || data.size() - p > 16) ? HTTP_BAD : HTTP_MORE;
			size_t hlen = eol - p;
			if (hlen == 0 || hlen > 6)
				return HTTP_BAD;
			size_t sz = 0;
			for (size_t i = p; i < eol; ++i) {
				char c = data[i];
				int h = isDigitC(c) ? c - '0' : (lowerC(c) >= 'a' && lowerC(c) <= 'f') ? lowerC(c) - 'a' + 10 : -1;
				if (h < 0)
					return HTTP_BAD;
				sz = sz * 16 + (size_t)h;
			}
			if (sz > HTTP_LIMIT)
				return HTTP_BAD;
			p = eol + 2;
			if (sz == 0) {
				// Trailer lines (ignored) up to the empty line.
				for (int t = 0;; ++t) {
					if (t > 32)
						return HTTP_BAD;
					size_t e = data.find("\r\n", p);
					if (e == std::string::npos)
						return closed ? HTTP_BAD : HTTP_MORE;
					if (e == p)
						break;
					p = e + 2;
				}
				break;
			}
			if (data.size() - p < sz + 2)
				return closed ? HTTP_BAD : HTTP_MORE;
			if (data[p + sz] != '\r' || data[p + sz + 1] != '\n')
				return HTTP_BAD;
			out.append(data, p, sz);
			if (out.size() > HTTP_LIMIT)
				return HTTP_BAD;
			p += sz + 2;
		}
		body = out;
	} else {
		if (!closed)
			return HTTP_MORE;
		body = data.substr(b);
	}
	status = st;
	return HTTP_OK;
}

// ---------------------------------------------------------------- XML
static bool xmlNameStart(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == ':'; }
static bool xmlNameChar(char c) { return xmlNameStart(c) || isDigitC(c) || c == '-' || c == '.'; }
static bool xmlSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

/// One of the five predefined entities at d[i] ('&'); appends the character and advances i.
static bool xmlEntity(const char *d, size_t n, size_t &i, std::string *out)
{
	static const struct { const char *name; char c; } ents[5] = {
		{ "&lt;", '<' }, { "&gt;", '>' }, { "&amp;", '&' }, { "&quot;", '"' }, { "&apos;", '\'' } };
	for (const auto &e : ents) {
		size_t l = strlen(e.name);
		if (n - i >= l && memcmp(d + i, e.name, l) == 0) {
			if (out)
				*out += e.c;
			i += l;
			return true;
		}
	}
	return false;	// numeric references and every other entity are refused
}

bool xml(const char *d, size_t n, std::vector<XmlNode> &nodes)
{
	nodes.clear();
	if (!d || n == 0 || n > HTTP_LIMIT)
		return false;
	size_t i = 0;
	if (n >= 3 && (uint8_t)d[0] == 0xef && (uint8_t)d[1] == 0xbb && (uint8_t)d[2] == 0xbf)
		i = 3;	// UTF-8 byte order mark
	std::vector<int> stack;
	std::vector<std::string> names;	// the full (prefixed) names of the open elements
	bool rootDone = false;
	while (i < n) {
		char c = d[i];
		if (c == '\0')
			return false;
		if (c != '<') {
			if (stack.empty()) {
				if (!xmlSpace(c))
					return false;	// text outside the root element
				++i;
				continue;
			}
			std::string &t = nodes[(size_t)stack.back()].text;
			if (c == '&') {
				if (!xmlEntity(d, n, i, &t))
					return false;
			} else {
				t += c;
				++i;
			}
			if (t.size() > XML_MAX_TEXT)
				return false;
			continue;
		}
		// Markup.
		if (n - i >= 2 && d[i + 1] == '?') {
			const char *e = nullptr;
			for (size_t k = i + 2; k + 1 < n; ++k)
				if (d[k] == '?' && d[k + 1] == '>') { e = d + k; break; }
			if (!e)
				return false;
			i = (size_t)(e - d) + 2;
			continue;
		}
		if (n - i >= 2 && d[i + 1] == '!') {
			if (n - i >= 4 && d[i + 2] == '-' && d[i + 3] == '-') {
				size_t k = i + 4;
				bool closedC = false;
				for (; k + 2 < n; ++k)
					if (d[k] == '-' && d[k + 1] == '-' && d[k + 2] == '>') { closedC = true; break; }
				if (!closedC)
					return false;
				i = k + 3;
				continue;
			}
			return false;	// <!DOCTYPE, <!ENTITY, <![CDATA[ ...: refused
		}
		bool closing = n - i >= 2 && d[i + 1] == '/';
		size_t k = i + (closing ? 2 : 1);
		if (k >= n || !xmlNameStart(d[k]))
			return false;
		size_t ns = k;
		while (k < n && xmlNameChar(d[k]))
			++k;
		if (k - ns > XML_MAX_NAME)
			return false;
		std::string name(d + ns, k - ns);
		size_t colon = name.rfind(':');
		std::string local = colon == std::string::npos ? name : name.substr(colon + 1);
		if (local.empty())
			return false;
		if (closing) {
			while (k < n && xmlSpace(d[k]))
				++k;
			if (k >= n || d[k] != '>' || stack.empty() || names.back() != name)
				return false;	// the end tag must close the open element
			stack.pop_back();
			names.pop_back();
			i = k + 1;
			if (stack.empty())
				rootDone = true;
			continue;
		}
		if (rootDone || stack.size() >= XML_MAX_DEPTH || nodes.size() >= XML_MAX_NODES)
			return false;
		// Attributes: name = "value" | 'value', checked and ignored.
		bool selfClose = false;
		for (int attrs = 0;; ++attrs) {
			if (attrs > 64)
				return false;
			bool sp = false;
			while (k < n && xmlSpace(d[k])) {
				++k;
				sp = true;
			}
			if (k >= n)
				return false;
			if (d[k] == '>') {
				++k;
				break;
			}
			if (d[k] == '/') {
				if (k + 1 >= n || d[k + 1] != '>')
					return false;
				k += 2;
				selfClose = true;
				break;
			}
			if (!sp || !xmlNameStart(d[k]))
				return false;
			size_t an = k;
			while (k < n && xmlNameChar(d[k]))
				++k;
			if (k - an > XML_MAX_NAME)
				return false;
			while (k < n && xmlSpace(d[k]))
				++k;
			if (k >= n || d[k] != '=')
				return false;
			++k;
			while (k < n && xmlSpace(d[k]))
				++k;
			if (k >= n || (d[k] != '"' && d[k] != '\''))
				return false;
			char q = d[k++];
			while (k < n && d[k] != q) {
				if (d[k] == '<' || d[k] == '\0')
					return false;
				if (d[k] == '&') {
					if (!xmlEntity(d, n, k, nullptr))
						return false;
				} else {
					++k;
				}
			}
			if (k >= n)
				return false;
			++k;	// closing quote
		}
		XmlNode node;
		node.name = local;
		node.parent = stack.empty() ? -1 : stack.back();
		nodes.push_back(node);
		if (!selfClose) {
			stack.push_back((int)nodes.size() - 1);
			names.push_back(name);
		} else if (stack.empty()) {
			rootDone = true;
		}
		i = k;
	}
	return stack.empty() && rootDone && !nodes.empty();
}

bool findWanService(const std::vector<XmlNode> &nodes, std::string &serviceType, std::string &controlUrlOut, std::string &urlBase)
{
	int bestRank = 99;
	urlBase.clear();
	for (size_t i = 0; i < nodes.size(); ++i) {
		if (nodes[i].name == "URLBase" && urlBase.empty())
			urlBase = trim(nodes[i].text);
		if (nodes[i].name != "service")
			continue;
		std::string type, ctl;
		bool haveType = false, haveCtl = false;
		for (size_t j = i + 1; j < nodes.size(); ++j) {
			if (nodes[j].parent != (int)i)
				continue;
			if (nodes[j].name == "serviceType" && !haveType) {
				type = trim(nodes[j].text);
				haveType = true;
			} else if (nodes[j].name == "controlURL" && !haveCtl) {
				ctl = trim(nodes[j].text);
				haveCtl = true;
			}
		}
		if (!haveType || !haveCtl || ctl.empty())
			continue;
		for (int r = 0; r < 3; ++r)
			if (type == WAN_SERVICES[r] && r < bestRank) {
				bestRank = r;
				serviceType = type;
				controlUrlOut = ctl;
			}
	}
	return bestRank < 99;
}

int soapReply(const std::string &body, int status, const std::string &action, int &errorCode, std::string &externalIp)
{
	std::vector<XmlNode> nodes;
	if (!xml(body.data(), body.size(), nodes))
		return -1;
	if (status == 200) {
		std::string want = action + "Response";
		for (size_t i = 0; i < nodes.size(); ++i) {
			if (nodes[i].name != want)
				continue;
			externalIp.clear();
			for (size_t j = i + 1; j < nodes.size(); ++j)
				if (nodes[j].parent == (int)i && nodes[j].name == "NewExternalIPAddress") {
					externalIp = trim(nodes[j].text);
					break;
				}
			return 1;
		}
		return -1;
	}
	if (status == 500) {
		for (size_t i = 0; i < nodes.size(); ++i) {
			if (nodes[i].name != "errorCode" || nodes[i].parent < 0 || nodes[(size_t)nodes[i].parent].name != "UPnPError")
				continue;
			std::string t = trim(nodes[i].text);
			if (t.empty() || t.size() > 4)
				return -1;
			int v = 0;
			for (char c : t) {
				if (!isDigitC(c))
					return -1;
				v = v * 10 + (c - '0');
			}
			errorCode = v;
			return 0;
		}
	}
	return -1;
}

std::string Record::line() const
{
	return "UDP " + std::to_string(externalPort) + " " + client.ipStr() + " " + controlUrl + " " + serviceType;
}

bool recordLine(const std::string &lineIn, Record &out)
{
	std::string line = lineIn;
	if (!line.empty() && line.back() == '\r')
		line.pop_back();
	if (line.empty() || line.size() > 512)
		return false;
	std::vector<std::string> f;
	size_t p = 0;
	while (f.size() < 6) {
		size_t sp = line.find(' ', p);
		f.push_back(line.substr(p, (sp == std::string::npos ? line.size() : sp) - p));
		if (sp == std::string::npos)
			break;
		p = sp + 1;
	}
	if (f.size() != 5 || f[0] != "UDP")
		return false;
	Record r;
	if (!parsePortText(f[1], r.externalPort))
		return false;
	if (!Addr::parse(f[2], r.client) || r.client.family != 4 || r.client.port != 0)
		return false;
	// The control URL's own host is its router; httpUrl() checks the rest.
	if (!iequalPrefix(f[3], "http://"))
		return false;
	size_t slash = f[3].find('/', 7);
	Addr host;
	if (slash == std::string::npos || !Addr::parse(f[3].substr(7, slash - 7), host) || host.family != 4)
		return false;
	HttpUrl u;
	if (!httpUrl(f[3], host, u))
		return false;
	bool known = false;
	for (const char *s : WAN_SERVICES)
		if (f[4] == s)
			known = true;
	if (!known)
		return false;
	r.controlUrl = u.str();
	r.serviceType = f[4];
	out = r;
	return true;
}

} // namespace NatParse

using namespace NatParse;

// ================================================================ STUN client
StunClient::StunClient(UdpSocket &sock) : m_sock(sock) {}

bool StunClient::isStun(const uint8_t *d, size_t n)
{
	if (!d || n < 20 || (d[0] & 0xc0) != 0 || be32(d + 4) != STUN_COOKIE)
		return false;
	size_t len = be16(d + 2);
	return len == n - 20 && (len & 3) == 0;
}

bool StunClient::start(const std::vector<Addr> &servers, uint64_t now)
{
	m_servers.clear();
	m_started = true;
	uint8_t fam = m_sock.localAddr().family;
	for (const Addr &a : servers) {
		if (!a.valid() || a.port == 0 || (fam && a.family != fam) || m_servers.size() >= 2)
			continue;
		bool dup = false;
		for (const Server &s : m_servers)
			dup = dup || s.addr == a;
		if (dup)
			continue;
		Server s;
		s.addr = a;
		s.nextAt = now;
		if (!Crypto::random(s.txid, sizeof s.txid)) {
			m_servers.clear();
			return false;
		}
		m_servers.push_back(s);
	}
	poll(now);
	return !m_servers.empty();
}

void StunClient::send(Server &s)
{
	uint8_t req[20];
	put16(req, 0x0001);	// Binding request
	put16(req + 2, 0);
	put32(req + 4, STUN_COOKIE);
	memcpy(req + 8, s.txid, 12);
	m_sock.sendTo(s.addr, req, sizeof req);
}

void StunClient::poll(uint64_t now)
{
	for (Server &s : m_servers) {
		if (s.finished || now < s.nextAt)
			continue;
		if (s.sent >= TRIES) {
			s.finished = true;	// silent for 500 ms after the third request: skipped
			continue;
		}
		send(s);
		++s.sent;
		s.nextAt = now + RETRY_MS;
	}
}

bool StunClient::handle(const Addr &from, const uint8_t *d, size_t n)
{
	if (n > MAX_REPLY || !isStun(d, n))
		return false;
	for (Server &s : m_servers) {
		if (s.finished || s.sent == 0 || from != s.addr)
			continue;
		Addr mapped;
		int r = stunResponse(d, n, s.txid, mapped);
		if (r < 0)
			continue;
		if (r == 0) {
			s.finished = true;	// the server answered with an error
			return true;
		}
		if (mapped.family != s.addr.family)
			continue;
		s.mapped = mapped;
		s.ok = true;
		s.finished = true;
		return true;
	}
	return false;
}

bool StunClient::done() const
{
	for (const Server &s : m_servers)
		if (!s.finished)
			return false;
	return true;
}

int StunClient::answered() const
{
	int n = 0;
	for (const Server &s : m_servers)
		n += s.ok ? 1 : 0;
	return n;
}

bool StunClient::mapped(Addr &out) const
{
	for (const Server &s : m_servers)
		if (s.ok) {
			out = s.mapped;
			return true;
		}
	return false;
}

bool StunClient::symmetric() const
{
	const Addr *first = nullptr;
	for (const Server &s : m_servers) {
		if (!s.ok)
			continue;
		if (first && *first != s.mapped)
			return true;
		first = &s.mapped;
	}
	return false;
}

std::vector<Addr> resolveServers(const std::vector<std::string> &hostPorts, uint8_t family, int timeoutMs)
{
	std::vector<Addr> out;
	for (size_t i = 0; i < hostPorts.size() && i < 8; ++i) {
		std::string e = trim(hostPorts[i]);
		Addr lit;
		if (Addr::parse(e, lit)) {
			if (lit.port != 0 && lit.family == family)
				out.push_back(lit);
			continue;
		}
		size_t colon = e.rfind(':');
		uint16_t port = 0;
		if (colon == std::string::npos || !parsePortText(e.substr(colon + 1), port))
			continue;
		for (const Addr &a : resolve(e.substr(0, colon), port, timeoutMs))
			if (a.family == family) {
				out.push_back(a);
				break;
			}
	}
	return out;
}

// ================================================================ HTTP over TCP (poll-driven)
namespace {

struct Http {
	std::unique_ptr<TcpSocket> sock;
	std::string out, in;
	size_t sent = 0;
	uint64_t deadline = 0;
	bool active = false;

	void begin(const Addr &to, const std::string &req, uint64_t now, int ms)
	{
		sock = connectTcp(to);
		out = req;
		in.clear();
		sent = 0;
		deadline = now + (uint64_t)ms;
		active = sock != nullptr;
	}
	void abort()
	{
		sock.reset();
		active = false;
	}
	int step(uint64_t now, int &status, std::string &body)
	{
		if (!active)
			return HTTP_BAD;
		if (now > deadline) {
			abort();
			return HTTP_BAD;
		}
		TcpSocket::State st = sock->state();
		if (st == TcpSocket::CONNECTING)
			return HTTP_MORE;
		if (st == TcpSocket::CLOSED && sent < out.size()) {
			abort();
			return HTTP_BAD;
		}
		while (sent < out.size()) {
			int r = sock->send(out.data() + sent, out.size() - sent);
			if (r < 0) {
				abort();
				return HTTP_BAD;
			}
			if (r == 0)
				return HTTP_MORE;
			sent += (size_t)r;
		}
		bool closed = false;
		for (int k = 0; k < 16; ++k) {
			char buf[4096];
			int r = sock->recv(buf, sizeof buf);
			if (r < 0) {
				closed = true;
				break;
			}
			if (r == 0)
				break;
			in.append(buf, (size_t)r);
			if (in.size() > HTTP_LIMIT) {
				abort();
				return HTTP_BAD;
			}
		}
		int res = httpResponse(in, closed, status, body);
		if (res != HTTP_MORE)
			abort();
		return res;
	}
};

std::string soapRequest(const HttpUrl &u, const std::string &service, const std::string &action, const std::string &args)
{
	std::string body =
		"<?xml version=\"1.0\"?>\r\n"
		"<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
		"s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>"
		"<u:" + action + " xmlns:u=\"" + service + "\">" + args + "</u:" + action + ">"
		"</s:Body></s:Envelope>\r\n";
	return "POST " + u.path + " HTTP/1.1\r\n"
		"Host: " + u.host.str() + "\r\n"
		"Content-Type: text/xml; charset=\"utf-8\"\r\n"
		"SOAPAction: \"" + service + "#" + action + "\"\r\n"
		"Content-Length: " + std::to_string(body.size()) + "\r\n"
		"Connection: close\r\n\r\n" + body;
}

std::string addArgs(uint16_t extPort, uint16_t intPort, const Addr &client, uint32_t lease)
{
	return "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(extPort) +
		"</NewExternalPort><NewProtocol>UDP</NewProtocol><NewInternalPort>" + std::to_string(intPort) +
		"</NewInternalPort><NewInternalClient>" + client.ipStr() +
		"</NewInternalClient><NewEnabled>1</NewEnabled><NewPortMappingDescription>Generals</NewPortMappingDescription>"
		"<NewLeaseDuration>" + std::to_string(lease) + "</NewLeaseDuration>";
}

std::string deleteArgs(uint16_t extPort)
{
	return "<NewRemoteHost></NewRemoteHost><NewExternalPort>" + std::to_string(extPort) +
		"</NewExternalPort><NewProtocol>UDP</NewProtocol>";
}

/// A SOAP call that waits (at most ms). Returns soapReply()'s result, -1 on any failure.
int blockingSoap(const HttpUrl &u, const std::string &service, const std::string &action, const std::string &args, int ms, int &err)
{
	if (ms <= 0)
		return -1;
	Http h;
	h.begin(u.host, soapRequest(u, service, action, args), nowMs(), ms);
	for (;;) {
		int status = 0;
		std::string body;
		int r = h.step(nowMs(), status, body);
		if (r == HTTP_MORE) {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
			continue;
		}
		if (r == HTTP_BAD)
			return -1;
		std::string ip;
		return soapReply(body, status, action, err, ip);
	}
}

// ---------------------------------------------------------------- the record file
bool readRecordFile(const std::string &path, std::vector<std::string> &lines)
{
	lines.clear();
	FILE *f = fopen(path.c_str(), "rb");
	if (!f)
		return false;
	std::string text;
	char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
		text.append(buf, n);
		if (text.size() > RECORD_FILE_MAX)
			break;
	}
	fclose(f);
	if (text.size() > RECORD_FILE_MAX)
		text.resize(RECORD_FILE_MAX);
	size_t p = 0;
	while (p < text.size() && lines.size() < RECORD_LINES_MAX) {
		size_t e = text.find('\n', p);
		std::string l = text.substr(p, (e == std::string::npos ? text.size() : e) - p);
		if (!l.empty() && l.back() == '\r')
			l.pop_back();
		if (!l.empty())
			lines.push_back(l);
		if (e == std::string::npos)
			break;
		p = e + 1;
	}
	return true;
}

bool writeRecordFile(const std::string &path, const std::vector<std::string> &lines)
{
	if (lines.empty()) {
		remove(path.c_str());
		FILE *f = fopen(path.c_str(), "rb");
		if (f)
			fclose(f);
		return f == nullptr;
	}
	std::string tmp = path + ".tmp";
	FILE *f = fopen(tmp.c_str(), "wb");
	if (!f)
		return false;
	bool ok = true;
	for (const std::string &l : lines)
		ok = ok && fprintf(f, "%s\n", l.c_str()) > 0;
	ok = (fflush(f) == 0) && ok;
	ok = (fclose(f) == 0) && ok;
	if (!ok) {
		remove(tmp.c_str());
		return false;
	}
#ifdef _WIN32
	remove(path.c_str());
#endif
	if (rename(tmp.c_str(), path.c_str()) != 0) {
		remove(tmp.c_str());
		return false;
	}
	return true;
}

bool addRecord(const std::string &path, const Record &r)
{
	if (path.empty())
		return false;
	std::vector<std::string> lines;
	readRecordFile(path, lines);
	std::string l = r.line();
	if (std::find(lines.begin(), lines.end(), l) == lines.end()) {
		if (lines.size() >= RECORD_LINES_MAX)
			return false;
		lines.push_back(l);
	}
	return writeRecordFile(path, lines);
}

void removeRecord(const std::string &path, const Record &r)
{
	std::vector<std::string> lines;
	if (path.empty() || !readRecordFile(path, lines))
		return;
	std::string l = r.line();
	lines.erase(std::remove(lines.begin(), lines.end(), l), lines.end());
	writeRecordFile(path, lines);
}

} // namespace

// ================================================================ port mapper
struct PortMapper::Impl {
	enum Phase { PH_NONE, PH_PCP, PH_PMP_EXT, PH_PMP_MAP, PH_SSDP, PH_DESC, PH_UPNP_EXT, PH_UPNP_ADD, PH_HOLD, PH_ASK };

	PortMapper *o;
	Config cfg;
	std::unique_ptr<UdpSocket> udp;
	Phase phase = PH_NONE;
	uint64_t deadline = 0, phaseStart = 0, nextSend = 0;
	int sends = 0;
	bool renewing = false;
	uint64_t renewAt = 0, expireAt = 0;
	uint8_t nonce[12] = {};
	uint16_t extPort = 0;	// requested / assigned external port
	Addr extIp;
	// What may exist on the router (for close()).
	bool pcpRequested = false, pmpRequested = false, upnpAddSent = false;
	// UPnP
	HttpUrl location, control;
	std::string serviceType;
	Http http;
	uint32_t lease = LEASE_SECONDS;
	int conflicts = 0;

	Impl(PortMapper *owner, const Config &c) : o(owner), cfg(c) {}

	Addr pcpServer() const
	{
		Addr a = cfg.gateway;
		a.port = cfg.pcpPort;
		return a;
	}

	void enter(Phase p, uint64_t now)
	{
		phase = p;
		phaseStart = now;
		nextSend = now;
		sends = 0;
	}

	// -------------------------------------------------- requests
	void sendPcp(uint32_t lifetime)
	{
		uint8_t r[60] = {};
		r[0] = 2;
		r[1] = 1;	// MAP request
		put32(r + 4, lifetime);
		r[18] = 0xff;
		r[19] = 0xff;
		memcpy(r + 20, cfg.local.ip, 4);	// client address, IPv4-mapped
		memcpy(r + 24, nonce, 12);
		r[36] = 17;	// UDP
		put16(r + 40, cfg.internalPort);
		put16(r + 42, lifetime ? extPort : 0);
		r[54] = 0xff;
		r[55] = 0xff;	// suggested external address ::ffff:0.0.0.0 (no preference)
		if (udp)
			udp->sendTo(pcpServer(), r, sizeof r);
	}
	void sendPmpExt()
	{
		uint8_t r[2] = { 0, 0 };
		if (udp)
			udp->sendTo(pcpServer(), r, sizeof r);
	}
	void sendPmpMap(uint32_t lifetime)
	{
		uint8_t r[12] = {};
		r[1] = 1;	// map UDP
		put16(r + 4, cfg.internalPort);
		put16(r + 6, lifetime ? extPort : 0);
		put32(r + 8, lifetime);
		if (udp)
			udp->sendTo(pcpServer(), r, sizeof r);
	}
	void sendSsdp()
	{
		for (const char *st : IGD_DEVICES) {
			std::string m = std::string("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 2\r\nST: ") + st + "\r\n\r\n";
			if (udp)
				udp->sendTo(cfg.ssdpTo, m.data(), m.size());
		}
	}
	void beginSoap(const std::string &action, const std::string &args, uint64_t now)
	{
		http.begin(control.host, soapRequest(control, serviceType, action, args), now, HTTP_TIME_MS);
	}
	void beginAdd(uint64_t now)
	{
		upnpAddSent = true;
		beginSoap("AddPortMapping", addArgs(extPort, cfg.internalPort, cfg.local, lease), now);
		enter(PH_UPNP_ADD, now);
	}
	Record record() const
	{
		Record r;
		r.externalPort = extPort;
		r.client = cfg.local;
		r.controlUrl = control.str();
		r.serviceType = serviceType;
		return r;
	}

	// -------------------------------------------------- outcomes
	void mapped(Method m, uint16_t port, uint32_t lifetime, uint64_t now)
	{
		extPort = port;
		o->m_method = m;
		o->m_external = extIp;
		o->m_external.port = port;
		o->m_state = MAPPED;
		o->m_detail = m == PCP ? "PCP" : m == NATPMP ? "NAT-PMP" : "UPnP";
		renewing = false;
		phase = PH_HOLD;
		if (lifetime == 0) {
			renewAt = expireAt = 0;	// permanent
		} else {
			uint32_t l = std::min(lifetime, LEASE_SECONDS);
			renewAt = now + (uint64_t)std::max<uint32_t>(l / 2, 30) * 1000;
			expireAt = now + (uint64_t)l * 1000;
		}
	}
	void renewFailed(uint64_t now)
	{
		http.abort();
		renewing = false;
		phase = PH_HOLD;
		if (now >= expireAt) {
			o->fail("the router dropped the port mapping");
			return;
		}
		renewAt = now + 60000;	// try again in a minute, until the lease runs out
	}
	/// The router's own external address: true if it is public; otherwise the state says why.
	bool checkExternal(const Addr &ext)
	{
		AddrClass c = classify(ext);
		if (c == ADDR_GLOBAL)
			return true;
		if (c == ADDR_PRIVATE || c == ADDR_SHARED_CGNAT) {
			o->m_state = DOUBLE_NAT;
			o->m_detail = "the router's external address " + ext.ipStr() + " is not public (double NAT)";
		} else {
			o->fail("the router reports no public address");
		}
		phase = PH_NONE;
		return false;
	}
	void toNatPmp(uint64_t now)
	{
		if (renewing)
			return renewFailed(now);
		enter(PH_PMP_EXT, now);
	}
	void toUpnp(uint64_t now)
	{
		if (renewing)
			return renewFailed(now);
		enter(PH_SSDP, now);
	}

	// -------------------------------------------------- replies
	void onUdp(const Addr &from, const uint8_t *d, size_t n, uint64_t now)
	{
		if (phase == PH_PCP || phase == PH_PMP_EXT || phase == PH_PMP_MAP) {
			if (from != pcpServer())
				return;	// only the gateway's PCP/NAT-PMP port
			if (phase == PH_PCP) {
				PcpReply r;
				int k = pcpReply(d, n, nonce, cfg.internalPort, r);
				if (k == REPLY_OK) {
					extIp = r.external;	// (a renewal may report a new router address)
					if (!checkExternal(extIp)) {
						sendPcp(0);
						sendPcp(0);
						pcpRequested = false;
						return;
					}
					mapped(PCP, r.external.port, r.lifetime, now);
				} else if (k == REPLY_UNSUPPORTED || k == REPLY_ERROR) {
					toNatPmp(now);
				}
			} else if (phase == PH_PMP_EXT) {
				Addr ext;
				int k = natpmpExternal(d, n, ext);
				if (k == REPLY_OK) {
					extIp = ext;
					if (!checkExternal(extIp))
						return;
					extPort = cfg.internalPort;
					enter(PH_PMP_MAP, now);
				} else if (k == REPLY_ERROR) {
					toUpnp(now);
				}
			} else {
				uint16_t port = 0;
				uint32_t life = 0;
				int k = natpmpMap(d, n, cfg.internalPort, port, life);
				if (k == REPLY_OK)
					mapped(NATPMP, port, life, now);
				else if (k == REPLY_ERROR)
					toUpnp(now);
			}
			return;
		}
		if (phase == PH_SSDP) {
			if (!from.sameIp(cfg.gateway))
				return;	// only the router may answer
			std::string loc;
			HttpUrl u;
			if (!ssdpReply((const char *)d, n, loc) || !httpUrl(loc, cfg.gateway, u))
				return;
			location = u;
			http.begin(u.host, "GET " + u.path + " HTTP/1.1\r\nHost: " + u.host.str() + "\r\nConnection: close\r\n\r\n", now, HTTP_TIME_MS);
			enter(PH_DESC, now);
		}
	}

	void onHttp(int status, const std::string &body, uint64_t now)
	{
		if (phase == PH_DESC) {
			std::vector<XmlNode> nodes;
			std::string type, ctl, base;
			HttpUrl baseUrl = location;
			if (status != 200 || !xml(body.data(), body.size(), nodes) || !findWanService(nodes, type, ctl, base))
				return o->fail("the router's UPnP description has no usable WAN service");
			if (!base.empty() && !httpUrl(base, cfg.gateway, baseUrl))
				return o->fail("the router's UPnP URLBase is not on the router");
			if (!controlUrl(ctl, baseUrl, cfg.gateway, control))
				return o->fail("the router's UPnP control URL is not on the router");
			serviceType = type;
			beginSoap("GetExternalIPAddress", "", now);
			enter(PH_UPNP_EXT, now);
			return;
		}
		if (phase == PH_UPNP_EXT) {
			int err = 0;
			std::string ipText;
			Addr ext;
			if (soapReply(body, status, "GetExternalIPAddress", err, ipText) != 1 || !Addr::parse(ipText, ext) || ext.family != 4 || ext.port != 0)
				return o->fail("the router did not report its external address");
			extIp = ext;
			if (!checkExternal(extIp))
				return;
			extPort = cfg.internalPort;
			beginAdd(now);
			return;
		}
		if (phase == PH_UPNP_ADD) {
			int err = 0;
			std::string ip;
			int r = soapReply(body, status, "AddPortMapping", err, ip);
			if (r == 1) {
				mapped(UPNP, extPort, lease, now);
				return;
			}
			if (renewing)
				return renewFailed(now);
			if (r == 0) {
				upnpAddSent = false;	// refused: nothing was made
				if (o->m_permanent)
					removeRecord(cfg.recordFile, record());
				if (err == 725 && lease != 0) {
					o->m_state = ASK_PERMANENT;
					o->m_detail = "the router allows only permanent mappings";
					phase = PH_ASK;
					return;
				}
				if (err == 718 && conflicts < 2) {
					++conflicts;	// that external port is taken: try a random one
					uint8_t rnd[2];
					if (!Crypto::random(rnd, 2))
						return o->fail("random generator failed");
					extPort = (uint16_t)(1024 + ((rnd[0] << 8 | rnd[1]) % (65536 - 1024)));
					beginAdd(now);
					return;
				}
				return o->fail("the router refused the port mapping (UPnP error " + std::to_string(err) + ")");
			}
			return o->fail("the router's UPnP answer was malformed");
		}
	}

	void onHttpFailed(uint64_t now)
	{
		if (renewing)
			return renewFailed(now);
		o->fail(phase == PH_DESC ? "the router's UPnP description could not be read" : "the router's UPnP control did not answer");
	}

	// -------------------------------------------------- the loop
	void poll(uint64_t now)
	{
		if (o->m_state == MAPPED && phase == PH_HOLD) {
			if (renewAt != 0 && now >= renewAt) {
				renewing = true;
				if (o->m_method == PCP)
					enter(PH_PCP, now);
				else if (o->m_method == NATPMP)
					enter(PH_PMP_MAP, now);
				else
					beginAdd(now);
			}
		}
		if (phase == PH_NONE || phase == PH_HOLD || phase == PH_ASK)
			return;
		if (!renewing && o->m_state == WORKING && now >= deadline)
			return o->fail("time limit");
		// Replies.
		if (udp) {
			uint8_t buf[2048];
			Addr from;
			int n;
			for (int k = 0; k < 64 && (n = udp->recvFrom(from, buf, sizeof buf)) >= 0; ++k) {
				Phase before = phase;
				onUdp(from, buf, (size_t)n, now);
				if (phase != before)
					break;
			}
		}
		if (phase == PH_DESC || phase == PH_UPNP_EXT || phase == PH_UPNP_ADD) {
			int status = 0;
			std::string body;
			int r = http.step(now, status, body);
			if (r == HTTP_OK)
				onHttp(status, body, now);
			else if (r == HTTP_BAD)
				onHttpFailed(now);
			return;
		}
		// Requests and their retries.
		static const int UDP_TRIES[3] = { 0, 250, 750 };
		static const int UDP_GIVEUP = 1500;
		static const int SSDP_TRIES[3] = { 0, 700, 1400 };
		static const int SSDP_GIVEUP = 2500;
		bool ssdp = phase == PH_SSDP;
		const int *tries = ssdp ? SSDP_TRIES : UDP_TRIES;
		if (sends < 3 && now >= phaseStart + (uint64_t)tries[sends]) {
			++sends;
			if (phase == PH_PCP) {
				pcpRequested = true;
				sendPcp(LEASE_SECONDS);
			} else if (phase == PH_PMP_EXT) {
				sendPmpExt();
			} else if (phase == PH_PMP_MAP) {
				pmpRequested = true;
				sendPmpMap(LEASE_SECONDS);
			} else if (ssdp) {
				sendSsdp();
			}
		}
		if (now >= phaseStart + (uint64_t)(ssdp ? SSDP_GIVEUP : UDP_GIVEUP)) {
			if (phase == PH_PCP)
				toNatPmp(now);
			else if (phase == PH_PMP_EXT || phase == PH_PMP_MAP)
				toUpnp(now);
			else
				o->fail("the router does not support PCP, NAT-PMP or UPnP");
		}
	}

	/// Best-effort removal of anything we may have made on the router.
	void cleanup()
	{
		http.abort();
		if (pcpRequested) {
			sendPcp(0);
			sendPcp(0);
		}
		if (pmpRequested) {
			sendPmpMap(0);
			sendPmpMap(0);
		}
		if (upnpAddSent && !serviceType.empty()) {
			int err = 0;
			int r = blockingSoap(control, serviceType, "DeletePortMapping", deleteArgs(extPort), 1000, err);
			if ((r == 1 || (r == 0 && err == 714)) && o->m_permanent)
				removeRecord(cfg.recordFile, record());
		}
		pcpRequested = pmpRequested = upnpAddSent = false;
	}
};

PortMapper::PortMapper(const Config &cfg) : m(new Impl(this, cfg)) {}

PortMapper::~PortMapper() { close(); }

void PortMapper::fail(const std::string &why)
{
	m_state = FAILED;
	m_detail = why;
	if (m) {
		m->phase = Impl::PH_NONE;
		m->http.abort();
	}
}

void PortMapper::start(uint64_t now)
{
	if (m_state != IDLE)
		return;
	Impl &i = *m;
	m_state = WORKING;
	m_method = NONE;
	m_external = Addr();
	m_permanent = false;
	m_detail = "working";
	i.renewing = false;
	i.lease = LEASE_SECONDS;
	i.conflicts = 0;
	if (!i.cfg.gateway.valid() && !defaultGatewayV4(i.cfg.gateway))
		return fail("no default gateway");
	if (!i.cfg.local.valid() && !primaryLocalV4(i.cfg.local))
		return fail("no local IPv4 address");
	i.cfg.gateway.port = 0;
	i.cfg.local.port = 0;
	if (i.cfg.gateway.family != 4 || i.cfg.local.family != 4 || i.cfg.internalPort == 0)
		return fail("bad configuration");
	if (!i.udp)
		i.udp = openUdp(i.cfg.local);
	if (!i.udp)
		return fail("can't open a socket");
	if (!Crypto::random(i.nonce, sizeof i.nonce))
		return fail("random generator failed");
	i.extPort = i.cfg.internalPort;
	i.deadline = now + (uint64_t)std::max(i.cfg.timeLimitMs, 0);
	i.enter(Impl::PH_PCP, now);
	i.poll(now);
}

void PortMapper::poll(uint64_t now)
{
	if (m_state == WORKING || m_state == MAPPED)
		m->poll(now);
}

void PortMapper::allowPermanent(uint64_t now)
{
	if (m_state != ASK_PERMANENT)
		return;
	Impl &i = *m;
	i.lease = 0;
	m_permanent = true;
	// Recorded before it is made, so a crash can't leave it behind unrecorded.
	if (!addRecord(i.cfg.recordFile, i.record()))
		return fail("can't record the permanent mapping");
	m_state = WORKING;
	m_detail = "working";
	i.deadline = now + 5000;
	i.beginAdd(now);
}

void PortMapper::close()
{
	if (!m)
		return;
	m->cleanup();
	m->udp.reset();
	m->phase = Impl::PH_NONE;
	m->renewing = false;
	m_state = IDLE;
	m_method = NONE;
	m_external = Addr();
	m_permanent = false;
}

int PortMapper::deleteRecorded(const std::string &recordFile, const Addr &gatewayIn, int timeLimitMs)
{
	std::vector<std::string> lines;
	if (recordFile.empty() || !readRecordFile(recordFile, lines))
		return 0;
	Addr gw = gatewayIn;
	if (!gw.valid() && !defaultGatewayV4(gw))
		gw = Addr();
	uint64_t end = nowMs() + (uint64_t)std::max(timeLimitMs, 0);
	std::vector<std::string> keep;
	int deleted = 0;
	for (const std::string &l : lines) {
		Record r;
		if (!recordLine(l, r))
			continue;	// malformed: can't be used, dropped
		HttpUrl u;
		if (!gw.valid() || !httpUrl(r.controlUrl, gw, u)) {
			keep.push_back(l);	// another router's mapping: kept for when we are there again
			continue;
		}
		int left = (int)((int64_t)end - (int64_t)nowMs());
		int err = 0;
		int res = blockingSoap(u, r.serviceType, "DeletePortMapping", deleteArgs(r.externalPort), std::min(left, 1500), err);
		if (res == 1 || (res == 0 && err == 714)) {
			++deleted;	// deleted (or already gone)
			continue;
		}
		keep.push_back(l);
	}
	if (keep != lines)
		writeRecordFile(recordFile, keep);
	return deleted;
}

} // namespace P2P

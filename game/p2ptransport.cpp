/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2ptransport.cpp: encrypted, authenticated, reliable connections over UDP (p2ptransport.h).
**
**	Wire format (all integers little-endian; bytes 1..3 of every packet are zero; the type
**	byte always has its top bit set, so it can never look like STUN, whose first two bits are
**	zero):
**
**	  0x81 handshake init (joiner -> host), 93 bytes
**	       type, 0,0,0, sender index (4), token (4), Noise message 1 (49), mac1 (16), mac2 (16)
**	  0x82 handshake response (host -> joiner), 77 bytes
**	       type, 0,0,0, sender index (4), receiver index (4), Noise message 2 (49), mac1 (16)
**	  0x83 cookie reply (host -> joiner, only under load), 52 bytes
**	       type, 0,0,0, receiver index (4), nonce (12), ChaCha20-Poly1305(cookie) (16 + 16)
**	  0x84 punch (host -> joiner), 32 bytes
**	       type, 0,0,0, token (4), random (8), MAC (16)
**	  0x85 data, 16-byte header + ChaCha20-Poly1305 ciphertext (+16 tag), at most 1200 in all
**	       type, 0,0,0, receiver index (4), counter (8)
**
**	The Noise payloads are one version byte. Keys from the PSK (keyed BLAKE2b-256 of a label
**	and the PSK): mac1 key "mac1----", cookie key "cookie--", punch key "punch---"; the token is
**	the first 4 bytes of "token---" and only tells the host which expect() entry a packet is
**	for (it reveals nothing about the PSK). mac1 = BLAKE2b-128(mac1 key, packet up to mac1);
**	mac2 = BLAKE2b-128(cookie, packet up to mac2); cookie = BLAKE2b-128(secret rotated every
**	2 minutes, sender's address and port); the cookie reply uses the cookie key with the
**	init's mac1 as associated data (WireGuard's design). The data nonce is 4 zero bytes and
**	the 64-bit counter; the associated data is the 16-byte header.
**
**	Inside a data packet (plaintext):
**	  flags (1: 1 reliable, 2 close notice, 4 please answer), cumulative ack (4: the first
**	  sequence number not received), selective ack bitmap (8: bit i = cumulative ack + 1 + i
**	  received), then, when reliable: sequence (4), fragment index (1), fragment count (1),
**	  data (every fragment but the last exactly FRAG_PAYLOAD bytes).
**
**	Session confirmation (WireGuard's rule): the host keeps a handshake "half open" until the
**	joiner's first authenticated data packet arrives, so a replayed message 1 can't take the
**	place of the real joiner. The joiner sends small "please answer" packets until the host
**	answers; both sides report CONNECTED on the first authenticated packet from the other.
*/
#include "p2ptransport.h"
#include "p2pcrypto.h"

#include <algorithm>
#include <cstring>
#include <chrono>
#include <deque>
#include <map>
#include <new>
#include <unordered_map>

namespace P2P {

/// Test hooks (not in the header on purpose: the game never sets them). The tests declare
/// them themselves.
namespace TransportTest {
uint64_t (*clock)() = nullptr;						///< replaces nowMs()
bool (*candidateFilter)(const Addr &) = nullptr;	///< replaces acceptableRemote()
}

namespace {

// ---------------------------------------------------------------- constants
const uint8_t T_INIT = 0x81, T_RESP = 0x82, T_COOKIE = 0x83, T_PUNCH = 0x84, T_DATA = 0x85;
const uint8_t VERSION = 1;
const size_t NOISE1 = NoiseKK::MESSAGE1_OVERHEAD + 1, NOISE2 = NoiseKK::MESSAGE2_OVERHEAD + 1;
const size_t INIT_MAC1 = 12 + NOISE1, INIT_MAC2 = INIT_MAC1 + 16, INIT_LEN = INIT_MAC2 + 16;
const size_t RESP_MAC1 = 12 + NOISE2, RESP_LEN = RESP_MAC1 + 16;
const size_t COOKIE_LEN = 4 + 4 + 12 + 32;
const size_t PUNCH_LEN = 32;
const size_t DATA_HDR = 16, TAG = 16;
const size_t INNER_HDR = 13, REL_HDR = 6;
const size_t MAX_PACKET = Transport::MAX_PACKET;
const size_t MAX_PLAIN = MAX_PACKET - DATA_HDR - TAG;
const size_t FRAG_PAYLOAD = MAX_PLAIN - INNER_HDR - REL_HDR;
const size_t MAX_FRAGS = (Transport::MAX_MESSAGE + FRAG_PAYLOAD - 1) / FRAG_PAYLOAD;
static_assert(INIT_LEN == 93 && RESP_LEN == 77 && RESP_LEN <= INIT_LEN && COOKIE_LEN <= INIT_LEN, "sizes");
static_assert(MAX_FRAGS <= 255, "fragment count is one byte");

const uint8_t F_REL = 1, F_CLOSE = 2, F_ANSWER = 4;

const uint64_t PUNCH_INTERVAL = 200, TRY_TIME = 10000, SILENT_TIME = 3000;
const uint64_t HELD_TRY_TIME = 4000;	// a held attempt (connect holdMs), after the hold
const uint64_t KEEPALIVE = 5000, IDLE_TIMEOUT = 30000, HALF_OPEN_LIFE = 10000;
const uint64_t COOKIE_ROTATE = 120000, COOKIE_VALID = 110000;
const uint64_t OVERLOAD_TIME = 10000, MAX_AGE = 24ull * 3600 * 1000;
const uint64_t COUNTER_LIMIT = 1ull << 60;
const uint32_t RTO_MIN = 50, RTO_MAX = 1000, RTO_INIT = 300;
const uint32_t WINDOW = 256;
const size_t MAX_UNACKED = 1 << 20;
const uint64_t REPLAY_BITS = 2048;
const int LOAD_THRESHOLD = 32, RATE_PER_IP = 20;
const size_t MAX_SESSIONS = 128, MAX_CANDIDATES = 4, MAX_PRFLX = 2, MAX_HALF_PER_EXPECT = 4;
const size_t MAX_RATE_ENTRIES = 1024;
const int READ_BUDGET = 1024;
const uint8_t STUN_COOKIE[4] = { 0x21, 0x12, 0xA4, 0x42 };

uint64_t now() { return TransportTest::clock ? TransportTest::clock() : nowMs(); }
bool okRemote(const Addr &a) { return TransportTest::candidateFilter ? TransportTest::candidateFilter(a) : acceptableRemote(a); }

void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
void put64(uint8_t *p, uint64_t v) { for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
uint32_t get32(const uint8_t *p) { uint32_t v = 0; for (int i = 3; i >= 0; --i) v = (v << 8) | p[i]; return v; }
uint64_t get64(const uint8_t *p) { uint64_t v = 0; for (int i = 7; i >= 0; --i) v = (v << 8) | p[i]; return v; }
/// Serial-number comparison of 32-bit sequence numbers.
int32_t sdiff(uint32_t a, uint32_t b) { return (int32_t)(a - b); }

void derive(const char *label, const uint8_t psk[32], uint8_t out[32]) {
	uint8_t buf[40];
	memcpy(buf, label, 8);
	memcpy(buf + 8, psk, 32);
	Crypto::blake2bN(buf, sizeof(buf), out, 32);
	Crypto::wipe(buf, sizeof(buf));
}

/// The keys derived from one PSK.
struct PskKeys {
	uint8_t mac1[32], cookie[32], punch[32];
	uint32_t token = 0;
	void make(const uint8_t psk[32]) {
		derive("mac1----", psk, mac1);
		derive("cookie--", psk, cookie);
		derive("punch---", psk, punch);
		uint8_t t[32];
		derive("token---", psk, t);
		token = get32(t);
		Crypto::wipe(t, sizeof(t));
	}
	~PskKeys() { Crypto::wipe(mac1, 32); Crypto::wipe(cookie, 32); Crypto::wipe(punch, 32); }
};

/// BLAKE2b-128 keyed with a 32-byte key (or the 16-byte cookie, keyLen 16).
void mac16(const uint8_t *key, const uint8_t *data, size_t n, uint8_t out[16], size_t keyLen = 32) {
	Crypto::blake2bN(data, n, out, 16, key, keyLen);
}
bool macOk(const uint8_t *key, const uint8_t *data, size_t n, const uint8_t *mac, size_t keyLen = 32) {
	uint8_t m[16];
	mac16(key, data, n, m, keyLen);
	return Crypto::equal(m, mac, 16);
}

/// The 2048-packet sliding replay window (WireGuard's method).
struct Replay {
	bool any = false;
	uint64_t greatest = 0;
	uint64_t bits[REPLAY_BITS / 64] = {};
	bool fresh(uint64_t c) const {
		if (c >= COUNTER_LIMIT) return false;
		if (!any || c > greatest) return true;
		if (greatest - c >= REPLAY_BITS) return false;
		return !(bits[(c % REPLAY_BITS) / 64] >> (c % 64) & 1);
	}
	void accept(uint64_t c) {
		if (!any) {
			memset(bits, 0, sizeof(bits));
			any = true;
			greatest = c;
		} else if (c > greatest) {
			uint64_t gap = c - greatest;
			if (gap >= REPLAY_BITS) memset(bits, 0, sizeof(bits));
			else for (uint64_t x = greatest + 1; x <= c; ++x) bits[(x % REPLAY_BITS) / 64] &= ~(1ull << (x % 64));
			greatest = c;
		}
		bits[(c % REPLAY_BITS) / 64] |= 1ull << (c % 64);
	}
};

struct Cand {
	Addr addr;
	bool prflx = false;
	uint64_t start = 0, lastHeard = 0, lastSent = 0;
	uint8_t cookie[16] = {};
	uint64_t cookieTime = 0;
	bool haveCookie = false;
	/// Still worth sending to: within 10 s of its start, and not silent for 3 s.
	bool active(uint64_t t) const {
		if (t - start >= TRY_TIME) return false;
		uint64_t ref = std::max(start, lastHeard);
		return t - ref < SILENT_TIME;
	}
};

struct OutPkt {
	uint32_t seq = 0;
	uint8_t fi = 0, fc = 0;
	std::vector<uint8_t> data;
	uint64_t sentAt = 0;
	uint32_t tries = 0;
	bool acked = false;
};

struct InSlot {
	bool have = false;
	uint8_t fi = 0, fc = 0;
	std::vector<uint8_t> data;
};

struct HalfOpen {
	uint8_t hash[32];
	uint8_t resp[RESP_LEN];
	Addr addrs[4];
	int nAddrs = 0;
	uint32_t localIdx = 0, remoteIdx = 0;
	uint8_t sendKey[32], recvKey[32];
	Replay replay;
	uint64_t created = 0;
	~HalfOpen() { Crypto::wipe(sendKey, 32); Crypto::wipe(recvKey, 32); }
};

struct Expect {
	int id = 0;
	uint8_t peerStatic[32], psk[32];
	PskKeys keys;
	uint64_t start = 0, expire = 0;
	std::vector<Cand> cands;
	std::vector<std::unique_ptr<HalfOpen>> half;
	~Expect() { Crypto::wipe(psk, 32); }
};

struct Attempt {
	int id = 0;
	PskKeys keys;
	std::unique_ptr<NoiseKK> noise;
	uint8_t msg[INIT_LEN];
	uint32_t localIdx = 0;
	uint64_t start = 0, deadline = 0;
	std::vector<Cand> cands;
	size_t given = 0;	///< candidates from the caller (the rest are learned from punches)
	bool holding = false;	///< no handshake messages before holdUntil (or the host's first punch)
	uint64_t holdUntil = 0;
	~Attempt() { Crypto::wipe(msg, sizeof(msg)); }
};

struct Session {
	int id = 0;
	bool initiator = false;
	Addr addr;
	uint32_t localIdx = 0, remoteIdx = 0;
	uint8_t sendKey[32], recvKey[32];
	uint64_t sendCounter = 0;
	Replay replay;
	uint64_t created = 0, lastRecv = 0, lastSent = 0, lastAnswerReq = 0, deadline = 0;
	bool connected = false, answerNow = false, ackPending = false;
	Transport::Reason dead = Transport::REASON_NONE;
	bool notifyPeer = false;
	// sending
	uint32_t sndUna = 0, sndNxt = 0, sndEnd = 0;
	std::deque<OutPkt> out;
	size_t unacked = 0;
	uint64_t blockedSince = 0;
	double srtt = 0, rttvar = 0;
	bool haveRtt = false;
	uint32_t rto = RTO_INIT;
	// receiving
	uint32_t rcvNxt = 0, rcvCum = 0;
	InSlot in[WINDOW];
	Transport::Stats stats;
	~Session() { Crypto::wipe(sendKey, 32); Crypto::wipe(recvKey, 32); }
};

struct IpKey {
	uint8_t b[17];
	bool operator<(const IpKey &o) const { return memcmp(b, o.b, sizeof(b)) < 0; }
};
IpKey ipKey(const Addr &a) {
	IpKey k;
	k.b[0] = a.family;
	memcpy(k.b + 1, a.ip, 16);
	return k;
}
struct Bucket { double tokens = RATE_PER_IP; uint64_t last = 0; };

enum RefKind { REF_ATTEMPT, REF_HALF, REF_SESSION };
struct Ref { RefKind kind; int id; };

} // namespace

// ---------------------------------------------------------------- the implementation
struct Transport::Impl {
	Transport *self;
	UdpSocket *v4, *v6;
	uint8_t staticSecret[32];
	std::string prologue;
	int nextId = 1;
	std::map<int, std::unique_ptr<Session>> sessions;
	std::map<int, std::unique_ptr<Expect>> expects;
	std::map<int, std::unique_ptr<Attempt>> attempts;
	std::unordered_map<uint32_t, Ref> indexes;
	std::deque<Event> events;
	uint8_t cookieSecret[32], prevCookieSecret[32];
	uint64_t cookieSecretTime = 0;
	bool haveCookieSecret = false, havePrevSecret = false;
	uint64_t initTimes[LOAD_THRESHOLD + 1] = {};
	int initPos = 0;
	std::map<IpKey, Bucket> buckets;
	uint8_t rx[2048];

	~Impl() {
		Crypto::wipe(staticSecret, 32);
		Crypto::wipe(cookieSecret, 32);
		Crypto::wipe(prevCookieSecret, 32);
		Crypto::wipe(rx, sizeof(rx));
	}

	// ---- helpers
	UdpSocket *sockFor(const Addr &a) const { return a.family == 4 ? v4 : a.family == 6 ? v6 : nullptr; }
	bool sendRaw(const Addr &to, const uint8_t *p, size_t n) {
		UdpSocket *s = sockFor(to);
		const bool ok = s && s->sendTo(to, p, n);
		static const bool tr = getenv("PORT_TRANSPORT_TRACE") != nullptr;	// (tests: every packet but data)
		if (tr && n && p[0] != T_DATA) fprintf(stderr, "[udp] %llu send %02x to %s ok=%d\n", (unsigned long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count() % 1000000, p[0], to.str().c_str(), ok);
		return ok;
	}
	size_t pending() const {
		size_t n = expects.size() + attempts.size();
		for (auto &e : expects) n += e.second->half.size();
		return n;
	}
	bool newIndex(uint32_t &idx) {
		for (int i = 0; i < 16; ++i) {
			if (!Crypto::random(&idx, sizeof(idx))) return false;
			if (idx && !indexes.count(idx)) return true;
		}
		return false;
	}
	void pushClosed(int id, Reason r) {
		Event e;
		e.type = Event::CLOSED;
		e.id = id;
		e.reason = r;
		events.push_back(std::move(e));
	}
	void addCands(std::vector<Cand> &cands, const std::vector<Addr> &list, uint64_t t, size_t limit) {
		for (const Addr &a : list) {
			if (!a.valid() || !okRemote(a) || !sockFor(a)) continue;
			bool dup = false;
			for (Cand &c : cands) if (c.addr == a) {
				dup = true;
				c.start = t; c.lastHeard = 0; c.lastSent = 0;	// restart it
			}
			if (dup) continue;
			size_t given = 0;
			for (Cand &c : cands) given += !c.prflx;
			if (given >= limit) continue;
			Cand c;
			c.addr = a;
			c.start = t;
			cands.push_back(c);
		}
	}

	// ---- cookies
	void rotateCookie(uint64_t t) {
		if (haveCookieSecret && t - cookieSecretTime < COOKIE_ROTATE) return;
		if (haveCookieSecret) {
			memcpy(prevCookieSecret, cookieSecret, 32);
			havePrevSecret = true;
		}
		if (!Crypto::random(cookieSecret, 32)) return;
		haveCookieSecret = true;
		cookieSecretTime = t;
	}
	void cookieFor(const uint8_t secret[32], const Addr &a, uint8_t out[16]) {
		uint8_t b[19];
		b[0] = a.family;
		memcpy(b + 1, a.ip, 16);
		b[17] = (uint8_t)a.port;
		b[18] = (uint8_t)(a.port >> 8);
		Crypto::blake2bN(b, sizeof(b), out, 16, secret, 32);
	}
	bool underLoad(uint64_t t) const {
		// the oldest of the last 33 handshake messages arrived within the last second
		uint64_t oldest = initTimes[initPos];
		return oldest && t - oldest < 1000;
	}
	bool rateOk(const Addr &a, uint64_t t) {
		IpKey k = ipKey(a);
		auto it = buckets.find(k);
		if (it == buckets.end()) {
			if (buckets.size() >= MAX_RATE_ENTRIES) {
				for (auto i = buckets.begin(); i != buckets.end();) {
					if (t - i->second.last > 2000) i = buckets.erase(i);
					else ++i;
				}
				if (buckets.size() >= MAX_RATE_ENTRIES) return false;
			}
			it = buckets.emplace(k, Bucket()).first;
			it->second.last = t;
		}
		Bucket &b = it->second;
		b.tokens = std::min<double>(RATE_PER_IP, b.tokens + (double)(t - b.last) * RATE_PER_IP / 1000.0);
		b.last = t;
		if (b.tokens < 1) return false;
		b.tokens -= 1;
		return true;
	}

	// ---- datagrams
	void receiveAll() {
		UdpSocket *socks[2] = { v4, v6 };
		for (UdpSocket *s : socks) {
			if (!s) continue;
			for (int i = 0; i < READ_BUDGET; ++i) {
				Addr from;
				int n = s->recvFrom(from, rx, sizeof(rx));
				if (n < 0) break;
				handle(from, rx, (size_t)n);
			}
		}
	}

	void handle(const Addr &from, const uint8_t *p, size_t n) {
		if (n > MAX_PACKET || n < 4 || !from.valid()) return;
		if ((p[0] & 0xC0) == 0) {
			if (n >= 20 && memcmp(p + 4, STUN_COOKIE, 4) == 0 && self->onStun) self->onStun(from, p, n);
			return;
		}
		static const bool unreachable = getenv("PORT_TEST_UNREACHABLE") != nullptr;	// (tests: no player can reach this copy)
		if (unreachable) return;
		if (p[1] || p[2] || p[3]) return;
		uint64_t t = now();
		{ static const bool tr = getenv("PORT_TRANSPORT_TRACE") != nullptr; if (tr && p[0] != T_DATA) fprintf(stderr, "[udp] %llu recv %02x from %s n=%zu\n", (unsigned long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count() % 1000000, p[0], from.str().c_str(), n); }
		switch (p[0]) {
		case T_INIT: if (n == INIT_LEN) onInit(from, p, t); break;
		case T_RESP: if (n == RESP_LEN) onResp(from, p, t); break;
		case T_COOKIE: if (n == COOKIE_LEN) onCookie(from, p, t); break;
		case T_PUNCH: if (n == PUNCH_LEN) onPunch(from, p, t); break;
		case T_DATA: if (n >= DATA_HDR + INNER_HDR + TAG) onData(from, p, n, t); break;
		default: break;
		}
	}

	// host: handshake message 1
	void onInit(const Addr &from, const uint8_t *p, uint64_t t) {
		initTimes[initPos] = t ? t : 1;
		initPos = (initPos + 1) % (LOAD_THRESHOLD + 1);
		uint32_t token = get32(p + 8);
		Expect *e = nullptr;
		for (auto &it : expects) {
			Expect *x = it.second.get();
			if (x->keys.token == token && macOk(x->keys.mac1, p, INIT_MAC1, p + INIT_MAC1)) { e = x; break; }
		}
		if (!e) return;		// no valid mac1: no reply, no state
		for (Cand &c : e->cands) if (c.addr == from) c.lastHeard = t;
		if (!okRemote(from)) return;
		rotateCookie(t);
		if (underLoad(t)) {
			uint8_t ck[16];
			bool ok = false;
			cookieFor(cookieSecret, from, ck);
			ok = macOk(ck, p, INIT_MAC2, p + INIT_MAC2, 16);
			if (!ok && havePrevSecret) {
				cookieFor(prevCookieSecret, from, ck);
				ok = macOk(ck, p, INIT_MAC2, p + INIT_MAC2, 16);
				if (ok) cookieFor(cookieSecret, from, ck);
			}
			if (!ok) {
				if (!rateOk(from, t)) return;
				cookieFor(cookieSecret, from, ck);
				uint8_t r[COOKIE_LEN] = { T_COOKIE, 0, 0, 0 };
				memcpy(r + 4, p + 4, 4);
				if (!Crypto::random(r + 8, 12)) return;
				Crypto::aeadSeal(e->keys.cookie, r + 8, p + INIT_MAC1, 16, ck, 16, r + 20);
				sendRaw(from, r, sizeof(r));
				return;
			}
		}
		// the same message 1 again: the same response, no new state
		uint8_t h[32];
		Crypto::blake2bN(p, INIT_MAC1, h, 32);
		for (auto &ho : e->half) {
			if (!Crypto::equal(ho->hash, h, 32)) continue;
			bool known = false;
			for (int i = 0; i < ho->nAddrs; ++i) known |= ho->addrs[i] == from;
			if (!known) {
				if (ho->nAddrs >= 4) return;
				ho->addrs[ho->nAddrs++] = from;
			}
			sendRaw(from, ho->resp, RESP_LEN);
			return;
		}
		if (!rateOk(from, t)) return;
		if (pending() >= (size_t)MAX_PENDING_HANDSHAKES && e->half.size() < MAX_HALF_PER_EXPECT) return;
		NoiseKK noise(false, staticSecret, e->peerStatic, e->psk, prologue.data(), prologue.size());
		Bytes payload, msg2;
		if (!noise.readMessage(p + 12, NOISE1, payload)) return;
		if (payload.size() != 1 || payload[0] != VERSION) return;
		const uint8_t v = VERSION;
		if (!noise.writeMessage(&v, 1, msg2) || msg2.size() != NOISE2 || !noise.complete()) return;
		auto ho = std::make_unique<HalfOpen>();
		if (!newIndex(ho->localIdx)) return;
		memcpy(ho->hash, h, 32);
		ho->remoteIdx = get32(p + 4);
		ho->addrs[0] = from;
		ho->nAddrs = 1;
		ho->created = t;
		noise.split(ho->sendKey, ho->recvKey);
		uint8_t *r = ho->resp;
		r[0] = T_RESP; r[1] = r[2] = r[3] = 0;
		put32(r + 4, ho->localIdx);
		memcpy(r + 8, p + 4, 4);
		memcpy(r + 12, msg2.data(), NOISE2);
		mac16(e->keys.mac1, r, RESP_MAC1, r + RESP_MAC1);
		if (e->half.size() >= MAX_HALF_PER_EXPECT) {	// replace the oldest
			indexes.erase(e->half.front()->localIdx);
			e->half.erase(e->half.begin());
		}
		indexes[ho->localIdx] = Ref{ REF_HALF, e->id };
		sendRaw(from, r, RESP_LEN);
		e->half.push_back(std::move(ho));
	}

	Attempt *attemptFor(const Addr &from, uint32_t idx) {
		auto it = indexes.find(idx);
		if (it == indexes.end() || it->second.kind != REF_ATTEMPT) return nullptr;
		auto a = attempts.find(it->second.id);
		if (a == attempts.end()) return nullptr;
		for (Cand &c : a->second->cands) if (c.addr.sameIp(from) && c.addr.family == from.family) return a->second.get();
		return nullptr;
	}

	// joiner: handshake response
	void onResp(const Addr &from, const uint8_t *p, uint64_t t) {
		Attempt *a = attemptFor(from, get32(p + 8));
		if (!a || !okRemote(from)) return;
		if (!macOk(a->keys.mac1, p, RESP_MAC1, p + RESP_MAC1)) return;
		Bytes payload;
		if (!a->noise->readMessage(p + 12, NOISE2, payload) || !a->noise->complete() || payload.size() != 1 || payload[0] != VERSION) {
			// it had a valid mac1 (only the PSK's holders), but the handshake state is spent
			failAttempt(a->id, REASON_CONNECT_FAILED);
			return;
		}
		if (sessions.size() >= MAX_SESSIONS) { failAttempt(a->id, REASON_CONNECT_FAILED); return; }
		auto s = std::make_unique<Session>();
		s->id = a->id;
		s->initiator = true;
		s->addr = from;
		s->localIdx = a->localIdx;
		s->remoteIdx = get32(p + 4);
		a->noise->split(s->sendKey, s->recvKey);
		s->created = s->lastRecv = t;
		s->deadline = a->deadline;
		int id = a->id;
		attempts.erase(id);
		indexes[s->localIdx] = Ref{ REF_SESSION, id };
		Session *sp = s.get();
		sessions[id] = std::move(s);
		sendPacket(*sp, F_ANSWER, nullptr, t);
		sp->lastAnswerReq = t;
	}

	// joiner: cookie reply
	void onCookie(const Addr &from, const uint8_t *p, uint64_t t) {
		Attempt *a = attemptFor(from, get32(p + 4));
		if (!a) return;
		uint8_t ck[16];
		if (!Crypto::aeadOpen(a->keys.cookie, p + 8, a->msg + INIT_MAC1, 16, p + 20, 32, ck)) return;
		for (Cand &c : a->cands) if (c.addr == from) {
			memcpy(c.cookie, ck, 16);
			c.haveCookie = true;
			c.cookieTime = t;
			c.lastHeard = t;
		}
		Crypto::wipe(ck, 16);
	}

	// joiner: punch from the host (learns the host's address as its router maps it to us)
	void onPunch(const Addr &from, const uint8_t *p, uint64_t t) {
		uint32_t token = get32(p + 4);
		for (auto &it : attempts) {
			Attempt *a = it.second.get();
			if (a->keys.token != token || !macOk(a->keys.punch, p, 16, p + 16)) continue;
			if (a->holding) a->holdUntil = t;	// (the host has sent first: our handshake may go now)
			bool sameIp = false, exact = false;
			size_t prflx = 0;
			for (Cand &c : a->cands) {
				if (c.addr.family == from.family && c.addr.sameIp(from)) sameIp = true;
				if (c.addr == from) { exact = true; c.lastHeard = t; }
				prflx += c.prflx;
			}
			if (exact || !sameIp || prflx >= MAX_PRFLX || !okRemote(from)) return;
			Cand c;
			c.addr = from;
			c.prflx = true;
			c.start = t;
			c.lastHeard = t;
			a->cands.push_back(c);
			return;
		}
	}

	void onData(const Addr &from, const uint8_t *p, size_t n, uint64_t t) {
		auto it = indexes.find(get32(p + 4));
		if (it == indexes.end()) return;
		uint64_t counter = get64(p + 8);
		uint8_t nonce[12] = {};
		put64(nonce + 4, counter);
		uint8_t plain[MAX_PLAIN];
		size_t pn = n - DATA_HDR - TAG;
		if (it->second.kind == REF_SESSION) {
			auto si = sessions.find(it->second.id);
			if (si == sessions.end()) return;
			Session &s = *si->second;
			if (s.dead) return;
			bool moved = from != s.addr;
			if (moved && s.initiator) return;	// only the joiner may change address
			if (!s.replay.fresh(counter)) return;
			if (!Crypto::aeadOpen(s.recvKey, nonce, p, DATA_HDR, p + DATA_HDR, n - DATA_HDR, plain)) return;
			bool newest = !s.replay.any || counter > s.replay.greatest;
			s.replay.accept(counter);
			if (moved) {
				if (!newest || !okRemote(from) || !sockFor(from)) { Crypto::wipe(plain, pn); return; }
				s.addr = from;	// roaming, after an authenticated packet from the new address
			}
			s.stats.bytesReceived += n;
			if (!s.connected) {
				s.connected = true;
				Event e;
				e.type = Event::CONNECTED;
				e.id = s.id;
				e.addr = s.addr;
				events.push_back(std::move(e));
			}
			inner(s, plain, pn, t);
			Crypto::wipe(plain, pn);
			return;
		}
		if (it->second.kind != REF_HALF) return;
		auto ei = expects.find(it->second.id);
		if (ei == expects.end()) return;
		Expect &e = *ei->second;
		HalfOpen *ho = nullptr;
		for (auto &h : e.half) if (h->localIdx == it->first) ho = h.get();
		if (!ho || !ho->replay.fresh(counter)) return;
		if (!okRemote(from) || !sockFor(from)) return;
		if (!Crypto::aeadOpen(ho->recvKey, nonce, p, DATA_HDR, p + DATA_HDR, n - DATA_HDR, plain)) return;
		if (sessions.size() >= MAX_SESSIONS) { Crypto::wipe(plain, pn); return; }
		// the joiner proved its keys: the connection is open
		auto s = std::make_unique<Session>();
		s->id = e.id;
		s->initiator = false;
		s->addr = from;
		s->localIdx = ho->localIdx;
		s->remoteIdx = ho->remoteIdx;
		memcpy(s->sendKey, ho->sendKey, 32);
		memcpy(s->recvKey, ho->recvKey, 32);
		s->replay = ho->replay;
		s->replay.accept(counter);
		s->created = s->lastRecv = t;
		s->connected = true;
		s->stats.bytesReceived += n;
		for (auto &h : e.half) indexes.erase(h->localIdx);
		int id = e.id;
		expects.erase(ei);
		indexes[s->localIdx] = Ref{ REF_SESSION, id };
		Session *sp = s.get();
		sessions[id] = std::move(s);
		Event ev;
		ev.type = Event::CONNECTED;
		ev.id = id;
		ev.addr = from;
		events.push_back(std::move(ev));
		inner(*sp, plain, pn, t);
		Crypto::wipe(plain, pn);
	}

	// ---- reliability
	void kill(Session &s, Reason r, bool notify) {
		if (s.dead) return;
		s.dead = r;
		s.notifyPeer = notify;
	}

	void inner(Session &s, const uint8_t *q, size_t n, uint64_t t) {
		s.lastRecv = t;
		if (n < INNER_HDR) { kill(s, REASON_PROTOCOL, true); return; }
		uint8_t flags = q[0];
		if (flags & ~(F_REL | F_CLOSE | F_ANSWER)) { kill(s, REASON_PROTOCOL, true); return; }
		if (flags & F_CLOSE) { kill(s, REASON_CLOSED_BY_PEER, false); return; }
		if (!onAck(s, get32(q + 1), get64(q + 5), t)) { kill(s, REASON_PROTOCOL, true); return; }
		if (flags & F_ANSWER) s.answerNow = true;
		if (flags & F_REL) {
			if (n < INNER_HDR + REL_HDR + 1) { kill(s, REASON_PROTOCOL, true); return; }
			if (!onReliable(s, get32(q + 13), q[17], q[18], q + 19, n - 19)) kill(s, REASON_PROTOCOL, true);
		} else if (n != INNER_HDR) kill(s, REASON_PROTOCOL, true);
	}

	void markAcked(Session &s, OutPkt &o, uint64_t t, uint64_t &sample, bool &haveSample) {
		if (o.acked) return;
		o.acked = true;
		s.unacked -= o.data.size();
		if (o.tries == 1) { sample = t - o.sentAt; haveSample = true; }	// Karn's rule
		std::vector<uint8_t>().swap(o.data);
	}

	bool onAck(Session &s, uint32_t cum, uint64_t bits, uint64_t t) {
		if (sdiff(cum, s.sndNxt) > 0) return false;		// acknowledges what was never sent
		uint64_t sample = 0;
		bool haveSample = false;
		for (OutPkt &o : s.out) {
			if (sdiff(o.seq, s.sndNxt) >= 0) break;
			int32_t d = sdiff(o.seq, cum);
			if (d < 0 || (d >= 1 && d <= 64 && (bits >> (d - 1) & 1))) markAcked(s, o, t, sample, haveSample);
			else if (d > 64) break;
		}
		while (!s.out.empty() && s.out.front().acked) s.out.pop_front();
		uint32_t una = s.out.empty() ? s.sndEnd : s.out.front().seq;
		if (una != s.sndUna) s.blockedSince = 0;	// progress
		s.sndUna = una;
		if (haveSample) {
			double r = (double)sample;
			if (!s.haveRtt) { s.srtt = r; s.rttvar = r / 2; s.haveRtt = true; }
			else {
				s.rttvar = 0.75 * s.rttvar + 0.25 * (s.srtt > r ? s.srtt - r : r - s.srtt);
				s.srtt = 0.875 * s.srtt + 0.125 * r;
			}
			double rto = s.srtt + std::max(1.0, 4 * s.rttvar);
			s.rto = (uint32_t)std::min<double>(RTO_MAX, std::max<double>(RTO_MIN, rto));
			s.stats.rttMs = (uint32_t)(s.srtt + 0.5);
		}
		return true;
	}

	bool onReliable(Session &s, uint32_t seq, uint8_t fi, uint8_t fc, const uint8_t *d, size_t n) {
		if (fc == 0 || fc > MAX_FRAGS || fi >= fc) return false;
		if (fi + 1 < fc ? n != FRAG_PAYLOAD : (n == 0 || n > FRAG_PAYLOAD)) return false;
		if (fi + 1 == fc && (size_t)(fc - 1) * FRAG_PAYLOAD + n > MAX_MESSAGE) return false;
		s.ackPending = true;
		int32_t off = sdiff(seq, s.rcvNxt);
		if (off < 0 || off >= (int32_t)WINDOW) return true;		// old duplicate or out of the window
		InSlot &sl = s.in[seq % WINDOW];
		if (sl.have) return true;
		sl.have = true;
		sl.fi = fi;
		sl.fc = fc;
		sl.data.assign(d, d + n);
		while (sdiff(s.rcvCum, s.rcvNxt) < (int32_t)WINDOW && s.in[s.rcvCum % WINDOW].have) ++s.rcvCum;
		// deliver complete messages in order
		while (s.in[s.rcvNxt % WINDOW].have) {
			InSlot &f = s.in[s.rcvNxt % WINDOW];
			if (f.fi != 0) return false;
			uint32_t cnt = f.fc;
			for (uint32_t k = 0; k < cnt; ++k) {
				InSlot &x = s.in[(s.rcvNxt + k) % WINDOW];
				if (!x.have) return true;
				if (x.fi != k || x.fc != cnt) return false;
			}
			Event e;
			e.type = Event::MESSAGE;
			e.id = s.id;
			size_t total = 0;
			for (uint32_t k = 0; k < cnt; ++k) total += s.in[(s.rcvNxt + k) % WINDOW].data.size();
			e.data.reserve(total);
			for (uint32_t k = 0; k < cnt; ++k) {
				InSlot &x = s.in[(s.rcvNxt + k) % WINDOW];
				e.data.insert(e.data.end(), x.data.begin(), x.data.end());
				Crypto::wipe(x.data.data(), x.data.size());
				std::vector<uint8_t>().swap(x.data);
				x.have = false;
			}
			s.rcvNxt += cnt;
			if (sdiff(s.rcvCum, s.rcvNxt) < 0) s.rcvCum = s.rcvNxt;
			events.push_back(std::move(e));
		}
		return true;
	}

	uint64_t sackBits(const Session &s) const {
		uint64_t b = 0;
		for (uint32_t i = 0; i < 64; ++i) {
			uint32_t seq = s.rcvCum + 1 + i;
			if (sdiff(seq, s.rcvNxt) >= (int32_t)WINDOW) break;
			if (s.in[seq % WINDOW].have) b |= 1ull << i;
		}
		return b;
	}

	void sendPacket(Session &s, uint8_t flags, const OutPkt *rel, uint64_t t) {
		if (s.dead && !(flags & F_CLOSE)) return;
		if (s.sendCounter >= COUNTER_LIMIT - 1) { kill(s, REASON_TIMEOUT, false); return; }
		uint8_t plain[MAX_PLAIN];
		size_t n = INNER_HDR;
		plain[0] = (uint8_t)(flags | (rel ? F_REL : 0));
		put32(plain + 1, s.rcvCum);
		put64(plain + 5, sackBits(s));
		if (rel) {
			put32(plain + 13, rel->seq);
			plain[17] = rel->fi;
			plain[18] = rel->fc;
			memcpy(plain + 19, rel->data.data(), rel->data.size());
			n = INNER_HDR + REL_HDR + rel->data.size();
		}
		uint8_t pkt[MAX_PACKET];
		pkt[0] = T_DATA; pkt[1] = pkt[2] = pkt[3] = 0;
		put32(pkt + 4, s.remoteIdx);
		put64(pkt + 8, s.sendCounter);
		uint8_t nonce[12] = {};
		put64(nonce + 4, s.sendCounter);
		Crypto::aeadSeal(s.sendKey, nonce, pkt, DATA_HDR, plain, n, pkt + DATA_HDR);
		Crypto::wipe(plain, n);
		++s.sendCounter;
		size_t len = DATA_HDR + n + TAG;
		sendRaw(s.addr, pkt, len);
		s.stats.bytesSent += len;
		s.lastSent = t;
		s.ackPending = false;
	}

	/// Send what the window allows and resend what timed out.
	void transmit(Session &s, uint64_t t) {
		bool blocked = false;
		for (OutPkt &o : s.out) {
			if (s.dead) return;
			if (sdiff(o.seq, s.sndUna) >= (int32_t)WINDOW) { blocked = true; break; }
			if (o.acked) continue;
			if (o.tries == 0) {
				o.tries = 1;
				o.sentAt = t;
				if (sdiff(o.seq + 1, s.sndNxt) > 0) s.sndNxt = o.seq + 1;
				sendPacket(s, 0, &o, t);
			} else {
				uint64_t wait = (uint64_t)s.rto << std::min<uint32_t>(o.tries - 1, 10);
				if (wait > RTO_MAX) wait = RTO_MAX;
				if (t - o.sentAt >= wait) {
					++o.tries;
					o.sentAt = t;
					sendPacket(s, 0, &o, t);
				}
			}
		}
		// over the limit: the window is full and the peer has acknowledged nothing new for 10 s
		if (blocked) {
			if (!s.blockedSince) s.blockedSince = t ? t : 1;
			else if (t - s.blockedSince >= OVERLOAD_TIME) kill(s, REASON_OVERLOAD, true);
		} else s.blockedSince = 0;
	}

	bool queue(Session &s, const uint8_t *data, size_t len) {
		if (s.unacked + len > MAX_UNACKED) return false;
		size_t cnt = (len + FRAG_PAYLOAD - 1) / FRAG_PAYLOAD;
		for (size_t k = 0; k < cnt; ++k) {
			OutPkt o;
			o.seq = s.sndEnd++;
			o.fi = (uint8_t)k;
			o.fc = (uint8_t)cnt;
			size_t off = k * FRAG_PAYLOAD, sz = std::min(FRAG_PAYLOAD, len - off);
			o.data.assign(data + off, data + off + sz);
			s.out.push_back(std::move(o));
		}
		s.unacked += len;
		return true;
	}

	// ---- timers
	void failAttempt(int id, Reason r) {
		auto it = attempts.find(id);
		if (it == attempts.end()) return;
		indexes.erase(it->second->localIdx);
		attempts.erase(it);
		pushClosed(id, r);
	}
	void dropExpect(std::map<int, std::unique_ptr<Expect>>::iterator it, Reason r) {
		for (auto &h : it->second->half) indexes.erase(h->localIdx);
		int id = it->first;
		expects.erase(it);
		pushClosed(id, r);
	}
	void sendInit(Attempt &a, Cand &c, uint64_t t) {
		uint8_t m[INIT_LEN];
		memcpy(m, a.msg, INIT_MAC2);
		if (c.haveCookie && t - c.cookieTime < COOKIE_VALID) mac16(c.cookie, m, INIT_MAC2, m + INIT_MAC2, 16);
		else memset(m + INIT_MAC2, 0, 16);
		sendRaw(c.addr, m, INIT_LEN);
		c.lastSent = t;
	}

	void timers() {
		uint64_t t = now();
		// joiner: handshake message 1 to every live candidate every 200 ms
		std::vector<int> failed;
		for (auto &it : attempts) {
			Attempt &a = *it.second;
			if (a.holding) {
				if (t < a.holdUntil) continue;
				a.holding = false;	// (the candidates' time starts now)
				for (Cand &c : a.cands) c.start = std::max(c.start, t);
				a.deadline = t + HELD_TRY_TIME;	// (the host has been punching: it answers at once, or not at all)
			}
			if (t >= a.deadline) { failed.push_back(a.id); continue; }
			for (Cand &c : a.cands)
				if (c.active(t) && (!c.lastSent || t - c.lastSent >= PUNCH_INTERVAL)) sendInit(a, c, t);
		}
		for (int id : failed) failAttempt(id, REASON_CONNECT_FAILED);
		// host: punches, expiry of half-open handshakes and of the permission itself
		for (auto it = expects.begin(); it != expects.end();) {
			Expect &e = *it->second;
			if (t >= e.expire) { auto nx = std::next(it); dropExpect(it, REASON_CONNECT_FAILED); it = nx; continue; }
			for (size_t i = 0; i < e.half.size();) {
				if (t - e.half[i]->created >= HALF_OPEN_LIFE) {
					indexes.erase(e.half[i]->localIdx);
					e.half.erase(e.half.begin() + i);
				} else ++i;
			}
			for (Cand &c : e.cands) {
				if (!c.active(t) || (c.lastSent && t - c.lastSent < PUNCH_INTERVAL)) continue;
				uint8_t pk[PUNCH_LEN] = { T_PUNCH, 0, 0, 0 };
				put32(pk + 4, e.keys.token);
				if (!Crypto::random(pk + 8, 8)) continue;
				mac16(e.keys.punch, pk, 16, pk + 16);
				sendRaw(c.addr, pk, PUNCH_LEN);
				c.lastSent = t;
			}
			++it;
		}
		// sessions
		for (auto &it : sessions) {
			Session &s = *it.second;
			if (s.dead) continue;
			if (!s.connected) {
				if (t >= s.deadline) { kill(s, REASON_CONNECT_FAILED, false); continue; }
				if (t - s.lastAnswerReq >= PUNCH_INTERVAL) { sendPacket(s, F_ANSWER, nullptr, t); s.lastAnswerReq = t; }
				continue;
			}
			if (t - s.lastRecv >= IDLE_TIMEOUT || t - s.created >= MAX_AGE) { kill(s, REASON_TIMEOUT, true); continue; }
			transmit(s, t);
			if (s.dead) continue;
			if (t - s.lastRecv >= KEEPALIVE && t - s.lastAnswerReq >= 1000) {
				// nothing heard for 5 s: ask the peer for an answer, once a second, until the timeout
				sendPacket(s, F_ANSWER, nullptr, t);
				s.lastAnswerReq = t;
			} else if (s.ackPending || s.answerNow || t - s.lastSent >= KEEPALIVE) sendPacket(s, 0, nullptr, t);
			s.answerNow = false;
		}
		sweep();
	}

	/// Remove the sessions that ended, with their CLOSED event and the peer's close notice.
	void sweep() {
		for (auto it = sessions.begin(); it != sessions.end();) {
			Session &s = *it->second;
			if (!s.dead) { ++it; continue; }
			if (s.notifyPeer && s.connected) {
				uint64_t t = now();
				sendPacket(s, F_CLOSE, nullptr, t);
				sendPacket(s, F_CLOSE, nullptr, t);
			}
			indexes.erase(s.localIdx);
			pushClosed(s.id, s.dead);
			it = sessions.erase(it);
		}
	}

	void waitSockets(int ms) {
		bool busy = !attempts.empty() || !expects.empty();
		for (auto &s : sessions) busy |= !s.second->out.empty() || !s.second->connected;
		if (busy) ms = std::min(ms, 10);
		if (v4 && v6) {
			uint64_t end = now() + (uint64_t)ms;
			while (now() < end) {
				if (v4->wait(1) || v6->wait(0)) return;
				if (v6->wait(1)) return;
				if (TransportTest::clock) return;	// simulated time does not pass by waiting
			}
		} else if (v4) v4->wait(ms);
		else if (v6) v6->wait(ms);
	}
};

// ---------------------------------------------------------------- the API
Transport::Transport(UdpSocket *v4, UdpSocket *v6, const uint8_t staticSecret[32], const std::string &prologue) {
	m.reset(new Impl());
	if (!m) return;
	m->self = this;
	m->v4 = v4;
	m->v6 = v6;
	memcpy(m->staticSecret, staticSecret, 32);
	m->prologue = prologue;
}

Transport::~Transport() {
	if (!m) return;
	try { closeAll(); } catch (...) {}
	m.reset();
}

int Transport::expect(const uint8_t peerStatic[32], const uint8_t psk[32], const std::vector<Addr> &peerCandidates,
	uint64_t expireMs) {
	if (!m) return 0;
	try {
		if (m->pending() >= (size_t)MAX_PENDING_HANDSHAKES || m->sessions.size() >= MAX_SESSIONS) return 0;
		uint64_t t = now();
		auto e = std::make_unique<Expect>();
		e->id = m->nextId++;
		memcpy(e->peerStatic, peerStatic, 32);
		memcpy(e->psk, psk, 32);
		e->keys.make(psk);
		e->start = t;
		e->expire = t + std::min<uint64_t>(expireMs, MAX_AGE);
		m->addCands(e->cands, peerCandidates, t, MAX_CANDIDATES);
		int id = e->id;
		m->expects[id] = std::move(e);
		return id;
	} catch (...) { return 0; }
}

int Transport::connect(const uint8_t peerStatic[32], const uint8_t psk[32], const std::vector<Addr> &hostCandidates, uint64_t holdMs) {
	if (!m) return 0;
	try {
		if (m->pending() >= (size_t)MAX_PENDING_HANDSHAKES || m->sessions.size() >= MAX_SESSIONS) return 0;
		uint64_t t = now();
		auto a = std::make_unique<Attempt>();
		a->keys.make(psk);
		a->noise.reset(new NoiseKK(true, m->staticSecret, peerStatic, psk, m->prologue.data(), m->prologue.size()));
		if (!m->newIndex(a->localIdx)) return 0;
		const uint8_t v = VERSION;
		Bytes msg1;
		if (!a->noise->writeMessage(&v, 1, msg1) || msg1.size() != NOISE1) return 0;
		uint8_t *p = a->msg;
		p[0] = T_INIT; p[1] = p[2] = p[3] = 0;
		put32(p + 4, a->localIdx);
		put32(p + 8, a->keys.token);
		memcpy(p + 12, msg1.data(), NOISE1);
		Crypto::wipe(msg1.data(), msg1.size());
		mac16(a->keys.mac1, p, INIT_MAC1, p + INIT_MAC1);
		memset(p + INIT_MAC2, 0, 16);
		a->start = t;
		a->deadline = t + TRY_TIME;
		a->id = m->nextId++;
		m->addCands(a->cands, hostCandidates, t, MAX_CANDIDATES);
		int id = a->id;
		m->indexes[a->localIdx] = Ref{ REF_ATTEMPT, id };
		Attempt *ap = a.get();
		if (holdMs) { ap->holding = true; ap->holdUntil = t + std::min<uint64_t>(holdMs, 20000); }
		m->attempts[id] = std::move(a);
		if (!ap->holding) for (Cand &c : ap->cands) m->sendInit(*ap, c, t);
		return id;
	} catch (...) { return 0; }
}

void Transport::holdInits(int id, uint64_t ms) {
	if (!m) return;
	auto a = m->attempts.find(id);
	if (a == m->attempts.end() || !a->second->holding) return;
	a->second->holdUntil = now() + std::min<uint64_t>(ms, 20000);
}

bool Transport::punchTo(int id, const std::vector<Addr> &peerCandidates) {
	if (!m) return false;
	try {
		uint64_t t = now();
		auto e = m->expects.find(id);
		if (e != m->expects.end()) {
			m->addCands(e->second->cands, peerCandidates, t, MAX_CANDIDATES);
			return true;
		}
		auto a = m->attempts.find(id);
		if (a != m->attempts.end()) {
			Attempt &at = *a->second;
			size_t before = at.cands.size();
			m->addCands(at.cands, peerCandidates, t, MAX_CANDIDATES);
			bool any = false;
			for (const Addr &x : peerCandidates) for (Cand &c : at.cands) any |= c.addr == x && c.start == t;
			if (any) at.deadline = std::max(at.deadline, t + TRY_TIME);
			if (!at.holding) for (size_t i = before; i < at.cands.size(); ++i) m->sendInit(at, at.cands[i], t);
			return true;
		}
		return false;
	} catch (...) { return false; }
}

bool Transport::send(int id, const void *data, size_t len) {
	if (!m) return false;
	try {
		auto it = m->sessions.find(id);
		if (it == m->sessions.end() || it->second->dead || !it->second->connected) return false;
		if (!data || len == 0 || len > MAX_MESSAGE) return false;
		Session &s = *it->second;
		if (!m->queue(s, (const uint8_t *)data, len)) {
			m->kill(s, REASON_OVERLOAD, true);
			m->sweep();
			return false;
		}
		m->transmit(s, now());
		if (s.dead) { m->sweep(); return false; }
		return true;
	} catch (...) { return false; }
}

bool Transport::poll(Event &ev) {
	if (!m || m->events.empty()) return false;
	ev = std::move(m->events.front());
	m->events.pop_front();
	return true;
}

void Transport::update(int waitMs) {
	if (!m) return;
	try {
		m->receiveAll();
		m->timers();
		if (waitMs > 0 && m->events.empty()) {
			m->waitSockets(waitMs);
			m->receiveAll();
			m->timers();
		}
	} catch (...) {}
}

void Transport::close(int id) {
	if (!m) return;
	try {
		auto s = m->sessions.find(id);
		if (s != m->sessions.end()) {
			m->kill(*s->second, REASON_CLOSED_BY_US, true);
			m->sweep();
			return;
		}
		auto e = m->expects.find(id);
		if (e != m->expects.end()) { m->dropExpect(e, REASON_CLOSED_BY_US); return; }
		if (m->attempts.count(id)) m->failAttempt(id, REASON_CLOSED_BY_US);
	} catch (...) {}
}

void Transport::closeAll() {
	if (!m) return;
	try {
		std::vector<int> ids;
		for (auto &s : m->sessions) ids.push_back(s.first);
		for (auto &e : m->expects) ids.push_back(e.first);
		for (auto &a : m->attempts) ids.push_back(a.first);
		for (int id : ids) close(id);
	} catch (...) {}
}

bool Transport::stats(int id, Stats &out) const {
	if (!m) return false;
	auto it = m->sessions.find(id);
	if (it == m->sessions.end()) return false;
	out = it->second->stats;
	out.unacked = it->second->unacked;
	return true;
}

bool Transport::isOpen(int id) const {
	if (!m) return false;
	auto it = m->sessions.find(id);
	return it != m->sessions.end() && it->second->connected && !it->second->dead;
}

} // namespace P2P

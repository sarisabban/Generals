/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pnostr.h: finding players and games through public Nostr relays (ONLINEPLAN.md
**	section 13): a strict JSON reader/writer, a WebSocket client over TLS (Mbed TLS, the
**	bundled Mozilla certificate list, hostname always checked), Nostr events (NIP-01) with
**	BIP-340 signatures, proof of work (NIP-13), expiry (NIP-40), deletion (NIP-09), relay
**	authentication (NIP-42), and gift-wrapped encrypted messages (NIP-44 v2 + NIP-59, with
**	the two documented deviations: no randomised created_at, and our `t` tag on the wrap).
**
**	This module knows nothing about the game: p2plobby.cpp decides what goes into events.
**	Every event received passes the checks of plan 13.8 before the caller sees it.
**
**	Single-threaded: all calls from the online thread.
*/
#pragma once
#ifndef PORT_P2PNOSTR_H
#define PORT_P2PNOSTR_H

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace P2P {

// ---------------------------------------------------------------- JSON (strict, small)
/// Only what Nostr needs: objects, arrays, strings, integers (64-bit), booleans and null. No
/// floating point. Parse limits: depth 8, strings 4 KB (configurable), total input 64 KB;
/// invalid UTF-8, duplicate object keys, trailing data, or anything else malformed fails the
/// whole parse.
struct Json {
	enum Type { NUL, BOOL, INT, STRING, ARRAY, OBJECT } type = NUL;
	bool b = false;
	int64_t i = 0;
	std::string s;
	std::vector<Json> a;
	std::vector<std::pair<std::string, Json>> o;	///< in document order, keys unique

	const Json *get(const std::string &key) const;	///< object member or null
	static Json str(const std::string &v);
	static Json num(int64_t v);
	static Json arr();
	static Json obj();
	Json &add(const Json &v);							///< array append
	Json &set(const std::string &k, const Json &v);	///< object set (replaces)

	/// Compact serialisation; strings escaped as NIP-01 requires for the event ID.
	std::string dump() const;
	static bool parse(const std::string &text, Json &out, size_t maxString = 4096);
};

// ---------------------------------------------------------------- events
struct NostrEvent {
	std::string id;			///< 64 hex
	std::string pubkey;		///< 64 hex (x-only)
	int64_t created_at = 0;
	int kind = 0;
	std::vector<std::vector<std::string>> tags;
	std::string content;
	std::string sig;		///< 128 hex

	/// The first value of the first tag named `name`, or "".
	std::string tag(const std::string &name) const;
	Json toJson() const;
	/// Strict conversion from relay JSON: exact field set and types, hex lengths, at most 256
	/// tags of at most 16 values, content at most `maxContent` bytes. Does NOT check id/sig.
	static bool fromJson(const Json &j, NostrEvent &out, size_t maxContent = 2048);
	/// Recompute the ID (SHA-256 of the canonical serialisation) and verify the signature.
	bool verify() const;
	/// Leading zero bits of the ID (NIP-13).
	int powBits() const;
	/// Fill pubkey, created_at (if 0), id and sig, mining a nonce tag until the ID has
	/// `powBits` leading zero bits (NIP-13, with the target in the tag). False if signing fails
	/// or `maxMs` runs out.
	bool sign(const uint8_t secret[32], int powBits = 0, int maxMs = 5000);
};

/// NIP-59 gift wrap of a NIP-44 v2 encrypted rumor: the inner event (unsigned "rumor", kind
/// `innerKind`, our content) is sealed (kind 13, signed by `senderSecret`) and wrapped (kind
/// 1059, signed by a one-time key, `p` tag = recipient, our `t` tag, `expiration` tag, mined
/// to `powBits`). created_at is now (not randomised: documented deviation).
bool giftWrap(const uint8_t senderSecret[32], const std::string &recipientPubHex, int innerKind,
	const std::string &content, const std::vector<std::vector<std::string>> &extraWrapTags,
	const std::string &appTag, int64_t expiresAt, int powBits, NostrEvent &wrap);
/// Open a gift wrap addressed to us: decrypt the seal and the rumor, check that the seal is
/// signed by the same key as the rumor's pubkey and verifies. Gives the sender's public key
/// (hex), the inner kind and content. False on any failure.
bool giftUnwrap(const uint8_t recipientSecret[32], const NostrEvent &wrap, std::string &senderPubHex,
	int &innerKind, std::string &content, int64_t &innerCreatedAt);

// ---------------------------------------------------------------- relays
/// A filter for a subscription (NIP-01 REQ).
struct NostrFilter {
	std::vector<int> kinds;
	std::vector<std::string> authors;
	std::map<std::string, std::vector<std::string>> tags;	///< e.g. {"t", {...}}, {"p", {...}}
	int64_t since = 0;
	int limit = 0;
	Json toJson() const;
};

class NostrRelays {
public:
	/// `caPem`: the bundled certificate list (game/vendor/cacert/cacert.pem, read by the
	/// caller). `identitySecret`: for NIP-42 AUTH answers. `appTag`: the `t` tag value every
	/// accepted event must carry.
	NostrRelays(const std::string &caPem, const uint8_t identitySecret[32], const std::string &appTag);
	~NostrRelays();

	/// Connect to these relays (wss:// URLs only; at most 5 used; others are ignored).
	void setRelays(const std::vector<std::string> &urls);
	/// Subscriptions (at most 2 per relay), kept across reconnects: re-sent on every connect.
	void subscribe(const std::string &subId, const NostrFilter &filter);
	void unsubscribe(const std::string &subId);
	/// Publish to every connected relay (queued for relays that are still connecting).
	void publish(const NostrEvent &ev);

	/// Allowed kinds and per-kind proof of work (plan 13.8, step 2 and 7). Events of other
	/// kinds, without our `t` tag, or with too little work are dropped. `archival`: signed records
	/// kept for good (Service Record): any age, content up to 4 KB, not limited by new keys a minute.
	void allowKind(int kind, int minPowBits, bool archival = false);

	struct Received { NostrEvent ev; std::string relay; };
	/// The next event that passed every check of plan 13.8 steps 1-7 (blocking, Sybil limits
	/// and text cleaning are the caller's), deduplicated across relays by ID.
	bool poll(Received &out);

	/// Run the sockets, TLS, reconnect timers (5 s doubling to 5 min; a relay that sent invalid
	/// data 3 times is dropped until the next setRelays), and time limits (10 s to connect).
	void update();
	/// Close every relay connection.
	void closeAll();

	struct Status { std::string url; bool connected = false; std::string lastError; };
	std::vector<Status> status() const;
	int connectedCount() const;
	/// The estimated offset of this computer's clock from the relays' (seconds; positive when
	/// ours is ahead), from the created_at of fresh events, or 0 when unknown.
	int64_t clockSkew() const;

private:
	struct Impl;
	std::unique_ptr<Impl> m;
};

} // namespace P2P

#endif

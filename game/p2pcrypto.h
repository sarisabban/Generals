/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pcrypto.h: the cryptography of online play, as thin wrappers over audited libraries
**	(game/vendor: Monocypher, libsecp256k1, Mbed TLS). Nothing here is home-made crypto:
**	the only constructions built here are the ones the standards define on top of those
**	primitives (HMAC-BLAKE2b and the Noise handshake as the Noise specification defines them,
**	NIP-44 v2 as the Nostr specification defines it), each checked by the published test
**	vectors.
**
**	All functions are thread-safe unless noted. Secret buffers are wiped with wipe().
*/
#pragma once
#ifndef PORT_P2PCRYPTO_H
#define PORT_P2PCRYPTO_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace P2P {

typedef std::vector<uint8_t> Bytes;

namespace Crypto {

// ---------------------------------------------------------------- basics
/// Fill `out` with `n` bytes from the operating system's secure generator (getentropy /
/// BCryptGenRandom). Returns false if the system generator fails; callers must then stop
/// (online play does not start; there is no fallback).
bool random(void *out, size_t n);
/// Overwrite `n` bytes with zeros in a way the compiler can't remove.
void wipe(void *p, size_t n);
/// Constant-time comparison of two buffers of `n` bytes: true when equal.
bool equal(const void *a, const void *b, size_t n);

void sha256(const void *data, size_t n, uint8_t out[32]);
void hmacSha256(const void *key, size_t keyLen, const void *data, size_t n, uint8_t out[32]);
/// HKDF-SHA256 extract and expand (RFC 5869).
void hkdfExtract(const void *salt, size_t saltLen, const void *ikm, size_t ikmLen, uint8_t prk[32]);
bool hkdfExpand(const uint8_t prk[32], const void *info, size_t infoLen, void *out, size_t outLen);
/// BLAKE2b with a 64-byte output; with a key (up to 64 bytes) when keyLen > 0.
void blake2b(const void *data, size_t n, uint8_t out[64], const void *key = nullptr, size_t keyLen = 0);
/// BLAKE2b with a chosen output size (1..64) and optional key: used for mac1/mac2 (16 bytes).
void blake2bN(const void *data, size_t n, uint8_t *out, size_t outLen, const void *key = nullptr, size_t keyLen = 0);
/// HMAC-BLAKE2b exactly as the Noise specification defines it (HMAC with a 128-byte block).
void hmacBlake2b(const void *key, size_t keyLen, const void *data, size_t n, uint8_t out[64]);

// ---------------------------------------------------------------- X25519 and AEAD (Monocypher)
void x25519Public(const uint8_t secret[32], uint8_t pub[32]);
/// Diffie-Hellman; false if the result is all zeros (a low-order public key).
bool x25519(const uint8_t secret[32], const uint8_t theirPublic[32], uint8_t shared[32]);
/// A new X25519 key pair.
bool x25519Generate(uint8_t secret[32], uint8_t pub[32]);

/// ChaCha20-Poly1305 IETF (RFC 8439): 32-byte key, 12-byte nonce, 16-byte tag appended.
/// out must have room for n + 16 bytes.
void aeadSeal(const uint8_t key[32], const uint8_t nonce[12], const void *ad, size_t adLen,
	const void *plain, size_t n, uint8_t *out);
/// Opens n bytes (ciphertext + 16-byte tag) into out (n - 16 bytes). False if the tag fails
/// (out is then zeroed).
bool aeadOpen(const uint8_t key[32], const uint8_t nonce[12], const void *ad, size_t adLen,
	const void *cipher, size_t n, uint8_t *out);

/// Raw ChaCha20 (RFC 8439 block function, 12-byte nonce, counter 0), XOR into out (NIP-44).
void chacha20(const uint8_t key[32], const uint8_t nonce[12], const void *in, size_t n, uint8_t *out);

// ---------------------------------------------------------------- secp256k1 (libsecp256k1)
/// The player's identity key. Public keys are BIP-340 x-only (32 bytes).
bool secpGenerate(uint8_t secret[32], uint8_t xonlyPub[32]);
/// The x-only public key of a secret key; false if the secret is invalid.
bool secpPublic(const uint8_t secret[32], uint8_t xonlyPub[32]);
/// BIP-340 Schnorr signature of a 32-byte message (with fresh auxiliary randomness).
bool schnorrSign(const uint8_t secret[32], const uint8_t msg32[32], uint8_t sig[64]);
/// BIP-340 verification. Rejects invalid public keys.
bool schnorrVerify(const uint8_t xonlyPub[32], const uint8_t msg32[32], const uint8_t sig[64]);

// ---------------------------------------------------------------- NIP-44 v2 (Nostr encryption)
/// The conversation key between a secret key and another x-only public key (NIP-44 v2:
/// HKDF-extract(salt="nip44-v2", ikm=shared x coordinate)). False if the key is invalid.
bool nip44ConversationKey(const uint8_t secret[32], const uint8_t theirXonly[32], uint8_t convKey[32]);
/// Encrypt `plain` (1..65535 bytes) to the NIP-44 v2 payload (base64 text). `nonce32` is for
/// the test vectors only; normally empty and a random nonce is used. Empty string on failure.
std::string nip44Encrypt(const uint8_t convKey[32], const std::string &plain, const uint8_t *nonce32 = nullptr);
/// Decrypt a NIP-44 v2 payload. False on any error (bad version, MAC, padding, length).
bool nip44Decrypt(const uint8_t convKey[32], const std::string &payload, std::string &plain);

// ---------------------------------------------------------------- encodings
std::string toHex(const void *data, size_t n);
/// Strict lower-case hex of exactly `n` bytes (2n characters). False otherwise.
bool fromHex(const std::string &hex, void *out, size_t n);
std::string base64Encode(const void *data, size_t n);
/// Strict standard base64 with padding; no whitespace; non-canonical trailing bits rejected.
bool base64Decode(const std::string &text, Bytes &out);

} // namespace Crypto

// ---------------------------------------------------------------- Noise KKpsk0
/// Noise_KKpsk0_25519_ChaChaPoly_BLAKE2b (Noise specification revision 34), one handshake.
/// Message 1 is "psk, e, es, ss" from the initiator; message 2 is "e, ee, se" from the
/// responder. Both sides know each other's static X25519 public key in advance, and share a
/// 32-byte PSK. After the handshake, split() gives the two transport keys.
class NoiseKK {
public:
	/// prologue: bytes both sides must agree on (protocol version etc.).
	NoiseKK(bool initiator, const uint8_t localStaticSecret[32], const uint8_t remoteStaticPublic[32],
		const uint8_t psk[32], const void *prologue, size_t prologueLen);
	~NoiseKK();
	NoiseKK(const NoiseKK &) = delete;
	NoiseKK &operator=(const NoiseKK &) = delete;

	/// For the test vectors only: use this ephemeral secret instead of a random one.
	void setEphemeralForTest(const uint8_t secret[32]);

	/// Write the next handshake message with `payload` (may be empty) into `out`. False if it
	/// is not this side's turn or the random generator fails.
	bool writeMessage(const void *payload, size_t payloadLen, Bytes &out);
	/// Read the other side's next handshake message; its payload goes into `payload`. False if
	/// it doesn't authenticate or is malformed (the handshake must then be abandoned).
	bool readMessage(const void *msg, size_t len, Bytes &payload);
	/// True after both messages.
	bool complete() const;
	/// The transport keys: `send` for this side's messages, `recv` for the other side's (the
	/// initiator sends with the first key of Split(), the responder with the second).
	void split(uint8_t send[32], uint8_t recv[32]);
	/// The handshake hash (channel binding), 64 bytes, after completion.
	void handshakeHash(uint8_t out[64]) const;

	static const size_t MESSAGE1_OVERHEAD = 32 + 16;	///< e + tag of the payload
	static const size_t MESSAGE2_OVERHEAD = 32 + 16;

private:
	struct State;
	State *m;
};

} // namespace P2P

#endif

/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pcrypto.cpp: see p2pcrypto.h. Thin wrappers over the bundled libraries (game/vendor):
**	Monocypher (X25519, ChaCha20-Poly1305, BLAKE2b), libsecp256k1 (BIP-340, ECDH) and Mbed TLS
**	(SHA-256, HMAC, HKDF, ChaCha20). The constructions here are the ones their standards define:
**	HMAC-BLAKE2b and the handshake of the Noise Protocol Framework (revision 34), and NIP-44 v2.
**
**	Mbed TLS must be compiled with the game's configuration (game/vendor/mbedtls-config), the same
**	one its library files are built with (sources.txt). MBEDTLS_CONFIG_FILE below names that file
**	relative to the upstream build_info.h that includes it, so this file needs no extra compiler
**	option; the check after it stops the build if another configuration were picked up.
*/
#include "p2pcrypto.h"

#include <cstring>
#include <cstdlib>

#if defined(_WIN32)
#	ifndef WIN32_LEAN_AND_MEAN
#		define WIN32_LEAN_AND_MEAN
#	endif
#	ifndef NOMINMAX
#		define NOMINMAX
#	endif
#	include <windows.h>
#	include <bcrypt.h>
#else
#	include <sys/types.h>
#	include <unistd.h>
#	if defined(__has_include)
#		if __has_include(<sys/random.h>)
#			include <sys/random.h>
#			define P2P_HAVE_GETENTROPY 1
#		endif
#	endif
#	if !defined(P2P_HAVE_GETENTROPY)
#		include <fcntl.h>
#		include <errno.h>
#	endif
#endif

#include "monocypher.h"

#define SECP256K1_STATIC	// linked statically (matters on Windows: no dllimport)
#include "secp256k1.h"
#include "secp256k1_ecdh.h"
#include "secp256k1_extrakeys.h"
#include "secp256k1_schnorrsig.h"

#if !defined(MBEDTLS_CONFIG_FILE)
// relative to vendor/mbedtls/include/mbedtls/build_info.h, where it is #included
#	define MBEDTLS_CONFIG_FILE "../../../mbedtls-config/p2p_mbedtls_config.h"
#endif
#include "mbedtls/build_info.h"
#if !defined(P2P_MBEDTLS_CONFIG)
#	error "Mbed TLS is not using the game's configuration (game/vendor/mbedtls-config)"
#endif
#include "mbedtls/sha256.h"
#include "mbedtls/md.h"
#include "mbedtls/hkdf.h"
#include "mbedtls/chacha20.h"

namespace P2P {
namespace Crypto {

// ---------------------------------------------------------------- basics
bool random(void *out, size_t n)
{
	uint8_t *p = static_cast<uint8_t *>(out);
#if defined(_WIN32)
	while (n > 0) {
		ULONG chunk = n > 0x10000000 ? 0x10000000 : static_cast<ULONG>(n);
		NTSTATUS st = BCryptGenRandom(nullptr, p, chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
		if (st < 0) {
			wipe(out, static_cast<size_t>(p - static_cast<uint8_t *>(out)));
			return false;
		}
		p += chunk;
		n -= chunk;
	}
	return true;
#elif defined(P2P_HAVE_GETENTROPY)
	while (n > 0) {
		size_t chunk = n > 256 ? 256 : n;	// getentropy's limit
		if (getentropy(p, chunk) != 0) {
			wipe(out, static_cast<size_t>(p - static_cast<uint8_t *>(out)));
			return false;
		}
		p += chunk;
		n -= chunk;
	}
	return true;
#else
	int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	size_t done = 0;
	while (done < n) {
		ssize_t r = read(fd, p + done, n - done);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0) {
			close(fd);
			wipe(out, done);
			return false;
		}
		done += static_cast<size_t>(r);
	}
	close(fd);
	return true;
#endif
}

void wipe(void *p, size_t n)
{
	if (p && n)
		crypto_wipe(p, n);
}

bool equal(const void *a, const void *b, size_t n)
{
	const volatile uint8_t *x = static_cast<const volatile uint8_t *>(a);
	const volatile uint8_t *y = static_cast<const volatile uint8_t *>(b);
	uint8_t d = 0;
	for (size_t i = 0; i < n; i++)
		d |= static_cast<uint8_t>(x[i] ^ y[i]);
	return d == 0;
}

static const mbedtls_md_info_t *sha256Info()
{
	return mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
}

void sha256(const void *data, size_t n, uint8_t out[32])
{
	if (mbedtls_sha256(static_cast<const unsigned char *>(data), n, out, 0) != 0)
		std::abort();	// can't fail with the built-in implementation
}

void hmacSha256(const void *key, size_t keyLen, const void *data, size_t n, uint8_t out[32])
{
	if (mbedtls_md_hmac(sha256Info(), static_cast<const unsigned char *>(key), keyLen,
		static_cast<const unsigned char *>(data), n, out) != 0)
		std::abort();
}

void hkdfExtract(const void *salt, size_t saltLen, const void *ikm, size_t ikmLen, uint8_t prk[32])
{
	if (mbedtls_hkdf_extract(sha256Info(), static_cast<const unsigned char *>(salt), saltLen,
		static_cast<const unsigned char *>(ikm), ikmLen, prk) != 0)
		std::abort();
}

bool hkdfExpand(const uint8_t prk[32], const void *info, size_t infoLen, void *out, size_t outLen)
{
	if (outLen == 0 || outLen > 255 * 32)
		return false;
	return mbedtls_hkdf_expand(sha256Info(), prk, 32, static_cast<const unsigned char *>(info), infoLen,
		static_cast<unsigned char *>(out), outLen) == 0;
}

void blake2bN(const void *data, size_t n, uint8_t *out, size_t outLen, const void *key, size_t keyLen)
{
	if (outLen < 1 || outLen > 64 || keyLen > 64 || (keyLen > 0 && !key))
		std::abort();	// a programming error, never input-dependent
	crypto_blake2b_keyed(out, outLen, static_cast<const uint8_t *>(key), keyLen,
		static_cast<const uint8_t *>(data), n);
}

void blake2b(const void *data, size_t n, uint8_t out[64], const void *key, size_t keyLen)
{
	blake2bN(data, n, out, 64, key, keyLen);
}

// HMAC (RFC 2104) with BLAKE2b, block length 128, as the Noise specification (section 4.3) uses it.
void hmacBlake2b(const void *key, size_t keyLen, const void *data, size_t n, uint8_t out[64])
{
	uint8_t k[128];
	std::memset(k, 0, sizeof k);
	if (keyLen > 128)
		crypto_blake2b(k, 64, static_cast<const uint8_t *>(key), keyLen);
	else if (keyLen > 0)
		std::memcpy(k, key, keyLen);
	uint8_t pad[128];
	uint8_t inner[64];
	crypto_blake2b_ctx ctx;
	for (int i = 0; i < 128; i++)
		pad[i] = static_cast<uint8_t>(k[i] ^ 0x36);
	crypto_blake2b_init(&ctx, 64);
	crypto_blake2b_update(&ctx, pad, 128);
	crypto_blake2b_update(&ctx, static_cast<const uint8_t *>(data), n);
	crypto_blake2b_final(&ctx, inner);
	for (int i = 0; i < 128; i++)
		pad[i] = static_cast<uint8_t>(k[i] ^ 0x5c);
	crypto_blake2b_init(&ctx, 64);
	crypto_blake2b_update(&ctx, pad, 128);
	crypto_blake2b_update(&ctx, inner, 64);
	crypto_blake2b_final(&ctx, out);
	wipe(k, sizeof k);
	wipe(pad, sizeof pad);
	wipe(inner, sizeof inner);
	wipe(&ctx, sizeof ctx);
}

// ---------------------------------------------------------------- X25519 and AEAD
void x25519Public(const uint8_t secret[32], uint8_t pub[32])
{
	crypto_x25519_public_key(pub, secret);
}

bool x25519(const uint8_t secret[32], const uint8_t theirPublic[32], uint8_t shared[32])
{
	crypto_x25519(shared, secret, theirPublic);
	static const uint8_t zero[32] = {};
	if (equal(shared, zero, 32)) {
		wipe(shared, 32);
		return false;
	}
	return true;
}

bool x25519Generate(uint8_t secret[32], uint8_t pub[32])
{
	if (!random(secret, 32))
		return false;
	crypto_x25519_public_key(pub, secret);
	return true;
}

void aeadSeal(const uint8_t key[32], const uint8_t nonce[12], const void *ad, size_t adLen,
	const void *plain, size_t n, uint8_t *out)
{
	crypto_aead_ctx ctx;
	crypto_aead_init_ietf(&ctx, key, nonce);
	crypto_aead_write(&ctx, out, out + n, static_cast<const uint8_t *>(ad), adLen,
		static_cast<const uint8_t *>(plain), n);
	wipe(&ctx, sizeof ctx);
}

bool aeadOpen(const uint8_t key[32], const uint8_t nonce[12], const void *ad, size_t adLen,
	const void *cipher, size_t n, uint8_t *out)
{
	if (n < 16)
		return false;
	const uint8_t *c = static_cast<const uint8_t *>(cipher);
	uint8_t mac[16];
	std::memcpy(mac, c + n - 16, 16);	// out may overlap the cipher text
	crypto_aead_ctx ctx;
	crypto_aead_init_ietf(&ctx, key, nonce);
	int bad = crypto_aead_read(&ctx, out, mac, static_cast<const uint8_t *>(ad), adLen, c, n - 16);
	wipe(&ctx, sizeof ctx);
	if (bad) {
		if (n > 16)
			wipe(out, n - 16);
		return false;
	}
	return true;
}

void chacha20(const uint8_t key[32], const uint8_t nonce[12], const void *in, size_t n, uint8_t *out)
{
	if (mbedtls_chacha20_crypt(key, nonce, 0, n, static_cast<const unsigned char *>(in), out) != 0)
		std::abort();
}

// ---------------------------------------------------------------- secp256k1
// One context for the whole program, created and randomized (side-channel blinding) once, on
// first use. After that it is only used through const pointers, which libsecp256k1 documents as
// thread-safe. The one-time initialisation is a function-local static (thread-safe since C++11,
// like std::call_once, but without std::call_once's need for -lpthread with older glibc).
static secp256k1_context *createSecpContext()
{
	secp256k1_context *ctx = secp256k1_context_create(SECP256K1_CONTEXT_NONE);
	if (!ctx)
		std::abort();
	uint8_t seed[32];
	if (random(seed, sizeof seed)) {
		if (!secp256k1_context_randomize(ctx, seed))
			std::abort();
	}
	wipe(seed, sizeof seed);
	return ctx;
}

static const secp256k1_context *secp()
{
	static const secp256k1_context *const ctx = createSecpContext();
	return ctx;
}

bool secpPublic(const uint8_t secret[32], uint8_t xonlyPub[32])
{
	const secp256k1_context *ctx = secp();
	secp256k1_keypair kp;
	secp256k1_xonly_pubkey xpub;
	bool ok = secp256k1_keypair_create(ctx, &kp, secret) == 1 &&
		secp256k1_keypair_xonly_pub(ctx, &xpub, nullptr, &kp) == 1 &&
		secp256k1_xonly_pubkey_serialize(ctx, xonlyPub, &xpub) == 1;
	wipe(&kp, sizeof kp);
	if (!ok)
		wipe(xonlyPub, 32);
	return ok;
}

bool secpGenerate(uint8_t secret[32], uint8_t xonlyPub[32])
{
	for (int tries = 0; tries < 16; tries++) {	// an invalid key has probability ~2^-128
		if (!random(secret, 32))
			return false;
		if (secp256k1_ec_seckey_verify(secp(), secret) == 1 && secpPublic(secret, xonlyPub))
			return true;
	}
	wipe(secret, 32);
	return false;
}

bool schnorrSign(const uint8_t secret[32], const uint8_t msg32[32], uint8_t sig[64])
{
	const secp256k1_context *ctx = secp();
	uint8_t aux[32];
	if (!random(aux, sizeof aux))
		return false;
	secp256k1_keypair kp;
	secp256k1_xonly_pubkey xpub;
	bool ok = secp256k1_keypair_create(ctx, &kp, secret) == 1 &&
		secp256k1_schnorrsig_sign32(ctx, sig, msg32, &kp, aux) == 1 &&
		secp256k1_keypair_xonly_pub(ctx, &xpub, nullptr, &kp) == 1 &&
		// checking the new signature guards against faults while signing (BIP-340's advice)
		secp256k1_schnorrsig_verify(ctx, sig, msg32, 32, &xpub) == 1;
	wipe(&kp, sizeof kp);
	wipe(aux, sizeof aux);
	if (!ok)
		wipe(sig, 64);
	return ok;
}

bool schnorrVerify(const uint8_t xonlyPub[32], const uint8_t msg32[32], const uint8_t sig[64])
{
	const secp256k1_context *ctx = secp();
	secp256k1_xonly_pubkey xpub;
	if (secp256k1_xonly_pubkey_parse(ctx, &xpub, xonlyPub) != 1)
		return false;
	return secp256k1_schnorrsig_verify(ctx, sig, msg32, 32, &xpub) == 1;
}

// ---------------------------------------------------------------- NIP-44 v2
// NIP-44 needs the unhashed x coordinate of the shared point.
static int ecdhRawX(unsigned char *output, const unsigned char *x32, const unsigned char *, void *)
{
	std::memcpy(output, x32, 32);
	return 1;
}

bool nip44ConversationKey(const uint8_t secret[32], const uint8_t theirXonly[32], uint8_t convKey[32])
{
	const secp256k1_context *ctx = secp();
	uint8_t compressed[33];
	compressed[0] = 0x02;	// the x-only key lifted to the point with even y (BIP-340)
	std::memcpy(compressed + 1, theirXonly, 32);
	secp256k1_pubkey pub;
	uint8_t shared[32];
	if (secp256k1_ec_seckey_verify(ctx, secret) != 1 ||
		secp256k1_ec_pubkey_parse(ctx, &pub, compressed, sizeof compressed) != 1 ||
		secp256k1_ecdh(ctx, shared, &pub, secret, ecdhRawX, nullptr) != 1) {
		wipe(convKey, 32);
		return false;
	}
	static const char salt[] = "nip44-v2";
	hkdfExtract(salt, sizeof salt - 1, shared, 32, convKey);
	wipe(shared, sizeof shared);
	return true;
}

static const size_t NIP44_MAX_PLAIN = 65535;
static const size_t NIP44_MIN_RAW = 1 + 32 + 2 + 32 + 32;		// 99: version, nonce, 1-byte message, mac
static const size_t NIP44_MAX_RAW = 1 + 32 + 2 + 65536 + 32;		// 65603
static const size_t NIP44_MAX_TEXT = (NIP44_MAX_RAW + 2) / 3 * 4;	// 87472 base64 characters

static size_t nip44PaddedLen(size_t len)
{
	if (len <= 32)
		return 32;
	size_t nextPower = 1;
	while (nextPower < len)	// 1 << (floor(log2(len - 1)) + 1)
		nextPower <<= 1;
	size_t chunk = nextPower <= 256 ? 32 : nextPower / 8;
	return chunk * ((len - 1) / chunk + 1);
}

static bool nip44MessageKeys(const uint8_t convKey[32], const uint8_t nonce[32], uint8_t keys[76])
{
	return hkdfExpand(convKey, nonce, 32, keys, 76);	// chacha key 0..32, nonce 32..44, hmac key 44..76
}

static void nip44Mac(const uint8_t hmacKey[32], const uint8_t nonce[32], const uint8_t *cipher, size_t n,
	uint8_t mac[32])
{
	mbedtls_md_context_t md;
	mbedtls_md_init(&md);
	bool ok = mbedtls_md_setup(&md, sha256Info(), 1) == 0 &&
		mbedtls_md_hmac_starts(&md, hmacKey, 32) == 0 &&
		mbedtls_md_hmac_update(&md, nonce, 32) == 0 &&
		mbedtls_md_hmac_update(&md, cipher, n) == 0 &&
		mbedtls_md_hmac_finish(&md, mac) == 0;
	mbedtls_md_free(&md);
	if (!ok)
		std::abort();
}

std::string nip44Encrypt(const uint8_t convKey[32], const std::string &plain, const uint8_t *nonce32)
{
	size_t len = plain.size();
	if (len < 1 || len > NIP44_MAX_PLAIN)
		return std::string();
	uint8_t nonce[32];
	if (nonce32)
		std::memcpy(nonce, nonce32, 32);
	else if (!random(nonce, 32))
		return std::string();
	uint8_t keys[76];
	if (!nip44MessageKeys(convKey, nonce, keys)) {
		wipe(keys, sizeof keys);
		return std::string();
	}
	size_t padded = 2 + nip44PaddedLen(len);
	Bytes raw(1 + 32 + padded + 32, 0);
	raw[0] = 2;
	std::memcpy(&raw[1], nonce, 32);
	uint8_t *body = &raw[33];
	body[0] = static_cast<uint8_t>(len >> 8);
	body[1] = static_cast<uint8_t>(len);
	std::memcpy(body + 2, plain.data(), len);
	chacha20(keys, keys + 32, body, padded, body);
	nip44Mac(keys + 44, nonce, body, padded, body + padded);
	std::string text = base64Encode(raw.data(), raw.size());
	wipe(keys, sizeof keys);
	wipe(raw.data(), raw.size());
	return text;
}

bool nip44Decrypt(const uint8_t convKey[32], const std::string &payload, std::string &plain)
{
	plain.clear();
	size_t plen = payload.size();
	if (plen == 0 || payload[0] == '#')	// '#': a future non-base64 version
		return false;
	if (plen < 132 || plen > NIP44_MAX_TEXT)
		return false;
	Bytes raw;
	if (!base64Decode(payload, raw))
		return false;
	size_t dlen = raw.size();
	if (dlen < NIP44_MIN_RAW || dlen > NIP44_MAX_RAW || raw[0] != 2)
		return false;
	const uint8_t *nonce = &raw[1];
	uint8_t *cipher = &raw[33];
	size_t clen = dlen - 33 - 32;
	const uint8_t *mac = &raw[dlen - 32];
	uint8_t keys[76];
	uint8_t calc[32];
	bool ok = nip44MessageKeys(convKey, nonce, keys);
	if (ok) {
		nip44Mac(keys + 44, nonce, cipher, clen, calc);
		ok = equal(calc, mac, 32);
	}
	if (ok) {
		chacha20(keys, keys + 32, cipher, clen, cipher);
		// only the 2-byte length prefix (1..65535 bytes): the extended 6-byte form is refused
		size_t len = (static_cast<size_t>(cipher[0]) << 8) | cipher[1];
		ok = len >= 1 && 2 + len <= clen && clen == 2 + nip44PaddedLen(len);
		if (ok)
			plain.assign(reinterpret_cast<const char *>(cipher + 2), len);
	}
	wipe(keys, sizeof keys);
	wipe(calc, sizeof calc);
	wipe(raw.data(), raw.size());
	return ok;
}

// ---------------------------------------------------------------- encodings
std::string toHex(const void *data, size_t n)
{
	static const char digits[] = "0123456789abcdef";
	const uint8_t *p = static_cast<const uint8_t *>(data);
	std::string s(n * 2, '0');
	for (size_t i = 0; i < n; i++) {
		s[2 * i] = digits[p[i] >> 4];
		s[2 * i + 1] = digits[p[i] & 15];
	}
	return s;
}

static int hexDigit(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

bool fromHex(const std::string &hex, void *out, size_t n)
{
	if (hex.size() != 2 * n)
		return false;
	uint8_t *o = static_cast<uint8_t *>(out);
	for (size_t i = 0; i < n; i++) {
		int hi = hexDigit(hex[2 * i]), lo = hexDigit(hex[2 * i + 1]);
		if (hi < 0 || lo < 0) {
			wipe(out, n);
			return false;
		}
		o[i] = static_cast<uint8_t>(hi << 4 | lo);
	}
	return true;
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64Encode(const void *data, size_t n)
{
	const uint8_t *p = static_cast<const uint8_t *>(data);
	std::string s;
	s.reserve((n + 2) / 3 * 4);
	size_t i = 0;
	for (; i + 3 <= n; i += 3) {
		uint32_t v = static_cast<uint32_t>(p[i]) << 16 | static_cast<uint32_t>(p[i + 1]) << 8 | p[i + 2];
		s += B64[v >> 18];
		s += B64[(v >> 12) & 63];
		s += B64[(v >> 6) & 63];
		s += B64[v & 63];
	}
	if (n - i == 1) {
		uint32_t v = static_cast<uint32_t>(p[i]) << 16;
		s += B64[v >> 18];
		s += B64[(v >> 12) & 63];
		s += "==";
	} else if (n - i == 2) {
		uint32_t v = static_cast<uint32_t>(p[i]) << 16 | static_cast<uint32_t>(p[i + 1]) << 8;
		s += B64[v >> 18];
		s += B64[(v >> 12) & 63];
		s += B64[(v >> 6) & 63];
		s += '=';
	}
	return s;
}

static int b64Value(char c)
{
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	if (c == '+')
		return 62;
	if (c == '/')
		return 63;
	return -1;
}

bool base64Decode(const std::string &text, Bytes &out)
{
	out.clear();
	size_t len = text.size();
	if (len % 4 != 0)
		return false;
	size_t pad = 0;
	if (len >= 4 && text[len - 1] == '=')
		pad = text[len - 2] == '=' ? 2 : 1;
	out.reserve(len / 4 * 3);
	for (size_t i = 0; i < len; i += 4) {
		bool last = i + 4 == len;
		int v[4];
		for (int j = 0; j < 4; j++) {
			char c = text[i + j];
			if (last && j >= 4 - static_cast<int>(pad)) {
				v[j] = 0;	// a padding '=' (only allowed at the very end)
				continue;
			}
			v[j] = b64Value(c);
			if (v[j] < 0) {
				out.clear();
				return false;
			}
		}
		uint32_t w = static_cast<uint32_t>(v[0]) << 18 | static_cast<uint32_t>(v[1]) << 12 |
			static_cast<uint32_t>(v[2]) << 6 | static_cast<uint32_t>(v[3]);
		out.push_back(static_cast<uint8_t>(w >> 16));
		if (last && pad == 2) {
			if (w & 0xffff) {	// non-canonical: unused bits must be zero
				out.clear();
				return false;
			}
			break;
		}
		out.push_back(static_cast<uint8_t>(w >> 8));
		if (last && pad == 1) {
			if (w & 0xff) {
				out.clear();
				return false;
			}
			break;
		}
		out.push_back(static_cast<uint8_t>(w));
	}
	return true;
}

} // namespace Crypto

// ---------------------------------------------------------------- Noise KKpsk0
// Noise_KKpsk0_25519_ChaChaPoly_BLAKE2b, Noise Protocol Framework revision 34:
//   KKpsk0:
//     -> s
//     <- s
//     ...
//     -> psk, e, es, ss
//     <- e, ee, se
using namespace Crypto;

struct NoiseKK::State {
	bool initiator;
	int step;	// 0: message 1 next, 1: message 2 next, 2: done, -1: failed
	bool testEphemeral;
	uint8_t s[32], sPub[32], rs[32], psk[32];
	uint8_t e[32], ePub[32], re[32];
	uint8_t h[64], ck[64];
	uint8_t k[32];
	bool hasKey;
	uint64_t n;

	// HKDF(chaining_key, input_key_material, num_outputs) with HMAC-BLAKE2b (section 4.3)
	void hkdf(const uint8_t *ikm, size_t ikmLen, uint8_t *out1, uint8_t *out2, uint8_t *out3)
	{
		uint8_t tempKey[64], buf[65];
		hmacBlake2b(ck, 64, ikm, ikmLen, tempKey);
		buf[0] = 1;
		hmacBlake2b(tempKey, 64, buf, 1, out1);
		std::memcpy(buf, out1, 64);
		buf[64] = 2;
		hmacBlake2b(tempKey, 64, buf, 65, out2);
		if (out3) {
			std::memcpy(buf, out2, 64);
			buf[64] = 3;
			hmacBlake2b(tempKey, 64, buf, 65, out3);
		}
		wipe(tempKey, sizeof tempKey);
		wipe(buf, sizeof buf);
	}
	void mixHash(const void *data, size_t len)
	{
		crypto_blake2b_ctx ctx;
		crypto_blake2b_init(&ctx, 64);
		crypto_blake2b_update(&ctx, h, 64);
		crypto_blake2b_update(&ctx, static_cast<const uint8_t *>(data), len);
		crypto_blake2b_final(&ctx, h);
	}
	void initializeKey(const uint8_t key[64])
	{
		std::memcpy(k, key, 32);	// HASHLEN 64: truncated to 32 bytes
		hasKey = true;
		n = 0;
	}
	void mixKey(const uint8_t *ikm, size_t len)
	{
		uint8_t tempK[64];
		hkdf(ikm, len, ck, tempK, nullptr);
		initializeKey(tempK);
		wipe(tempK, sizeof tempK);
	}
	void mixKeyAndHash(const uint8_t *ikm, size_t len)
	{
		uint8_t tempH[64], tempK[64];
		hkdf(ikm, len, ck, tempH, tempK);
		mixHash(tempH, 64);
		initializeKey(tempK);
		wipe(tempH, sizeof tempH);
		wipe(tempK, sizeof tempK);
	}
	bool mixDh(const uint8_t secret[32], const uint8_t pub[32])
	{
		uint8_t shared[32];
		bool ok = x25519(secret, pub, shared);	// an all-zero result (low-order key) is refused
		if (ok)
			mixKey(shared, 32);
		wipe(shared, sizeof shared);
		return ok;
	}
	void nonce(uint8_t out[12]) const
	{
		std::memset(out, 0, 4);
		for (int i = 0; i < 8; i++)
			out[4 + i] = static_cast<uint8_t>(n >> (8 * i));
	}
	// EncryptAndHash: always keyed here (psk0 keys the state before any payload)
	void encryptAndHash(const uint8_t *plain, size_t len, uint8_t *out)
	{
		uint8_t iv[12];
		nonce(iv);
		aeadSeal(k, iv, h, 64, plain, len, out);
		n++;
		mixHash(out, len + 16);
	}
	bool decryptAndHash(const uint8_t *cipher, size_t len, uint8_t *out)
	{
		uint8_t iv[12];
		nonce(iv);
		uint8_t hBefore[64];
		std::memcpy(hBefore, h, 64);
		mixHash(cipher, len);
		if (!aeadOpen(k, iv, hBefore, 64, cipher, len, out))
			return false;
		n++;
		return true;
	}
	void writeE(Bytes &out)
	{
		out.insert(out.end(), ePub, ePub + 32);
		mixHash(ePub, 32);
		mixKey(ePub, 32);	// "e" in a PSK handshake (section 9.2)
	}
	// after the last message only ck (for Split) and h (channel binding) are still needed
	void forgetHandshakeSecrets()
	{
		wipe(s, sizeof s);
		wipe(e, sizeof e);
		wipe(psk, sizeof psk);
		wipe(k, sizeof k);
		hasKey = false;
	}
	void readE(const uint8_t *msg)
	{
		std::memcpy(re, msg, 32);
		mixHash(re, 32);
		mixKey(re, 32);
	}
};

static const char NOISE_PROTOCOL[] = "Noise_KKpsk0_25519_ChaChaPoly_BLAKE2b";
static const size_t NOISE_MAX_MESSAGE = 65535;

NoiseKK::NoiseKK(bool initiator, const uint8_t localStaticSecret[32], const uint8_t remoteStaticPublic[32],
	const uint8_t psk[32], const void *prologue, size_t prologueLen)
	: m(new State)
{
	std::memset(m, 0, sizeof *m);
	m->initiator = initiator;
	std::memcpy(m->s, localStaticSecret, 32);
	x25519Public(m->s, m->sPub);
	std::memcpy(m->rs, remoteStaticPublic, 32);
	std::memcpy(m->psk, psk, 32);
	// InitializeSymmetric: the name is shorter than HASHLEN, so h = name padded with zeros
	std::memcpy(m->h, NOISE_PROTOCOL, sizeof NOISE_PROTOCOL - 1);
	std::memcpy(m->ck, m->h, 64);
	m->mixHash(prologue, prologueLen);
	// pre-messages: the initiator's static key, then the responder's
	if (initiator) {
		m->mixHash(m->sPub, 32);
		m->mixHash(m->rs, 32);
	} else {
		m->mixHash(m->rs, 32);
		m->mixHash(m->sPub, 32);
	}
}

NoiseKK::~NoiseKK()
{
	wipe(m, sizeof *m);
	delete m;
}

void NoiseKK::setEphemeralForTest(const uint8_t secret[32])
{
	std::memcpy(m->e, secret, 32);
	x25519Public(m->e, m->ePub);
	m->testEphemeral = true;
}

bool NoiseKK::writeMessage(const void *payload, size_t payloadLen, Bytes &out)
{
	out.clear();
	const int myStep = m->initiator ? 0 : 1;
	if (m->step != myStep || payloadLen > NOISE_MAX_MESSAGE - 48)
		return false;
	if (!m->testEphemeral && !x25519Generate(m->e, m->ePub))
		return false;
	out.reserve(32 + payloadLen + 16);
	bool ok;
	if (m->initiator) {
		// -> psk, e, es, ss
		m->mixKeyAndHash(m->psk, 32);
		m->writeE(out);
		ok = m->mixDh(m->e, m->rs) && m->mixDh(m->s, m->rs);
	} else {
		// <- e, ee, se
		m->writeE(out);
		ok = m->mixDh(m->e, m->re) && m->mixDh(m->e, m->rs);
	}
	if (!ok) {
		m->step = -1;
		out.clear();
		return false;
	}
	out.resize(32 + payloadLen + 16);
	m->encryptAndHash(static_cast<const uint8_t *>(payload), payloadLen, &out[32]);
	if (++m->step == 2)
		m->forgetHandshakeSecrets();
	return true;
}

bool NoiseKK::readMessage(const void *msg, size_t len, Bytes &payload)
{
	payload.clear();
	const int theirStep = m->initiator ? 1 : 0;
	if (m->step != theirStep)
		return false;
	if (len < 48 || len > NOISE_MAX_MESSAGE) {
		m->step = -1;
		return false;
	}
	const uint8_t *p = static_cast<const uint8_t *>(msg);
	bool ok;
	if (!m->initiator) {
		// -> psk, e, es, ss
		m->mixKeyAndHash(m->psk, 32);
		m->readE(p);
		ok = m->mixDh(m->s, m->re) && m->mixDh(m->s, m->rs);
	} else {
		// <- e, ee, se
		m->readE(p);
		ok = m->mixDh(m->e, m->re) && m->mixDh(m->s, m->re);
	}
	if (ok) {
		payload.resize(len - 48);
		ok = m->decryptAndHash(p + 32, len - 32, payload.data());
	}
	if (!ok) {
		wipe(payload.data(), payload.size());
		payload.clear();
		m->step = -1;
		return false;
	}
	if (++m->step == 2)
		m->forgetHandshakeSecrets();
	return true;
}

bool NoiseKK::complete() const
{
	return m->step == 2;
}

void NoiseKK::split(uint8_t send[32], uint8_t recv[32])
{
	if (m->step != 2) {
		wipe(send, 32);
		wipe(recv, 32);
		return;
	}
	uint8_t k1[64], k2[64];
	m->hkdf(nullptr, 0, k1, k2, nullptr);
	std::memcpy(m->initiator ? send : recv, k1, 32);
	std::memcpy(m->initiator ? recv : send, k2, 32);
	wipe(k1, sizeof k1);
	wipe(k2, sizeof k2);
}

void NoiseKK::handshakeHash(uint8_t out[64]) const
{
	std::memcpy(out, m->h, 64);
}

} // namespace P2P

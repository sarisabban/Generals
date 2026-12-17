/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	update.cpp: automatic updates from the game's GitHub releases (see update.h).
**	Plain C++: SHA-512 (FIPS 180-4), RSA PKCS#1 v1.5 signature check (RFC 8017) of an OpenSSH
**	signature (PROTOCOL.sshsig), gzip (RFC 1952) and tar (POSIX ustar/pax) reading. Downloads
**	go through the system's curl, started directly (no shell), HTTPS only, with size and time
**	limits.
*/
#include "update.h"
#include "pfs.h"
#include "zlib.h"

#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace fs = std::filesystem;

namespace Update {

// ------------------------------------------------------------------ where releases come from
// The public key of the developer's release key pair (ssh-rsa, 4096 bits). Only packages signed
// with the matching private key are installed.
#if defined(PORT_UPDATE_TEST_KEY)	// (the tests only: a build that trusts a test key instead)
static const char *const RELEASE_KEY = PORT_UPDATE_TEST_KEY;
#else
static const char *const RELEASE_KEY =
	"AAAAB3NzaC1yc2EAAAADAQABAAACAQCuDGhLb14yB8GTSz1Te8Yw0lbLQbN0dqcX3nIuimiQ1lbFJmatfhBSZu4T+LwksLbO99mZ"
	"x602AXqqJl2VxNI3p3Vo+3NEwDowPMFisWHELeBdD0b8F4HacAqUW0+t2S5F/TTqfiQSvv1pSbBzCl66+O76em+v5gO88PPbODfj"
	"7g+Z6FQlGojpzD7eCVOlJK7GcEH4cWAQZN5isSMEqgZb3yXT1DJGvJO4IX2PxzlyQzAZiy4o3ZsDWwLWPGqbYk3lvsY3gp4qBNcm"
	"SupCiUg4yNVGxnWKZWStxeFnc59gcB8YWiGbYXL5r57szlZ+ncFKvx8c/Ll9SS+LaTBybmSjmxbuWKBtUM5/KECOYmABkew579lZ"
	"c8OO81jVUK0C9KRFytvmMWDIGM/WceLzH+DKCal304Z1KMpgVmF/DoUGvg9l0yhyUoZXLl6ciQFn1U1xgxa4r4Ap+i7v7sTEGRO9"
	"YN6fN3++9+6Onh/H3J+SHczOP72O0Bi+Pu+YKZEdgcTWFjPcXN5DWhjlnv1UEqXpg6IAyLq9/mL2vTbURWQ4MFkgkO2YkqkWXtaO"
	"dyjY6k38VDvqAWWakQYhujOMTw3xaap1CL5QzXWJq8mjcxb4ocvWYf1FEm3+34WEPbrUIyoWaKJglpXG41nPJVmR2q2ahfdtDFA6"
	"Hm6+8eI7niQb0w==";
#endif
// the namespace release.sh signs in (ssh-keygen -Y sign -n ...): a signature made for anything
// else with the same key is not accepted
static const char *const SIG_NAMESPACE = "generals-release";
// the newest release's files
static const char *const RELEASE_URL = "https://github.com/sarisabban/Generals/releases/latest/download/";

static const long long MAX_PACKAGE = 512ll << 20;	// the largest package accepted (bytes)
static const long long MAX_UNPACKED = 1024ll << 20;	// and the most it may unpack to
static const int MAX_FILES = 20000;

// ------------------------------------------------------------------ files
static fs::path toPath(const std::string &s) { return fs::path(std::u8string(s.begin(), s.end())); }

static bool readFile(const fs::path &p, std::string &out, long long limit)
{
	std::error_code ec;
	const auto size = fs::file_size(p, ec);
	if (ec || (long long)size > limit) return false;
	std::ifstream f(p, std::ios::binary);
	if (!f) return false;
	out.assign((size_t)size, '\0');
	f.read(out.data(), (std::streamsize)size);
	return (bool)f;
}

static bool writeFile(const fs::path &p, const std::string &data)
{
	std::ofstream f(p, std::ios::binary | std::ios::trunc);
	f.write(data.data(), (std::streamsize)data.size());
	return (bool)f;
}

static std::string trim(std::string s)
{
	while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
	return s;
}

// the game's folder: the one holding game/ and user/
static fs::path gameFolder() { return toPath(Platform::DataRoot()).parent_path(); }

// game/version.txt's text as a version: "0.1" or a release tag "v0.1" (GitHub's downloads fill
// the file in from the newest tag, .gitattributes export-subst); a git checkout keeps the
// $Format$ placeholder, which is no version (DEV)
static std::string versionText(std::string v)
{
	v = trim(v);
	if (!v.empty() && (v[0] == 'v' || v[0] == 'V')) v.erase(0, 1);
	return v;
}

std::string installedVersion()
{
	static std::string version;	// (read once: it changes only between runs)
	static bool read = false;
	if (!read) {
		read = true;
		std::string v;
		if (readFile(gameFolder() / "game" / "version.txt", v, 64) && compareVersions(versionText(v), "") > 0) version = versionText(v);
	}
	return version;
}

// ------------------------------------------------------------------ SHA-512
static const uint64_t K512[80] = {
	0x428a2f98d728ae22ull, 0x7137449123ef65cdull, 0xb5c0fbcfec4d3b2full, 0xe9b5dba58189dbbcull, 0x3956c25bf348b538ull,
	0x59f111f1b605d019ull, 0x923f82a4af194f9bull, 0xab1c5ed5da6d8118ull, 0xd807aa98a3030242ull, 0x12835b0145706fbeull,
	0x243185be4ee4b28cull, 0x550c7dc3d5ffb4e2ull, 0x72be5d74f27b896full, 0x80deb1fe3b1696b1ull, 0x9bdc06a725c71235ull,
	0xc19bf174cf692694ull, 0xe49b69c19ef14ad2ull, 0xefbe4786384f25e3ull, 0x0fc19dc68b8cd5b5ull, 0x240ca1cc77ac9c65ull,
	0x2de92c6f592b0275ull, 0x4a7484aa6ea6e483ull, 0x5cb0a9dcbd41fbd4ull, 0x76f988da831153b5ull, 0x983e5152ee66dfabull,
	0xa831c66d2db43210ull, 0xb00327c898fb213full, 0xbf597fc7beef0ee4ull, 0xc6e00bf33da88fc2ull, 0xd5a79147930aa725ull,
	0x06ca6351e003826full, 0x142929670a0e6e70ull, 0x27b70a8546d22ffcull, 0x2e1b21385c26c926ull, 0x4d2c6dfc5ac42aedull,
	0x53380d139d95b3dfull, 0x650a73548baf63deull, 0x766a0abb3c77b2a8ull, 0x81c2c92e47edaee6ull, 0x92722c851482353bull,
	0xa2bfe8a14cf10364ull, 0xa81a664bbc423001ull, 0xc24b8b70d0f89791ull, 0xc76c51a30654be30ull, 0xd192e819d6ef5218ull,
	0xd69906245565a910ull, 0xf40e35855771202aull, 0x106aa07032bbd1b8ull, 0x19a4c116b8d2d0c8ull, 0x1e376c085141ab53ull,
	0x2748774cdf8eeb99ull, 0x34b0bcb5e19b48a8ull, 0x391c0cb3c5c95a63ull, 0x4ed8aa4ae3418acbull, 0x5b9cca4f7763e373ull,
	0x682e6ff3d6b2b8a3ull, 0x748f82ee5defb2fcull, 0x78a5636f43172f60ull, 0x84c87814a1f0ab72ull, 0x8cc702081a6439ecull,
	0x90befffa23631e28ull, 0xa4506cebde82bde9ull, 0xbef9a3f7b2c67915ull, 0xc67178f2e372532bull, 0xca273eceea26619cull,
	0xd186b8c721c0c207ull, 0xeada7dd6cde0eb1eull, 0xf57d4f7fee6ed178ull, 0x06f067aa72176fbaull, 0x0a637dc5a2c898a6ull,
	0x113f9804bef90daeull, 0x1b710b35131c471bull, 0x28db77f523047d84ull, 0x32caab7b40c72493ull, 0x3c9ebe0a15c9bebcull,
	0x431d67c49c100d4cull, 0x4cc5d4becb3e42b6ull, 0x597f299cfc657e2aull, 0x5fcb6fab3ad6faecull, 0x6c44198c4a475817ull,
};

static inline uint64_t rotr(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

static void sha512Block(uint64_t h[8], const unsigned char *p)
{
	uint64_t w[80];
	for (int i = 0; i < 16; ++i) {
		w[i] = 0;
		for (int j = 0; j < 8; ++j) w[i] = (w[i] << 8) | p[i * 8 + j];
	}
	for (int i = 16; i < 80; ++i) {
		const uint64_t s0 = rotr(w[i - 15], 1) ^ rotr(w[i - 15], 8) ^ (w[i - 15] >> 7);
		const uint64_t s1 = rotr(w[i - 2], 19) ^ rotr(w[i - 2], 61) ^ (w[i - 2] >> 6);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	uint64_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
	for (int i = 0; i < 80; ++i) {
		const uint64_t t1 = k + (rotr(e, 14) ^ rotr(e, 18) ^ rotr(e, 41)) + ((e & f) ^ (~e & g)) + K512[i] + w[i];
		const uint64_t t2 = (rotr(a, 28) ^ rotr(a, 34) ^ rotr(a, 39)) + ((a & b) ^ (a & c) ^ (b & c));
		k = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
	}
	h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += k;
}

void sha512(const void *data, size_t n, unsigned char out[64])
{
	uint64_t h[8] = { 0x6a09e667f3bcc908ull, 0xbb67ae8584caa73bull, 0x3c6ef372fe94f82bull, 0xa54ff53a5f1d36f1ull,
		0x510e527fade682d1ull, 0x9b05688c2b3e6c1full, 0x1f83d9abfb41bd6bull, 0x5be0cd19137e2179ull };
	const unsigned char *p = (const unsigned char *)data;
	size_t left = n;
	for (; left >= 128; p += 128, left -= 128) sha512Block(h, p);
	unsigned char last[256] = { 0 };
	memcpy(last, p, left);
	last[left] = 0x80;
	const size_t blocks = left + 1 + 16 <= 128 ? 1 : 2;
	const uint64_t bits = (uint64_t)n * 8;
	for (int i = 0; i < 8; ++i) last[blocks * 128 - 1 - i] = (unsigned char)(bits >> (8 * i));	// (n < 2^61)
	for (size_t b = 0; b < blocks; ++b) sha512Block(h, last + b * 128);
	for (int i = 0; i < 8; ++i)
		for (int j = 0; j < 8; ++j) out[i * 8 + j] = (unsigned char)(h[i] >> (56 - 8 * j));
}

static std::string hex(const unsigned char *p, size_t n)
{
	static const char digits[] = "0123456789abcdef";
	std::string s;
	for (size_t i = 0; i < n; ++i) { s += digits[p[i] >> 4]; s += digits[p[i] & 15]; }
	return s;
}

// ------------------------------------------------------------------ base64 and the SSH wire format
static bool base64(const std::string &in, std::string &out)
{
	out.clear();
	uint32_t acc = 0;
	int bits = 0, pad = 0;
	for (char c : in) {
		int v;
		if (c >= 'A' && c <= 'Z') v = c - 'A';
		else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
		else if (c >= '0' && c <= '9') v = c - '0' + 52;
		else if (c == '+') v = 62;
		else if (c == '/') v = 63;
		else if (c == '=') { ++pad; continue; }
		else if (c == '\n' || c == '\r' || c == ' ' || c == '\t') continue;
		else return false;
		if (pad) return false;	// data after the padding
		acc = (acc << 6) | (uint32_t)v;
		bits += 6;
		if (bits >= 8) { bits -= 8; out += (char)((acc >> bits) & 0xFF); }
	}
	// strict: no leftover bits (else two different texts would decode to the same bytes)
	return pad <= 2 && (bits == 0 || (acc & ((1u << bits) - 1)) == 0);
}

struct Wire {
	const std::string &s;
	size_t pos = 0;
	bool ok = true;
	explicit Wire(const std::string &str) : s(str) {}
	uint32_t u32()
	{
		if (!ok || s.size() - pos < 4) { ok = false; return 0; }
		uint32_t v = 0;
		for (int i = 0; i < 4; ++i) v = (v << 8) | (unsigned char)s[pos++];
		return v;
	}
	std::string str()
	{
		const uint32_t n = u32();
		if (!ok || s.size() - pos < n) { ok = false; return std::string(); }
		std::string v = s.substr(pos, n);
		pos += n;
		return v;
	}
	bool done() const { return ok && pos == s.size(); }
};

static std::string wireString(const std::string &v)
{
	const uint32_t n = (uint32_t)v.size();
	std::string s;
	s += (char)(n >> 24); s += (char)(n >> 16); s += (char)(n >> 8); s += (char)n;
	return s + v;
}

// ------------------------------------------------------------------ RSA (public key operation)
// numbers as 32-bit limbs, least significant first
typedef std::vector<uint32_t> Num;

static Num numFromBytes(const std::string &be, size_t limbs)
{
	Num r(limbs, 0);
	for (size_t i = 0; i < be.size(); ++i) {
		const size_t bit = (be.size() - 1 - i) * 8;
		if (bit / 32 < limbs) r[bit / 32] |= (uint32_t)(unsigned char)be[i] << (bit % 32);
	}
	return r;
}

static bool numLess(const uint32_t *a, const uint32_t *b, size_t k)
{
	for (size_t i = k; i-- > 0;)
		if (a[i] != b[i]) return a[i] < b[i];
	return false;
}

static void numSub(uint32_t *a, const uint32_t *b, size_t k)	// a -= b
{
	uint64_t borrow = 0;
	for (size_t i = 0; i < k; ++i) {
		const uint64_t d = (uint64_t)a[i] - b[i] - borrow;
		a[i] = (uint32_t)d;
		borrow = (d >> 32) & 1;
	}
}

// Montgomery product a * b / 2^(32k) mod n
static Num montMul(const Num &a, const Num &b, const Num &n, uint32_t n0)
{
	const size_t k = n.size();
	std::vector<uint32_t> t(k + 2, 0);
	for (size_t i = 0; i < k; ++i) {
		uint64_t c = 0;
		for (size_t j = 0; j < k; ++j) {
			const uint64_t s = (uint64_t)t[j] + (uint64_t)a[j] * b[i] + c;
			t[j] = (uint32_t)s;
			c = s >> 32;
		}
		uint64_t s = (uint64_t)t[k] + c;
		t[k] = (uint32_t)s;
		t[k + 1] += (uint32_t)(s >> 32);
		const uint32_t m = t[0] * n0;
		s = (uint64_t)t[0] + (uint64_t)m * n[0];
		c = s >> 32;
		for (size_t j = 1; j < k; ++j) {
			s = (uint64_t)t[j] + (uint64_t)m * n[j] + c;
			t[j - 1] = (uint32_t)s;
			c = s >> 32;
		}
		s = (uint64_t)t[k] + c;
		t[k - 1] = (uint32_t)s;
		s = (uint64_t)t[k + 1] + (s >> 32);
		t[k] = (uint32_t)s;
		t[k + 1] = 0;
	}
	Num r(t.begin(), t.begin() + k);
	if (t[k] || !numLess(r.data(), n.data(), k)) numSub(r.data(), n.data(), k);
	return r;
}

// s^e mod n, as big-endian bytes of the modulus' length; false for a bad key or s >= n
static bool rsaPublic(const std::string &sBytes, const std::string &eBytes, const std::string &nBytes, std::string &out)
{
	size_t nb = 0;
	while (nb < nBytes.size() && nBytes[nb] == 0) ++nb;
	const std::string mod = nBytes.substr(nb);
	if (mod.size() < 256 || mod.size() > 1024 || !((unsigned char)mod.back() & 1)) return false;	// 2048-8192 bits, odd
	if (sBytes.size() > mod.size() || eBytes.empty() || eBytes.size() > 8) return false;
	const size_t k = (mod.size() + 3) / 4;
	const Num n = numFromBytes(mod, k), s = numFromBytes(sBytes, k);
	if (!numLess(s.data(), n.data(), k)) return false;
	// -n^-1 mod 2^32
	uint32_t inv = n[0];
	for (int i = 0; i < 5; ++i) inv *= 2 - n[0] * inv;
	const uint32_t n0 = (uint32_t)(0u - inv);
	// R^2 mod n, by doubling 1 (64k times)
	Num r2(k, 0);
	r2[0] = 1;
	for (size_t i = 0; i < 64 * k; ++i) {
		uint32_t carry = 0;
		for (size_t j = 0; j < k; ++j) { const uint32_t v = r2[j]; r2[j] = (v << 1) | carry; carry = v >> 31; }
		if (carry || !numLess(r2.data(), n.data(), k)) numSub(r2.data(), n.data(), k);
	}
	uint64_t e = 0;
	for (char c : eBytes) e = (e << 8) | (unsigned char)c;
	if (e < 3) return false;
	const Num sm = montMul(s, r2, n, n0);
	Num x = sm;
	int top = 63;
	while (!((e >> top) & 1)) --top;
	for (int i = top - 1; i >= 0; --i) {
		x = montMul(x, x, n, n0);
		if ((e >> i) & 1) x = montMul(x, sm, n, n0);
	}
	Num one(k, 0);
	one[0] = 1;
	x = montMul(x, one, n, n0);
	out.assign(mod.size(), '\0');
	for (size_t i = 0; i < mod.size(); ++i) {
		const size_t bit = (mod.size() - 1 - i) * 8;
		out[i] = (char)(x[bit / 32] >> (bit % 32));
	}
	return true;
}

// ------------------------------------------------------------------ OpenSSH signatures
bool verifySignatureWithKey(const std::string &message, const std::string &sigText, const std::string &publicKeyBase64)
{
	// the public key: string "ssh-rsa", mpint e, mpint n
	std::string key;
	if (!base64(publicKeyBase64, key)) return false;
	Wire kw(key);
	if (kw.str() != "ssh-rsa") return false;
	const std::string e = kw.str(), n = kw.str();
	if (!kw.done()) return false;

	// the signature file: base64 between the armour lines
	static const char BEGIN[] = "-----BEGIN SSH SIGNATURE-----", END[] = "-----END SSH SIGNATURE-----";
	const size_t b = sigText.find(BEGIN), en = sigText.find(END);
	if (b == std::string::npos || en == std::string::npos || en < b) return false;
	std::string blob;
	if (!base64(sigText.substr(b + sizeof(BEGIN) - 1, en - b - (sizeof(BEGIN) - 1)), blob)) return false;
	// "SSHSIG", uint32 version, string publickey, string namespace, string reserved,
	// string hash_algorithm, string signature
	if (blob.compare(0, 6, "SSHSIG") != 0) return false;
	const std::string body = blob.substr(6);
	Wire w(body);
	if (w.u32() != 1) return false;
	const std::string sigKey = w.str(), ns = w.str(), reserved = w.str(), hashAlg = w.str(), sig = w.str();
	if (!w.done() || sigKey != key || ns != SIG_NAMESPACE || hashAlg != "sha512") return false;
	Wire sw(sig);
	const std::string sigType = sw.str(), s = sw.str();
	if (!sw.done() || sigType != "rsa-sha2-512") return false;

	// what was signed: "SSHSIG", namespace, reserved, hash algorithm, SHA-512 of the message
	unsigned char h[64];
	sha512(message.data(), message.size(), h);
	const std::string signedData = std::string("SSHSIG") + wireString(ns) + wireString(reserved) + wireString(hashAlg) +
		wireString(std::string((const char *)h, 64));
	unsigned char digest[64];
	sha512(signedData.data(), signedData.size(), digest);

	// RSASSA-PKCS1-v1_5 with SHA-512: 00 01 FF..FF 00 DigestInfo digest
	std::string em;
	if (!rsaPublic(s, e, n, em)) return false;
	static const unsigned char INFO[19] = { 0x30, 0x51, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0x03, 0x05, 0x00, 0x04, 0x40 };
	std::string want;
	want += '\x00';
	want += '\x01';
	want += std::string(em.size() - 3 - sizeof(INFO) - 64, '\xFF');
	want += '\x00';
	want += std::string((const char *)INFO, sizeof(INFO));
	want += std::string((const char *)digest, 64);
	return em == want;
}

bool verifySignature(const std::string &message, const std::string &sig)
{
	return verifySignatureWithKey(message, sig, RELEASE_KEY);
}

// ------------------------------------------------------------------ versions
static bool parseVersion(const std::string &v, std::vector<long> &parts)
{
	parts.clear();
	if (v.empty() || v.size() > 40) return false;
	std::string cur;
	for (size_t i = 0; i <= v.size(); ++i) {
		if (i == v.size() || v[i] == '.') {
			if (cur.empty() || cur.size() > 9) return false;
			parts.push_back(atol(cur.c_str()));
			cur.clear();
		}
		else if (v[i] >= '0' && v[i] <= '9') cur += v[i];
		else return false;
	}
	return parts.size() <= 6;
}

int compareVersions(const std::string &a, const std::string &b)
{
	std::vector<long> pa, pb;
	const bool va = parseVersion(a, pa), vb = parseVersion(b, pb);
	if (!va || !vb) return (int)va - (int)vb;
	for (size_t i = 0; i < pa.size() || i < pb.size(); ++i) {
		const long x = i < pa.size() ? pa[i] : 0, y = i < pb.size() ? pb[i] : 0;
		if (x != y) return x < y ? -1 : 1;
	}
	return 0;
}

// ------------------------------------------------------------------ unpacking
static uint32_t crc32(const std::string &d)
{
	static uint32_t table[256];
	static bool made = false;
	if (!made) {
		for (uint32_t i = 0; i < 256; ++i) {
			uint32_t c = i;
			for (int j = 0; j < 8; ++j) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
		made = true;
	}
	uint32_t c = 0xFFFFFFFFu;
	for (unsigned char b : d) c = table[(c ^ b) & 0xFF] ^ (c >> 8);
	return c ^ 0xFFFFFFFFu;
}

static bool gunzip(const std::string &gz, std::string &out)
{
	const size_t n = gz.size();
	if (n < 18 || (unsigned char)gz[0] != 0x1f || (unsigned char)gz[1] != 0x8b || gz[2] != 8) return false;
	const unsigned flags = (unsigned char)gz[3];
	if (flags & 0xE0) return false;
	size_t p = 10;
	if (flags & 4) {	// FEXTRA
		if (n - p < 2) return false;
		p += 2 + ((unsigned char)gz[p] | (unsigned char)gz[p + 1] << 8);
	}
	for (unsigned f = 8; f <= 16; f <<= 1)	// FNAME, FCOMMENT: zero-terminated
		if (flags & f) {
			while (p < n && gz[p]) ++p;
			++p;
		}
	if (flags & 2) p += 2;	// FHCRC
	if (p >= n - 8) return false;
	const unsigned char *t = (const unsigned char *)gz.data() + n - 8;
	const uint32_t crc = t[0] | t[1] << 8 | t[2] << 16 | (uint32_t)t[3] << 24;
	const uint32_t size = t[4] | t[5] << 8 | t[6] << 16 | (uint32_t)t[7] << 24;
	if (size > MAX_UNPACKED) return false;
	out.assign(size, '\0');
	uLongf len = size;
	if (z_inflate_raw((Bytef *)out.data(), &len, (const Bytef *)gz.data() + p, (uLong)(n - 8 - p)) != Z_OK || len != size) return false;
	return crc32(out) == crc;
}

static bool octal(const char *p, size_t n, long long &v)
{
	v = 0;
	size_t i = 0;
	while (i < n && p[i] == ' ') ++i;
	if (i == n || p[i] < '0' || p[i] > '7') return false;
	for (; i < n && p[i] >= '0' && p[i] <= '7'; ++i) {
		v = v * 8 + (p[i] - '0');
		if (v > MAX_UNPACKED) return false;
	}
	for (; i < n; ++i)
		if (p[i] != ' ' && p[i] != '\0') return false;
	return true;
}

static std::string field(const char *p, size_t n) { return std::string(p, strnlen(p, n)); }

static bool lowerEq(const std::string &a, const char *b)
{
	if (a.size() != strlen(b)) return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (tolower((unsigned char)a[i]) != b[i]) return false;
	return true;
}

// "Generals/<relative path>" -> the relative path, or "" when not allowed
static std::string safePath(const std::string &path, bool &topFolder)
{
	topFolder = false;
	static const char PREFIX[] = "Generals/";
	if (path.compare(0, sizeof(PREFIX) - 1, PREFIX) != 0) return std::string();
	std::string rel = path.substr(sizeof(PREFIX) - 1);
	while (!rel.empty() && rel.back() == '/') rel.pop_back();
	if (rel.empty()) { topFolder = true; return std::string(); }
	size_t start = 0;
	bool first = true;
	while (start <= rel.size()) {
		size_t end = rel.find('/', start);
		if (end == std::string::npos) end = rel.size();
		const std::string part = rel.substr(start, end - start);
		if (part.empty() || part == "." || part == ".." || part.size() > 200) return std::string();
		for (unsigned char c : part)
			if (c < 0x20 || c == 0x7F || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
				return std::string();
		if (first && (lowerEq(part, "user") || lowerEq(part, ".git"))) return std::string();
		first = false;
		start = end + 1;
	}
	return rel;
}

std::string unpack(const std::string &tgz, const std::string &dirName)
{
	std::string tar;
	if (!gunzip(tgz, tar)) return "the package is not a valid .tar.gz";
	const fs::path dir = toPath(dirName);
	std::error_code ec;
	if (fs::exists(dir, ec) || !fs::create_directories(dir, ec)) return "cannot create " + dirName;
	std::string paxPath;
	int files = 0;
	for (size_t off = 0; off + 512 <= tar.size();) {
		const char *h = tar.data() + off;
		bool zero = true;
		for (int i = 0; i < 512 && zero; ++i) zero = h[i] == 0;
		if (zero) return files ? std::string() : "the package is empty";
		// the header's checksum: the sum of its bytes, with the checksum field read as spaces
		long long sum = 0, want;
		for (int i = 0; i < 512; ++i) sum += i >= 148 && i < 156 ? ' ' : (unsigned char)h[i];
		long long size;
		if (!octal(h + 148, 8, want) || want != sum || !octal(h + 124, 12, size)) return "a damaged file entry";
		const char type = h[156];
		off += 512;
		if ((long long)(tar.size() - off) < size) return "the package is cut short";
		const std::string data = tar.substr(off, (size_t)size);
		off += (size_t)((size + 511) / 512 * 512);
		if (type == 'g') continue;	// pax global header (git archive's commit id)
		if (type == 'x') {	// pax header: "<length> key=value\n" records; only the path is used
			for (size_t p = 0; p < data.size();) {
				const size_t sp = data.find(' ', p);
				if (sp == std::string::npos) return "a damaged file entry";
				const long len = atol(data.substr(p, sp - p).c_str());
				if (len <= 0 || p + (size_t)len > data.size()) return "a damaged file entry";
				const std::string rec = data.substr(sp + 1, p + (size_t)len - sp - 2);
				if (rec.compare(0, 5, "path=") == 0) paxPath = rec.substr(5);
				p += (size_t)len;
			}
			continue;
		}
		std::string path = field(h, 100);
		if (memcmp(h + 257, "ustar", 5) == 0 && h[345]) path = field(h + 345, 155) + "/" + path;
		if (!paxPath.empty()) { path = paxPath; paxPath.clear(); }
		if (type != '0' && type != '\0' && type != '5') return "a link or special file (" + path + ")";
		bool top;
		const std::string rel = safePath(path, top);
		if (top && type == '5') continue;
		if (rel.empty()) return "a file outside the game's folder (" + path + ")";
		if (++files > MAX_FILES) return "too many files";
		const fs::path target = dir / toPath(rel);
		if (type == '5') {
			fs::create_directories(target, ec);
			if (ec) return "cannot create " + rel;
			continue;
		}
		fs::create_directories(target.parent_path(), ec);
		if (fs::exists(target, ec)) return "a file appears twice (" + rel + ")";
		if (!writeFile(target, data)) return "cannot write " + rel;
#if !defined(_WIN32)
		long long mode;
		if (octal(h + 100, 8, mode) && (mode & 0100))
			fs::permissions(target, fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec, fs::perm_options::add, ec);
#endif
	}
	return "the package is cut short";
}

// ------------------------------------------------------------------ downloading (the system's curl)
// Download `url` to `file`: HTTPS only (also after redirects), at most `maxBytes`, `maxSeconds`.
static bool download(const std::string &url, const fs::path &file, long long maxBytes, int maxSeconds)
{
	const bool local = url.compare(0, 7, "file://") == 0;	// (the tests: PORT_UPDATE_URL)
	std::vector<std::string> args = { "curl", "--fail", "--silent", "--location",
		"--proto", local ? "=file" : "=https", "--proto-redir", "=https",
		"--connect-timeout", "10", "--max-time", std::to_string(maxSeconds),
		"--max-filesize", std::to_string(maxBytes), "--output" };
	const auto u8 = file.u8string();
	args.push_back(std::string(u8.begin(), u8.end()));
	args.push_back(url);
	for (const std::string &a : args)
		if (a.find('"') != std::string::npos || a.find('\0') != std::string::npos) return false;
#if defined(_WIN32)
	std::string cmd;
	for (const std::string &a : args) cmd += (cmd.empty() ? "" : " ") + std::string("\"") + a + "\"";
	const int n = MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, nullptr, 0);
	std::vector<wchar_t> w((size_t)n);
	MultiByteToWideChar(CP_UTF8, 0, cmd.c_str(), -1, w.data(), n);
	STARTUPINFOW si = {};
	si.cb = sizeof(si);
	PROCESS_INFORMATION pi = {};
	if (!CreateProcessW(nullptr, w.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return false;
	WaitForSingleObject(pi.hProcess, INFINITE);
	DWORD code = 1;
	GetExitCodeProcess(pi.hProcess, &code);
	CloseHandle(pi.hThread);
	CloseHandle(pi.hProcess);
	return code == 0;
#else
	std::vector<char *> argv;
	for (std::string &a : args) argv.push_back(a.data());
	argv.push_back(nullptr);
	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
	posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
	pid_t pid;
	const int rc = posix_spawnp(&pid, "curl", &fa, nullptr, argv.data(), environ);
	posix_spawn_file_actions_destroy(&fa);
	if (rc != 0) return false;
	int status = 0;
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR) return false;
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
#endif
}

// ------------------------------------------------------------------ the check, when the game exits
void checkOnExit()
{
	try {
		if (getenv("PORT_NO_UPDATE")) return;
		const fs::path root = gameFolder(), u = root / "user" / "update";
		std::error_code ec;
		// a developer's copy (git) is updated with git; the player can turn updates off
		if (fs::exists(root / ".git", ec) || fs::exists(root / "user" / "no-updates", ec)) return;
		if (!fs::is_directory(root / "game", ec) || fs::exists(u / "ready", ec)) return;	// (already downloaded)
		const fs::path d = u / "download";
		fs::remove_all(d, ec);
		fs::create_directories(d, ec);
		const char *over = getenv("PORT_UPDATE_URL");
		const std::string base = over && *over ? over : RELEASE_URL;

		std::string manifest, sig;
		if (!download(base + "manifest.txt", d / "manifest.txt", 4096, 30) ||
			!download(base + "manifest.txt.sig", d / "manifest.txt.sig", 16384, 30) ||
			!readFile(d / "manifest.txt", manifest, 4096) || !readFile(d / "manifest.txt.sig", sig, 16384)) {
			fs::remove_all(d, ec);
			return;
		}
		if (!verifySignature(manifest, sig)) {
			printf("Update check: a release was found, but its signature is not valid: it was ignored.\n");
			fs::remove_all(d, ec);
			return;
		}
		// the manifest: "version V", "size N", "sha512 H", one per line
		std::string version, sha;
		long long size = -1;
		std::istringstream lines(manifest);
		for (std::string line; std::getline(lines, line);) {
			line = trim(line);
			if (line.compare(0, 8, "version ") == 0) version = line.substr(8);
			else if (line.compare(0, 5, "size ") == 0) size = atoll(line.c_str() + 5);
			else if (line.compare(0, 7, "sha512 ") == 0) sha = line.substr(7);
		}
		std::string skip;
		readFile(u / "skip", skip, 64);	// a version that did not build on this computer
		if (compareVersions(version, "") <= 0 || size <= 0 || size > MAX_PACKAGE || sha.size() != 128 ||
			compareVersions(version, installedVersion()) <= 0 || trim(skip) == version) {
			fs::remove_all(d, ec);
			return;
		}

		printf("A new version of the game (%s) was found.\nDownloading it (%.1f MB)... ", version.c_str(), size / 1048576.0);
		fflush(stdout);
		std::string package;
		if (!download(base + "Generals.tar.gz", d / "Generals.tar.gz", size, 1800) ||
			!readFile(d / "Generals.tar.gz", package, size) || (long long)package.size() != size) {
			printf("the download did not finish; it will be tried again next time.\n");
			fs::remove_all(d, ec);
			return;
		}
		unsigned char h[64];
		sha512(package.data(), package.size(), h);
		if (hex(h, 64) != sha) {
			printf("the package does not match its signed fingerprint: it was ignored.\n");
			fs::remove_all(d, ec);
			return;
		}
		fs::remove_all(u / "new", ec);
		const fs::path tmp = d / "new";
		const auto tmp8 = tmp.u8string();
		const std::string why = unpack(package, std::string(tmp8.begin(), tmp8.end()));
		std::string inside;
		if (why.empty() && (!readFile(tmp / "game" / "version.txt", inside, 64) || versionText(inside) != version || !fs::is_regular_file(tmp / "game" / "content.big", ec))) {
			printf("the package is not a complete game: it was ignored.\n");
			fs::remove_all(d, ec);
			return;
		}
		if (!why.empty()) {
			printf("the package was refused: %s.\n", why.c_str());
			fs::remove_all(d, ec);
			return;
		}
		fs::rename(tmp, u / "new", ec);
		if (ec || !writeFile(u / "ready", version + "\n")) {
			printf("it could not be saved.\n");
			fs::remove_all(d, ec);
			fs::remove_all(u / "new", ec);
			return;
		}
		fs::remove_all(d, ec);
		printf("done.\nVersion %s will be installed the next time you start the game.\n", version.c_str());
	}
	catch (...) {
		printf("The update check stopped because of an error.\n");
	}
	fflush(stdout);
}

// ------------------------------------------------------------------ installing (play.sh / play.bat, at start)
int install()
{
	try {
		const fs::path root = gameFolder(), u = root / "user" / "update", fresh = u / "new", old = u / "old";
		std::error_code ec;
		std::string version;
		if (!readFile(u / "ready", version, 64) || !fs::is_directory(fresh / "game", ec)) {
			fs::remove(u / "ready", ec);
			return 1;
		}
		version = trim(version);
		printf("Installing version %s...\n", version.c_str());
		fs::remove_all(old, ec);
		fs::create_directories(old, ec);
		// every top-level file and folder of the new version replaces the old one (kept in user/update/old)
		std::vector<fs::path> names;
		for (const auto &e : fs::directory_iterator(fresh, ec)) names.push_back(e.path().filename());
		std::vector<fs::path> moved;
		bool failed = false;
		for (const fs::path &name : names) {
			if (fs::exists(root / name, ec)) {
				fs::rename(root / name, old / name, ec);
				if (ec) { failed = true; break; }
			}
			fs::rename(fresh / name, root / name, ec);
			if (ec) {
				std::error_code ec2;
				if (fs::exists(old / name, ec2)) fs::rename(old / name, root / name, ec2);
				failed = true;
				break;
			}
			moved.push_back(name);
		}
		if (failed) {	// put everything back as it was
			for (auto it = moved.rbegin(); it != moved.rend(); ++it) {
				fs::rename(root / *it, fresh / *it, ec);
				if (fs::exists(old / *it, ec)) fs::rename(old / *it, root / *it, ec);
			}
			printf("Version %s could not be installed (a file is in use); it will be tried again next time.\n", version.c_str());
			return 1;
		}
		writeFile(u / "installed", version + "\n");	// (play.sh goes back to user/update/old if it doesn't build)
		fs::remove(u / "ready", ec);
		fs::remove_all(fresh, ec);
		printf("Version %s is installed.\n", version.c_str());
		fflush(stdout);
		return 0;
	}
	catch (...) {
		printf("The update could not be installed.\n");
		return 1;
	}
}

} // namespace Update

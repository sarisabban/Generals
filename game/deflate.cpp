#include "compat.h"
/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	deflate.cpp: zlib-format (RFC 1950) DEFLATE (RFC 1951) codec.
**	  - inflate: stored, fixed and dynamic Huffman blocks (complete decoder)
**	  - deflate: LZ77 with hash chains, emitted as fixed-Huffman blocks
**	    (level 0 emits stored blocks). Output is a valid zlib stream that any
**	    conforming decoder reads.
*/
#include "zlib.h"
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

const uint16_t kLenBase[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
const uint8_t  kLenExtra[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
const uint16_t kDistBase[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
const uint8_t  kDistExtra[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };
const uint8_t  kClOrder[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };

// ------------------------------------------------------------------ inflate
struct Huffman {
	uint16_t count[16];		// number of codes of each length
	uint16_t symbol[288];	// symbols ordered by code
};

struct Inflater {
	const uint8_t *in; size_t inLen; size_t inPos;
	uint8_t *out; size_t outCap; size_t outPos;
	uint32_t bitBuf; int bitCnt;
	bool error;
	bool overflow = false;	// output buffer too small

	int bits(int need)
	{
		uint32_t v = bitBuf;
		while (bitCnt < need) {
			if (inPos >= inLen) { error = true; return 0; }
			v |= (uint32_t)in[inPos++] << bitCnt;
			bitCnt += 8;
		}
		bitBuf = v >> need;
		bitCnt -= need;
		return (int)(v & ((1u << need) - 1));
	}

	int decode(const Huffman &h)
	{
		int code = 0, first = 0, index = 0;
		for (int len = 1; len < 16; ++len) {
			code |= bits(1);
			if (error) return -1;
			int count = h.count[len];
			if (code - count < first) return h.symbol[index + (code - first)];
			index += count;
			first += count;
			first <<= 1;
			code <<= 1;
		}
		error = true;
		return -1;
	}

	static bool build(Huffman &h, const uint8_t *lengths, int n)
	{
		memset(h.count, 0, sizeof(h.count));
		for (int s = 0; s < n; ++s) h.count[lengths[s]]++;
		if (h.count[0] == n) return true;	// no codes
		int left = 1;
		for (int len = 1; len < 16; ++len) {
			left <<= 1;
			left -= h.count[len];
			if (left < 0) return false;		// over-subscribed
		}
		uint16_t offs[16];
		offs[1] = 0;
		for (int len = 1; len < 15; ++len) offs[len + 1] = (uint16_t)(offs[len] + h.count[len]);
		for (int s = 0; s < n; ++s) if (lengths[s]) h.symbol[offs[lengths[s]]++] = (uint16_t)s;
		return true;
	}

	bool put(uint8_t b)
	{
		if (outPos >= outCap) { error = overflow = true; return false; }
		out[outPos++] = b;
		return true;
	}

	bool codes(const Huffman &lit, const Huffman &dist)
	{
		for (;;) {
			int sym = decode(lit);
			if (error || sym < 0) return false;
			if (sym < 256) { if (!put((uint8_t)sym)) return false; continue; }
			if (sym == 256) return true;
			sym -= 257;
			if (sym >= 29) { error = true; return false; }
			int len = kLenBase[sym] + bits(kLenExtra[sym]);
			int ds = decode(dist);
			if (error || ds < 0 || ds >= 30) { error = true; return false; }
			size_t d = (size_t)kDistBase[ds] + (size_t)bits(kDistExtra[ds]);
			if (error || d > outPos) { error = true; return false; }
			if (outPos + (size_t)len > outCap) { error = overflow = true; return false; }
			for (int i = 0; i < len; ++i, ++outPos) out[outPos] = out[outPos - d];
		}
	}

	bool stored()
	{
		bitBuf = 0; bitCnt = 0;	// align to byte
		if (inPos + 4 > inLen) { error = true; return false; }
		unsigned len = in[inPos] | (in[inPos + 1] << 8);
		unsigned nlen = in[inPos + 2] | (in[inPos + 3] << 8);
		inPos += 4;
		if (len != (~nlen & 0xFFFF)) { error = true; return false; }
		if (outPos + len > outCap) { error = overflow = true; return false; }
		if (inPos + len > inLen) { error = true; return false; }
		memcpy(out + outPos, in + inPos, len);
		inPos += len; outPos += len;
		return true;
	}

	bool fixedBlock()
	{
		static Huffman lit, dist;
		static bool built = false;
		if (!built) {
			uint8_t l[288];
			int s = 0;
			for (; s < 144; ++s) l[s] = 8;
			for (; s < 256; ++s) l[s] = 9;
			for (; s < 280; ++s) l[s] = 7;
			for (; s < 288; ++s) l[s] = 8;
			build(lit, l, 288);
			for (s = 0; s < 30; ++s) l[s] = 5;
			build(dist, l, 30);
			built = true;
		}
		return codes(lit, dist);
	}

	bool dynamicBlock()
	{
		int nlen = bits(5) + 257, ndist = bits(5) + 1, ncode = bits(4) + 4;
		if (error || nlen > 286 || ndist > 30) { error = true; return false; }
		uint8_t lengths[320];
		memset(lengths, 0, sizeof(lengths));
		for (int i = 0; i < ncode; ++i) lengths[kClOrder[i]] = (uint8_t)bits(3);
		Huffman lencode;
		if (!build(lencode, lengths, 19)) { error = true; return false; }
		int index = 0;
		while (index < nlen + ndist) {
			int sym = decode(lencode);
			if (error || sym < 0) return false;
			if (sym < 16) { lengths[index++] = (uint8_t)sym; continue; }
			uint8_t len = 0; int rep;
			if (sym == 16) {
				if (index == 0) { error = true; return false; }
				len = lengths[index - 1];
				rep = 3 + bits(2);
			} else if (sym == 17) rep = 3 + bits(3);
			else rep = 11 + bits(7);
			if (index + rep > nlen + ndist) { error = true; return false; }
			while (rep--) lengths[index++] = len;
		}
		if (lengths[256] == 0) { error = true; return false; }
		Huffman lit, dist;
		if (!build(lit, lengths, nlen) || !build(dist, lengths + nlen, ndist)) { error = true; return false; }
		return codes(lit, dist);
	}

	bool run()
	{
		int last;
		do {
			last = bits(1);
			int type = bits(2);
			if (error) return false;
			bool ok = type == 0 ? stored() : type == 1 ? fixedBlock() : type == 2 ? dynamicBlock() : false;
			if (!ok) return false;
		} while (!last);
		return !error;
	}
};

// ------------------------------------------------------------------ deflate
struct BitWriter {
	std::vector<uint8_t> &out;
	uint32_t buf = 0; int cnt = 0;
	explicit BitWriter(std::vector<uint8_t> &o) : out(o) {}
	void put(uint32_t value, int n)		// LSB-first (header fields, extra bits)
	{
		buf |= value << cnt; cnt += n;
		while (cnt >= 8) { out.push_back((uint8_t)buf); buf >>= 8; cnt -= 8; }
	}
	void putCode(uint32_t code, int n)	// Huffman codes are stored MSB-first
	{
		uint32_t r = 0;
		for (int i = 0; i < n; ++i) r |= ((code >> i) & 1u) << (n - 1 - i);
		put(r, n);
	}
	void flush() { if (cnt) { out.push_back((uint8_t)buf); buf = 0; cnt = 0; } }
};

void putLiteral(BitWriter &w, int s)
{
	if (s < 144) w.putCode(0x30 + s, 8);
	else if (s < 256) w.putCode(0x190 + (s - 144), 9);
	else if (s < 280) w.putCode(s - 256, 7);
	else w.putCode(0xC0 + (s - 280), 8);
}

void putMatch(BitWriter &w, int len, int dist)
{
	int li = 28;
	while (kLenBase[li] > len) --li;
	putLiteral(w, 257 + li);
	if (kLenExtra[li]) w.put((uint32_t)(len - kLenBase[li]), kLenExtra[li]);
	int di = 29;
	while (kDistBase[di] > dist) --di;
	w.putCode((uint32_t)di, 5);
	if (kDistExtra[di]) w.put((uint32_t)(dist - kDistBase[di]), kDistExtra[di]);
}

void deflateFixed(const uint8_t *src, size_t n, int level, std::vector<uint8_t> &out)
{
	const int kWindow = 32768, kHashBits = 15, kHashSize = 1 << kHashBits;
	const int maxChain = level <= 1 ? 4 : level <= 3 ? 16 : level <= 6 ? 128 : 1024;
	std::vector<int32_t> head(kHashSize, -1), prev(n ? n : 1, -1);
	auto hash = [&](size_t i) { return (uint32_t)(((src[i] << 10) ^ (src[i + 1] << 5) ^ src[i + 2]) & (kHashSize - 1)); };

	BitWriter w(out);
	w.put(1, 1);	// BFINAL
	w.put(1, 2);	// fixed Huffman
	size_t i = 0;
	while (i < n) {
		int bestLen = 0, bestDist = 0;
		if (i + 3 <= n) {
			uint32_t h = hash(i);
			int chain = maxChain;
			for (int32_t c = head[h]; c >= 0 && (int)(i - c) <= kWindow && chain--; c = prev[c]) {
				size_t maxLen = n - i < 258 ? n - i : 258;
				if (src[c + bestLen] != src[i + bestLen]) continue;
				size_t l = 0;
				while (l < maxLen && src[c + l] == src[i + l]) ++l;
				if ((int)l > bestLen) { bestLen = (int)l; bestDist = (int)(i - c); if (l == maxLen) break; }
			}
		}
		if (bestLen >= 3) {
			putMatch(w, bestLen, bestDist);
			for (int k = 0; k < bestLen; ++k, ++i)
				if (i + 3 <= n) { uint32_t h = hash(i); prev[i] = head[h]; head[h] = (int32_t)i; }
		} else {
			putLiteral(w, src[i]);
			if (i + 3 <= n) { uint32_t h = hash(i); prev[i] = head[h]; head[h] = (int32_t)i; }
			++i;
		}
	}
	putLiteral(w, 256);
	w.flush();
}

void deflateStored(const uint8_t *src, size_t n, std::vector<uint8_t> &out)
{
	size_t pos = 0;
	do {
		size_t len = n - pos > 65535 ? 65535 : n - pos;
		bool last = pos + len == n;
		out.push_back(last ? 1 : 0);
		out.push_back((uint8_t)len); out.push_back((uint8_t)(len >> 8));
		out.push_back((uint8_t)~len); out.push_back((uint8_t)(~len >> 8));
		out.insert(out.end(), src + pos, src + pos + len);
		pos += len;
	} while (pos < n);
}

} // namespace

extern "C" uLong z_adler32(uLong adler, const Bytef *buf, unsigned int len)
{
	uint32_t a = (uint32_t)(adler & 0xFFFF), b = (uint32_t)((adler >> 16) & 0xFFFF);
	if (!buf) return 1;
	while (len) {
		unsigned n = len < 5552 ? len : 5552;	// keeps the sums below 2^32
		len -= n;
		while (n--) { a += *buf++; b += a; }
		a %= 65521; b %= 65521;
	}
	return (uLong)((b << 16) | a);
}

extern "C" uLong z_compressBound(uLong n)
{
	// fixed-Huffman literals are at most 9 bits per byte; stored blocks add 5 per 64K
	return n + n / 8 + (n >> 14) + 64;
}

extern "C" int z_compress2(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen, int level)
{
	if (level == Z_DEFAULT_COMPRESSION) level = 6;
	if (level < 0 || level > 9) return Z_STREAM_ERROR;
	std::vector<uint8_t> out;
	out.reserve((size_t)sourceLen / 2 + 64);
	// zlib header: CM=8 (deflate), CINFO=7 (32K window), FLEVEL from level, FCHECK
	uint8_t cmf = 0x78;
	uint8_t flevel = level < 2 ? 0 : level < 6 ? 1 : level == 6 ? 2 : 3;
	uint8_t flg = (uint8_t)(flevel << 6);
	flg = (uint8_t)(flg + (31 - ((cmf * 256 + flg) % 31)) % 31);
	out.push_back(cmf); out.push_back(flg);
	if (level == 0) deflateStored(source, sourceLen, out);
	else deflateFixed(source, sourceLen, level, out);
	uint32_t ad = (uint32_t)z_adler32(1, source, (unsigned)sourceLen);
	out.push_back((uint8_t)(ad >> 24)); out.push_back((uint8_t)(ad >> 16));
	out.push_back((uint8_t)(ad >> 8)); out.push_back((uint8_t)ad);
	if (out.size() > *destLen) return Z_BUF_ERROR;
	memcpy(dest, out.data(), out.size());
	*destLen = (uLongf)out.size();
	return Z_OK;
}

extern "C" int z_compress(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen)
{
	return z_compress2(dest, destLen, source, sourceLen, Z_DEFAULT_COMPRESSION);
}

extern "C" int z_uncompress(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen)
{
	if (sourceLen < 6) return Z_DATA_ERROR;
	uint8_t cmf = source[0], flg = source[1];
	if ((cmf & 0x0F) != 8 || ((cmf * 256 + flg) % 31) != 0) return Z_DATA_ERROR;
	if (flg & 0x20) return Z_NEED_DICT;
	Inflater inf;
	inf.in = source + 2; inf.inLen = sourceLen - 2 - 4; inf.inPos = 0;
	inf.out = dest; inf.outCap = *destLen; inf.outPos = 0;
	inf.bitBuf = 0; inf.bitCnt = 0; inf.error = false;
	if (!inf.run()) return inf.overflow ? Z_BUF_ERROR : Z_DATA_ERROR;
	const uint8_t *t = source + sourceLen - 4;
	uint32_t want = ((uint32_t)t[0] << 24) | ((uint32_t)t[1] << 16) | ((uint32_t)t[2] << 8) | t[3];
	if (want != (uint32_t)z_adler32(1, dest, (unsigned)inf.outPos)) return Z_DATA_ERROR;
	*destLen = (uLongf)inf.outPos;
	return Z_OK;
}

extern "C" int z_inflate_raw(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen)
{
	Inflater inf;
	inf.in = source; inf.inLen = sourceLen; inf.inPos = 0;
	inf.out = dest; inf.outCap = *destLen; inf.outPos = 0;
	inf.bitBuf = 0; inf.bitCnt = 0; inf.error = false;
	if (!inf.run()) return inf.overflow ? Z_BUF_ERROR : Z_DATA_ERROR;
	*destLen = (uLongf)inf.outPos;
	return Z_OK;
}

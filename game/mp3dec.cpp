/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	mp3dec.cpp: MPEG-1/2/2.5 Layer III decoder written for this port from
**	ISO/IEC 11172-3 and 13818-3. The format's constant tables live in
**	mp3dec_tables.h; everything else is implemented here:
**	  frame sync -> side info -> bit reservoir -> scalefactors -> Huffman
**	  -> requantisation -> stereo (M/S, intensity) -> reorder -> alias
**	  reduction -> IMDCT + overlap -> frequency inversion -> polyphase
**	  synthesis.
*/
#include "mp3dec.h"
#include "mp3dec_tables.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace PortAudio {

namespace {

using namespace PortMp3;

const double kPi = 3.14159265358979323846;

// ------------------------------------------------------------------ MSB-first bit reader
class BitReader {
	const uint8_t *m_d;
	size_t m_bits, m_pos = 0;
public:
	BitReader(const uint8_t *d, size_t bytes) : m_d(d), m_bits(bytes * 8) {}
	size_t pos() const { return m_pos; }
	void setPos(size_t p) { m_pos = p; }
	size_t size() const { return m_bits; }
	inline int bit()
	{
		if (m_pos >= m_bits) { ++m_pos; return 0; }
		int b = (m_d[m_pos >> 3] >> (7 - (m_pos & 7))) & 1;
		++m_pos;
		return b;
	}
	inline uint32_t get(int n)
	{
		uint32_t v = 0;
		for (int i = 0; i < n; ++i) v = (v << 1) | (uint32_t)bit();
		return v;
	}
};

// ------------------------------------------------------------------ Huffman trees
// node[i] = child index (>0) or leaf (-(symbol+1)); root at 0, children stored in pairs.
struct Tree {
	std::vector<int32_t> n;	// pairs: n[2k] for bit 0, n[2k+1] for bit 1
	void insert(uint32_t code, int len, int sym)
	{
		if (n.empty()) n.assign(2, 0);
		int node = 0;
		for (int i = len - 1; i >= 0; --i) {
			int b = (code >> i) & 1;
			size_t slot = (size_t)(2 * node + b);
			if (i == 0) { n[slot] = -(sym + 1); break; }
			if (n[slot] <= 0) {
				n[slot] = (int)(n.size() / 2);
				n.push_back(0); n.push_back(0);
			}
			node = n[slot];
		}
	}
	inline int decode(BitReader &br) const
	{
		int node = 0;
		for (int guard = 0; guard < 32; ++guard) {
			int v = n[(size_t)(2 * node + br.bit())];
			if (v < 0) return -v - 1;
			if (v == 0) return 0;	// invalid code
			node = v;
		}
		return 0;
	}
};

struct Tables {
	Tree big[16];		// indexed by kHuffData[table][0]
	Tree quad[2];
	float pow43[8207];
	float cos36[18][36];	// long IMDCT
	float cos12[6][12];		// short IMDCT
	float win[4][36];		// block types 0, 1, 3 (index 3), short (index 2: 12 taps)
	float aliasCs[8], aliasCa[8];
	float synthN[64][32];
	float D[512];
	float isRatioL[16], isRatioR[16];	// MPEG-1 intensity (is_pos 0..6)
	float lsfIs[2][32];					// MPEG-2 intensity factor io^k

	Tables()
	{
		const uint8_t *lens = kHuffLens, *syms = kHuffSyms;
		for (int t = 0; t < 15; ++t) {
			int count = kHuffSizesMinus1[t] + 1;
			uint64_t code = 0;	// 32-bit left-aligned running code
			for (int j = 0; j < count; ++j) {
				int l = lens[j];
				big[t + 1].insert((uint32_t)(code >> (32 - l)), l, syms[j]);
				code += 1ull << (32 - l);
			}
			lens += count; syms += count;
		}
		for (int q = 0; q < 2; ++q)
			for (int s = 0; s < 16; ++s) quad[q].insert(kQuadCodes[q][s], kQuadBits[q][s], s);
		for (int i = 0; i < 8207; ++i) pow43[i] = (float)pow((double)i, 4.0 / 3.0);
		for (int k = 0; k < 18; ++k)
			for (int i = 0; i < 36; ++i) cos36[k][i] = (float)cos(kPi / 72.0 * (2 * i + 1 + 18) * (2 * k + 1));
		for (int k = 0; k < 6; ++k)
			for (int i = 0; i < 12; ++i) cos12[k][i] = (float)cos(kPi / 24.0 * (2 * i + 1 + 6) * (2 * k + 1));
		for (int i = 0; i < 36; ++i) win[0][i] = (float)sin(kPi / 36.0 * (i + 0.5));
		for (int i = 0; i < 36; ++i) {
			double v;
			if (i < 18) v = sin(kPi / 36.0 * (i + 0.5));
			else if (i < 24) v = 1.0;
			else if (i < 30) v = sin(kPi / 12.0 * (i - 18 + 0.5));
			else v = 0.0;
			win[1][i] = (float)v;
		}
		for (int i = 0; i < 12; ++i) win[2][i] = (float)sin(kPi / 12.0 * (i + 0.5));
		for (int i = 0; i < 36; ++i) {
			double v;
			if (i < 6) v = 0.0;
			else if (i < 12) v = sin(kPi / 12.0 * (i - 6 + 0.5));
			else if (i < 18) v = 1.0;
			else v = sin(kPi / 36.0 * (i + 0.5));
			win[3][i] = (float)v;
		}
		static const double ci[8] = { -0.6, -0.535, -0.33, -0.185, -0.095, -0.041, -0.0142, -0.0037 };
		for (int i = 0; i < 8; ++i) {
			double sq = sqrt(1.0 + ci[i] * ci[i]);
			aliasCs[i] = (float)(1.0 / sq);
			aliasCa[i] = (float)(ci[i] / sq);
		}
		for (int i = 0; i < 64; ++i)
			for (int k = 0; k < 32; ++k) synthN[i][k] = (float)cos((16 + i) * (2 * k + 1) * kPi / 64.0);
		// synthesis window D[i] = 32 * C[i]; the published half table is C * 2^21
		for (int i = 0; i <= 256; ++i) {
			double v = kEnWindow[i] / 65536.0;
			D[i] = (float)v;
			if (i && i < 256) D[512 - i] = (float)((i & 63) ? -v : v);
		}
		for (int p = 0; p < 7; ++p) {
			double t = tan(p * kPi / 12.0);
			isRatioL[p] = (float)(t / (1.0 + t));
			isRatioR[p] = (float)(1.0 / (1.0 + t));
		}
		// p = 6: tan(pi/2) -> all left
		isRatioL[6] = 1.0f; isRatioR[6] = 0.0f;
		for (int s = 0; s < 2; ++s)
			for (int k = 0; k < 32; ++k) lsfIs[s][k] = (float)pow(s ? 0.70710678118654752 : 0.84089641525371454, (double)k);
	}
};

const Tables &T()
{
	static Tables t;
	return t;
}

// ------------------------------------------------------------------ frame header
struct Header {
	int version = 0;	// 1 = MPEG-1, 2 = MPEG-2, 3 = MPEG-2.5
	int layer = 0;
	bool crc = false;
	int bitrate = 0, sampleRate = 0, sri = 0;
	int padding = 0, mode = 0, modeExt = 0;
	int channels = 0, granules = 0;
	int frameBytes = 0;
};

bool parseHeader(const uint8_t *p, Header &h)
{
	if (p[0] != 0xFF || (p[1] & 0xE0) != 0xE0) return false;
	int ver = (p[1] >> 3) & 3;	// 0 = 2.5, 1 reserved, 2 = MPEG-2, 3 = MPEG-1
	int layer = 4 - ((p[1] >> 1) & 3);
	if (ver == 1 || layer != 3) return false;
	h.version = ver == 3 ? 1 : ver == 2 ? 2 : 3;
	h.layer = layer;
	h.crc = !(p[1] & 1);
	int bri = (p[2] >> 4) & 15, sfi = (p[2] >> 2) & 3;
	if (bri == 0 || bri == 15 || sfi == 3) return false;	// free format unsupported
	static const int br1[15] = { 0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320 };
	static const int br2[15] = { 0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160 };
	static const int sr[3] = { 44100, 48000, 32000 };
	h.bitrate = (h.version == 1 ? br1 : br2)[bri];
	h.sampleRate = sr[sfi] >> (h.version - 1);
	h.sri = (h.version - 1) * 3 + sfi;
	h.padding = (p[2] >> 1) & 1;
	h.mode = (p[3] >> 6) & 3;
	h.modeExt = (p[3] >> 4) & 3;
	h.channels = h.mode == 3 ? 1 : 2;
	h.granules = h.version == 1 ? 2 : 1;
	h.frameBytes = (h.version == 1 ? 144 : 72) * h.bitrate * 1000 / h.sampleRate + h.padding;
	return h.frameBytes > 4;
}

struct Granule {
	int part23 = 0, bigValues = 0, globalGain = 0, sfCompress = 0;
	bool ws = false, mixed = false;
	int blockType = 0;
	int table[3] = { 0 }, subGain[3] = { 0 };
	int region0 = 0, region1 = 0;
	int preflag = 0, sfScale = 0, count1Table = 0;
};

struct SideInfo {
	int mainDataBegin = 0;
	int scfsi[2][4] = { { 0 } };
	Granule gr[2][2];
};

inline uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

// ------------------------------------------------------------------ decoder
class Mp3Decoder : public Decoder {
public:
	bool open(std::unique_ptr<Source> src);
	int sampleRate() const override { return m_rate; }
	int channels() const override { return m_channels; }
	long long totalFrames() const override { return m_total; }
	int read(int16_t *out, int frames) override;
	bool rewind() override;

private:
	bool fill(size_t need);
	bool nextFrame();
	void decodeFrame(const uint8_t *frame, const Header &h);
	void decodeGranule(BitReader &br, const Header &h, const SideInfo &si, int gr, bool valid);
	void readScalefactorsMpeg1(BitReader &br, const Granule &g, int ch, int gr, const SideInfo &si);
	void readScalefactorsLsf(BitReader &br, const Granule &g, int ch, bool intensityRight);
	void huffman(BitReader &br, const Granule &g, const Header &h, size_t end, int ch);
	void requantize(const Granule &g, const Header &h, int ch);
	void stereo(const Header &h, const Granule &g0, const Granule &g1);
	void hybridAndSynth(const Granule &g, const Header &h, int ch, float *pcm);

	std::unique_ptr<Source> m_src;
	std::vector<uint8_t> m_buf;
	size_t m_bufPos = 0, m_bufEnd = 0, m_fileOffset = 0;	// m_fileOffset = file position of m_buf[0]
	bool m_eof = false;
	size_t m_audioStart = 0;
	Header m_first;
	int m_rate = 0, m_channels = 0;
	long long m_total = -1;
	long long m_skipStart = 0, m_produced = 0;	// gapless trimming
	long long m_skipLeft = 0;
	bool m_gapless = false, m_enforceTotal = false;
	int m_flushFrames = 1, m_flushLeft = 0;

	std::vector<uint8_t> m_reservoir;
	std::vector<int16_t> m_pcm;
	size_t m_pcmPos = 0;

	// per granule work
	int m_is[2][576];
	int m_nonzero[2];
	float m_xr[2][576];
	int m_sfL[2][23];
	int m_sfS[2][13][3];
	int m_maxL[2][23];			// LSF intensity: illegal position per band
	int m_maxS[2][13][3];
	bool m_lsfIntensityScale = false;
	float m_overlap[2][32][18];
	float m_V[2][1024];
	int m_vOff[2] = { 0, 0 };
	std::vector<int> m_bandL, m_bandS;	// cumulative boundaries for current sri
	int m_bandSri = -1;
	void setBands(int sri)
	{
		if (sri == m_bandSri) return;
		m_bandSri = sri;
		m_bandL.assign(23, 0);
		m_bandS.assign(14, 0);
		for (int i = 0; i < 22; ++i) m_bandL[(size_t)i + 1] = m_bandL[(size_t)i] + kBandLong[sri][i];
		for (int i = 0; i < 13; ++i) m_bandS[(size_t)i + 1] = m_bandS[(size_t)i] + kBandShort[sri][i];
	}
	void resetState()
	{
		memset(m_overlap, 0, sizeof(m_overlap));
		memset(m_V, 0, sizeof(m_V));
		m_vOff[0] = m_vOff[1] = 0;
		m_reservoir.clear();
		m_pcm.clear();
		m_pcmPos = 0;
		m_produced = 0;
		m_skipLeft = m_skipStart;
		m_flushLeft = m_flushFrames;
		memset(m_sfL, 0, sizeof(m_sfL));
		memset(m_sfS, 0, sizeof(m_sfS));
	}
};

bool Mp3Decoder::fill(size_t need)
{
	if (m_bufEnd - m_bufPos >= need) return true;
	if (m_bufPos > 0) {
		memmove(m_buf.data(), m_buf.data() + m_bufPos, m_bufEnd - m_bufPos);
		m_fileOffset += m_bufPos;
		m_bufEnd -= m_bufPos;
		m_bufPos = 0;
	}
	if (m_buf.size() < need + 16384) m_buf.resize(need + 16384);
	while (!m_eof && m_bufEnd < need) {
		size_t got = m_src->read(m_buf.data() + m_bufEnd, m_buf.size() - m_bufEnd);
		if (!got) m_eof = true;
		m_bufEnd += got;
	}
	return m_bufEnd - m_bufPos >= need;
}

bool Mp3Decoder::open(std::unique_ptr<Source> src)
{
	m_src = std::move(src);
	if (!m_src->seek(0)) return false;
	m_buf.resize(65536);
	m_bufPos = m_bufEnd = m_fileOffset = 0;
	m_eof = false;
	if (!fill(10)) return false;
	// ID3v2
	if (!memcmp(m_buf.data(), "ID3", 3)) {
		const uint8_t *p = m_buf.data();
		size_t size = ((size_t)(p[6] & 0x7F) << 21) | ((size_t)(p[7] & 0x7F) << 14) | ((size_t)(p[8] & 0x7F) << 7) | (p[9] & 0x7F);
		size += 10 + ((p[5] & 0x10) ? 10 : 0);
		if (!m_src->seek(size)) return false;
		m_bufPos = m_bufEnd = 0; m_fileOffset = size; m_eof = false;
	}
	// first frame: require two consecutive valid headers within the first 64 KB
	for (size_t scanned = 0; scanned < 65536; ++scanned) {
		if (!fill(4)) return false;
		Header h;
		if (parseHeader(m_buf.data() + m_bufPos, h)) {
			if (fill((size_t)h.frameBytes + 4)) {
				Header h2;
				const uint8_t *n = m_buf.data() + m_bufPos + h.frameBytes;
				if (parseHeader(n, h2) && h2.sampleRate == h.sampleRate && h2.version == h.version) { m_first = h; break; }
			} else if (scanned == 0) { m_first = h; break; }	// single-frame file
		}
		m_bufPos++;
		if (scanned == 65535) return false;
	}
	if (!m_first.frameBytes) return false;
	m_rate = m_first.sampleRate;
	m_channels = m_first.channels;
	m_audioStart = m_fileOffset + m_bufPos;
	setBands(m_first.sri);

	// Xing / Info / LAME header in the first frame
	const uint8_t *f = m_buf.data() + m_bufPos;
	int siLen = m_first.version == 1 ? (m_first.channels == 1 ? 17 : 32) : (m_first.channels == 1 ? 9 : 17);
	size_t xo = 4 + (size_t)siLen;
	const int spf = 576 * m_first.granules;
	auto isTag = [&](size_t o) { return (size_t)m_first.frameBytes >= o + 8 && (!memcmp(f + o, "Xing", 4) || !memcmp(f + o, "Info", 4)); };
	if (!isTag(xo) && m_first.crc && isTag(xo + 2)) xo += 2;	// encoders differ on whether the tag frame's CRC field is counted
	m_skipStart = 529;	// decoder (synthesis) delay; flushed again at the end
	m_flushFrames = 1;
	m_enforceTotal = false;
	if (isTag(xo)) {
		uint32_t flags = be32(f + xo + 4);
		size_t p = xo + 8;
		uint32_t frames = 0;
		if (flags & 1) { frames = be32(f + p); p += 4; }
		if (flags & 2) p += 4;
		if (flags & 4) p += 100;
		if (flags & 8) p += 4;
		long long delay = 0, padding = 0;
		if (p + 24 <= (size_t)m_first.frameBytes && (!memcmp(f + p, "LAME", 4) || !memcmp(f + p, "Lavc", 4) || !memcmp(f + p, "Lavf", 4))) {
			const uint8_t *d = f + p + 21;
			delay = (d[0] << 4) | (d[1] >> 4);
			padding = ((d[1] & 15) << 8) | d[2];
			m_skipStart = delay + 529;	// encoder delay + decoder (synthesis) delay
			m_gapless = true;
		}
		if (frames) {
			m_total = (long long)frames * spf - (m_gapless ? delay + padding : 0);
			m_enforceTotal = m_gapless;
		}
		m_audioStart += (size_t)m_first.frameBytes;	// the tag frame carries no audio
	} else {
		size_t fileSize = m_src->size();
		if (fileSize > m_audioStart) m_total = (long long)((fileSize - m_audioStart) / (size_t)m_first.frameBytes) * spf;
	}
	return rewind();
}

bool Mp3Decoder::rewind()
{
	if (!m_src->seek(m_audioStart)) return false;
	m_bufPos = m_bufEnd = 0;
	m_fileOffset = m_audioStart;
	m_eof = false;
	resetState();
	return true;
}

bool Mp3Decoder::nextFrame()
{
	for (int resync = 0; resync < 1 << 20; ++resync) {
		if (!fill(4)) return false;
		Header h;
		const uint8_t *p = m_buf.data() + m_bufPos;
		if (parseHeader(p, h) && h.sampleRate == m_first.sampleRate && h.version == m_first.version && h.channels == m_first.channels) {
			if (!fill((size_t)h.frameBytes)) return false;
			decodeFrame(m_buf.data() + m_bufPos, h);
			m_bufPos += (size_t)h.frameBytes;
			return true;
		}
		if (p[0] == 'T' && p[1] == 'A' && p[2] == 'G') return false;	// ID3v1 at the end
		m_bufPos++;
	}
	return false;
}

int Mp3Decoder::read(int16_t *out, int frames)
{
	int done = 0;
	const int ch = m_channels;
	while (done < frames) {
		if (m_pcmPos >= m_pcm.size()) {
			m_pcm.clear(); m_pcmPos = 0;
			if (m_enforceTotal && m_produced >= m_total) break;
			if (!nextFrame()) {
				// end of data: run the synthesis on silence once to emit the delayed tail
				if (m_flushLeft <= 0) break;
				--m_flushLeft;
				SideInfo si;
				BitReader none(nullptr, 0);
				for (int gr = 0; gr < m_first.granules; ++gr) decodeGranule(none, m_first, si, gr, false);
				if (m_pcm.size() > 529 * (size_t)ch) m_pcm.resize(529 * (size_t)ch);	// only the delayed tail
			}
			// gapless trimming
			size_t avail = m_pcm.size() / (size_t)ch;
			if (m_skipLeft > 0) {
				size_t s = (size_t)std::min<long long>(m_skipLeft, (long long)avail);
				m_pcmPos = s * (size_t)ch;
				m_skipLeft -= (long long)s;
			}
			continue;
		}
		size_t avail = (m_pcm.size() - m_pcmPos) / (size_t)ch;
		size_t n = std::min<size_t>(avail, (size_t)(frames - done));
		if (m_enforceTotal) n = (size_t)std::min<long long>((long long)n, m_total - m_produced);
		if (!n) { m_pcmPos = m_pcm.size(); if (m_enforceTotal && m_produced >= m_total) break; continue; }
		memcpy(out + (size_t)done * ch, m_pcm.data() + m_pcmPos, n * (size_t)ch * sizeof(int16_t));
		m_pcmPos += n * (size_t)ch;
		done += (int)n;
		m_produced += (long long)n;
	}
	return done;
}

void Mp3Decoder::decodeFrame(const uint8_t *frame, const Header &h)
{
	setBands(h.sri);
	const int nch = h.channels;
	size_t off = 4 + (h.crc ? 2 : 0);
	int siLen = h.version == 1 ? (nch == 1 ? 17 : 32) : (nch == 1 ? 9 : 17);
	if ((size_t)h.frameBytes < off + (size_t)siLen) return;
	SideInfo si;
	{
		BitReader br(frame + off, (size_t)siLen);
		if (h.version == 1) {
			si.mainDataBegin = (int)br.get(9);
			br.get(nch == 1 ? 5 : 3);
			for (int ch = 0; ch < nch; ++ch)
				for (int b = 0; b < 4; ++b) si.scfsi[ch][b] = (int)br.get(1);
		} else {
			si.mainDataBegin = (int)br.get(8);
			br.get(nch == 1 ? 1 : 2);
		}
		for (int gr = 0; gr < h.granules; ++gr)
			for (int ch = 0; ch < nch; ++ch) {
				Granule &g = si.gr[gr][ch];
				g.part23 = (int)br.get(12);
				g.bigValues = std::min(288, (int)br.get(9));
				g.globalGain = (int)br.get(8);
				g.sfCompress = (int)br.get(h.version == 1 ? 4 : 9);
				g.ws = br.get(1) != 0;
				if (g.ws) {
					g.blockType = (int)br.get(2);
					g.mixed = br.get(1) != 0;
					for (int r = 0; r < 2; ++r) g.table[r] = (int)br.get(5);
					for (int w = 0; w < 3; ++w) g.subGain[w] = (int)br.get(3);
					if (g.blockType == 0) g.blockType = 1;	// invalid stream; treat as start block
					g.region0 = 7; g.region1 = 36;
				} else {
					for (int r = 0; r < 3; ++r) g.table[r] = (int)br.get(5);
					g.region0 = (int)br.get(4);
					g.region1 = (int)br.get(3);
				}
				if (h.version == 1) g.preflag = (int)br.get(1);
				g.sfScale = (int)br.get(1);
				g.count1Table = (int)br.get(1);
			}
	}
	// main data with the bit reservoir
	const uint8_t *md = frame + off + siLen;
	size_t mdLen = (size_t)h.frameBytes - off - (size_t)siLen;
	bool valid = (size_t)si.mainDataBegin <= m_reservoir.size();
	std::vector<uint8_t> main;
	if (valid) main.assign(m_reservoir.end() - si.mainDataBegin, m_reservoir.end());
	main.insert(main.end(), md, md + mdLen);
	m_reservoir.insert(m_reservoir.end(), md, md + mdLen);
	if (m_reservoir.size() > 4096) m_reservoir.erase(m_reservoir.begin(), m_reservoir.end() - 2048);

	BitReader br(main.data(), main.size());
	for (int gr = 0; gr < h.granules; ++gr) decodeGranule(br, h, si, gr, valid);
}

void Mp3Decoder::readScalefactorsMpeg1(BitReader &br, const Granule &g, int ch, int gr, const SideInfo &si)
{
	int slen1 = kSlen[0][g.sfCompress], slen2 = kSlen[1][g.sfCompress];
	if (g.ws && g.blockType == 2) {
		if (g.mixed) {
			for (int sfb = 0; sfb < 8; ++sfb) m_sfL[ch][sfb] = (int)br.get(slen1);
			for (int sfb = 3; sfb < 12; ++sfb)
				for (int w = 0; w < 3; ++w) m_sfS[ch][sfb][w] = (int)br.get(sfb < 6 ? slen1 : slen2);
		} else {
			for (int sfb = 0; sfb < 12; ++sfb)
				for (int w = 0; w < 3; ++w) m_sfS[ch][sfb][w] = (int)br.get(sfb < 6 ? slen1 : slen2);
		}
		for (int w = 0; w < 3; ++w) m_sfS[ch][12][w] = 0;
	} else {
		static const int groups[5] = { 0, 6, 11, 16, 21 };
		for (int gi = 0; gi < 4; ++gi) {
			if (gr == 1 && si.scfsi[ch][gi]) continue;	// reuse granule 0
			for (int sfb = groups[gi]; sfb < groups[gi + 1]; ++sfb) m_sfL[ch][sfb] = (int)br.get(gi < 2 ? slen1 : slen2);
		}
		m_sfL[ch][21] = 0;
	}
}

void Mp3Decoder::readScalefactorsLsf(BitReader &br, const Granule &g, int ch, bool intensityRight)
{
	int slen[4] = { 0, 0, 0, 0 }, tindex;
	int sfc = g.sfCompress;
	if (!intensityRight) {
		if (sfc < 400) { slen[0] = (sfc >> 4) / 5; slen[1] = (sfc >> 4) % 5; slen[2] = (sfc & 15) >> 2; slen[3] = sfc & 3; tindex = 0; }
		else if (sfc < 500) { sfc -= 400; slen[0] = (sfc >> 2) / 5; slen[1] = (sfc >> 2) % 5; slen[2] = sfc & 3; tindex = 1; }
		else { sfc -= 500; slen[0] = sfc / 3; slen[1] = sfc % 3; tindex = 2; }
	} else {
		m_lsfIntensityScale = (sfc & 1) != 0;
		sfc >>= 1;
		if (sfc < 180) { slen[0] = sfc / 36; slen[1] = (sfc % 36) / 6; slen[2] = sfc % 6; tindex = 3; }
		else if (sfc < 244) { sfc -= 180; slen[0] = (sfc & 63) >> 4; slen[1] = (sfc & 15) >> 2; slen[2] = sfc & 3; tindex = 4; }
		else { sfc -= 244; slen[0] = sfc / 3; slen[1] = sfc % 3; tindex = 5; }
	}
	int bt = (g.ws && g.blockType == 2) ? (g.mixed ? 2 : 1) : 0;
	const uint8_t *nr = kLsfNsf[tindex][bt];
	// flatten the scalefactor sequence
	int vals[64], maxv[64], n = 0;
	for (int k = 0; k < 4; ++k)
		for (int i = 0; i < nr[k]; ++i) { vals[n] = (int)br.get(slen[k]); maxv[n] = (1 << slen[k]) - 1; ++n; }
	int idx = 0;
	auto next = [&](int &v, int &mx) { if (idx < n) { v = vals[idx]; mx = maxv[idx]; ++idx; } else { v = 0; mx = 0; } };
	if (bt == 0) {
		for (int sfb = 0; sfb < 21; ++sfb) next(m_sfL[ch][sfb], m_maxL[ch][sfb]);
		m_sfL[ch][21] = 0; m_maxL[ch][21] = m_maxL[ch][20];
	} else {
		int startS = 0;
		if (bt == 2) { for (int sfb = 0; sfb < 6; ++sfb) next(m_sfL[ch][sfb], m_maxL[ch][sfb]); startS = 3; }
		for (int sfb = startS; sfb < 12; ++sfb)
			for (int w = 0; w < 3; ++w) next(m_sfS[ch][sfb][w], m_maxS[ch][sfb][w]);
		for (int w = 0; w < 3; ++w) { m_sfS[ch][12][w] = 0; m_maxS[ch][12][w] = m_maxS[ch][11][w]; }
	}
}

void Mp3Decoder::huffman(BitReader &br, const Granule &g, const Header &h, size_t end, int ch)
{
	const Tables &t = T();
	int *is = m_is[ch];
	memset(is, 0, sizeof(int) * 576);
	int bigEnd = g.bigValues * 2;
	int r0, r1;
	if (g.ws) {
		if (g.blockType == 2 && !g.mixed) r0 = h.sri == 8 ? 72 : 36;
		else r0 = m_bandL[8];
		r1 = 576;
	} else {
		r0 = m_bandL[(size_t)std::min(g.region0 + 1, 22)];
		r1 = m_bandL[(size_t)std::min(g.region0 + g.region1 + 2, 22)];
	}
	r0 = std::min(r0, bigEnd); r1 = std::min(r1, bigEnd);
	int i = 0;
	for (int region = 0; region < 3; ++region) {
		int stop = region == 0 ? r0 : region == 1 ? r1 : bigEnd;
		int tab = g.table[region];
		int tree = kHuffData[tab][0], linbits = kHuffData[tab][1];
		for (; i < stop; i += 2) {
			if (!tree) { is[i] = is[i + 1] = 0; continue; }
			int sym = t.big[tree].decode(br);
			int x = sym >> 4, y = sym & 15;
			if (linbits && x == 15) x += (int)br.get(linbits);
			if (x && br.bit()) x = -x;
			if (linbits && y == 15) y += (int)br.get(linbits);
			if (y && br.bit()) y = -y;
			is[i] = x; is[i + 1] = y;
		}
	}
	// count1 region
	const Tree &q = t.quad[g.count1Table];
	while (i + 4 <= 576 && br.pos() < end) {
		size_t start = br.pos();
		int sym = q.decode(br);
		int v[4] = { (sym >> 3) & 1, (sym >> 2) & 1, (sym >> 1) & 1, sym & 1 };
		for (int k = 0; k < 4; ++k)
			if (v[k] && br.bit()) v[k] = -1;
		if (br.pos() > end) { br.setPos(start); break; }	// overrun: discard the last quadruple
		for (int k = 0; k < 4; ++k) is[i + k] = v[k];
		i += 4;
	}
	m_nonzero[ch] = i;
	while (m_nonzero[ch] > 0 && !is[m_nonzero[ch] - 1]) --m_nonzero[ch];
}

void Mp3Decoder::requantize(const Granule &g, const Header &h, int ch)
{
	const Tables &t = T();
	const int *is = m_is[ch];
	float *xr = m_xr[ch];
	const double base = 0.25 * (g.globalGain - 210);
	const double mul = 0.5 * (1 + g.sfScale);
	const bool lsf = h.version != 1;
	auto q = [&](int v, float scale) {
		if (!v) return 0.0f;
		int a = v < 0 ? -v : v;
		float m = (a < 8207 ? t.pow43[a] : (float)pow((double)a, 4.0 / 3.0)) * scale;
		return v < 0 ? -m : m;
	};
	auto longBands = [&](int fromSfb, int toSfb) {
		for (int sfb = fromSfb; sfb < toSfb; ++sfb) {
			int pre = g.preflag ? kPretab[1][sfb] : 0;
			float scale = (float)exp2(base - mul * (m_sfL[ch][sfb] + pre));
			for (int k = m_bandL[(size_t)sfb]; k < m_bandL[(size_t)sfb + 1]; ++k) xr[k] = q(is[k], scale);
		}
	};
	if (!(g.ws && g.blockType == 2)) { longBands(0, 22); return; }
	int pos = 0, startS = 0;
	if (g.mixed) {
		int nl = lsf ? 6 : 8;
		longBands(0, nl);
		pos = m_bandL[(size_t)nl];
		startS = 3;
	}
	for (int sfb = startS; sfb < 13; ++sfb) {
		int width = m_bandS[(size_t)sfb + 1] - m_bandS[(size_t)sfb];
		for (int w = 0; w < 3; ++w) {
			float scale = (float)exp2(base - 2.0 * g.subGain[w] - mul * m_sfS[ch][sfb][w]);
			for (int k = 0; k < width && pos < 576; ++k, ++pos) xr[pos] = q(is[pos], scale);
		}
	}
}

void Mp3Decoder::stereo(const Header &h, const Granule &g0, const Granule &g1)
{
	(void)g0;
	const Tables &t = T();
	const bool ms = (h.modeExt & 2) != 0, intensity = (h.modeExt & 1) != 0;
	const bool lsf = h.version != 1;
	float *L = m_xr[0], *R = m_xr[1];
	bool isLine[576];
	memset(isLine, 0, sizeof(isLine));
	auto applyIS = [&](int from, int to, int pos, int illegal) {
		if (pos == illegal) return;
		for (int k = from; k < to; ++k) {
			float v = L[k];
			if (!lsf) {
				if (pos > 6) return;
				L[k] = v * t.isRatioL[pos]; R[k] = v * t.isRatioR[pos];
			} else {
				int s = m_lsfIntensityScale ? 1 : 0;
				float kl = 1.0f, kr = 1.0f;
				if (pos & 1) kl = t.lsfIs[s][(pos + 1) >> 1];
				else if (pos) kr = t.lsfIs[s][pos >> 1];
				L[k] = v * kl; R[k] = v * kr;
			}
			isLine[k] = true;
		}
	};
	if (intensity) {
		const int *rq = m_is[1];
		if (!(g1.ws && g1.blockType == 2)) {
			// intensity coding starts at the first band above the last nonzero right-channel line
			int last = m_nonzero[1];
			int sfb = 0;
			while (sfb < 22 && m_bandL[(size_t)sfb] < last) ++sfb;
			for (; sfb < 22; ++sfb) {
				int b = sfb == 21 ? 20 : sfb;
				int pos = m_sfL[1][b];
				applyIS(m_bandL[(size_t)sfb], m_bandL[(size_t)sfb + 1], pos, lsf ? m_maxL[1][b] : 7);
			}
		} else {
			int startS = 0, longEnd = 0;
			if (g1.mixed) {
				int nl = lsf ? 6 : 8;
				longEnd = m_bandL[(size_t)nl];
				int last = 0;
				for (int k = 0; k < longEnd; ++k) if (rq[k]) last = k + 1;
				int sfb = 0;
				while (sfb < nl && m_bandL[(size_t)sfb] < last) ++sfb;
				for (; sfb < nl; ++sfb) applyIS(m_bandL[(size_t)sfb], m_bandL[(size_t)sfb + 1], m_sfL[1][sfb], lsf ? m_maxL[1][sfb] : 7);
				startS = 3;
			}
			// short part: per window, bands above the last nonzero band of that window
			int pos0 = longEnd;
			int start[13][3];
			for (int sfb = startS, p = pos0; sfb < 13; ++sfb) {
				int width = m_bandS[(size_t)sfb + 1] - m_bandS[(size_t)sfb];
				for (int w = 0; w < 3; ++w) { start[sfb][w] = p; p += width; }
			}
			for (int w = 0; w < 3; ++w) {
				int lastSfb = startS - 1;
				for (int sfb = startS; sfb < 13; ++sfb) {
					int width = m_bandS[(size_t)sfb + 1] - m_bandS[(size_t)sfb];
					for (int k = 0; k < width; ++k)
						if (start[sfb][w] + k < 576 && rq[start[sfb][w] + k]) { lastSfb = sfb; break; }
				}
				for (int sfb = lastSfb + 1; sfb < 13; ++sfb) {
					int b = sfb == 12 ? 11 : sfb;
					int width = m_bandS[(size_t)sfb + 1] - m_bandS[(size_t)sfb];
					int from = start[sfb][w], to = std::min(576, from + width);
					applyIS(from, to, m_sfS[1][b][w], lsf ? m_maxS[1][b][w] : 7);
				}
			}
		}
	}
	if (ms) {
		const float r = 0.70710678118654752f;
		for (int k = 0; k < 576; ++k) {
			if (isLine[k]) continue;
			float m = L[k], s = R[k];
			L[k] = (m + s) * r;
			R[k] = (m - s) * r;
		}
	}
}

void Mp3Decoder::hybridAndSynth(const Granule &g, const Header &h, int ch, float *pcm)
{
	const Tables &t = T();
	(void)h;
	float *xr = m_xr[ch];
	const bool shortBlocks = g.ws && g.blockType == 2;
	const int longSb = shortBlocks ? (g.mixed ? 2 : 0) : 32;
	float re[576];
	// reorder short blocks: window-major within each band -> [sb][window][6]
	if (shortBlocks) {
		memcpy(re, xr, sizeof(float) * 576);
		int startS = g.mixed ? 3 : 0;
		int pos = g.mixed ? m_bandS[3] * 3 : 0;	// short part starts after the long bands
		for (int sfb = startS; sfb < 13; ++sfb) {
			int width = m_bandS[(size_t)sfb + 1] - m_bandS[(size_t)sfb];
			for (int w = 0; w < 3; ++w)
				for (int k = 0; k < width; ++k, ++pos) {
					if (pos >= 576) break;
					int f = m_bandS[(size_t)sfb] + k;	// frequency within the window
					int sb = f / 6, j = f % 6;
					re[sb * 18 + w * 6 + j] = xr[pos];
				}
		}
		memcpy(xr, re, sizeof(float) * 576);
	}
	// alias reduction between long subbands
	int aliasLimit = shortBlocks ? (g.mixed ? 1 : 0) : 31;
	for (int sb = 1; sb <= aliasLimit; ++sb) {
		for (int i = 0; i < 8; ++i) {
			float &lo = xr[18 * sb - 1 - i], &hi = xr[18 * sb + i];
			float a = lo, b = hi;
			lo = a * t.aliasCs[i] - b * t.aliasCa[i];
			hi = b * t.aliasCs[i] + a * t.aliasCa[i];
		}
	}
	// IMDCT + overlap-add + frequency inversion -> subband samples
	float sbs[18][32];
	for (int sb = 0; sb < 32; ++sb) {
		float z[36];
		const float *X = xr + 18 * sb;
		if (sb < longSb) {
			int bt = shortBlocks ? 0 : g.blockType;
			const float *w = t.win[bt == 3 ? 3 : bt == 1 ? 1 : 0];
			bool zero = true;
			for (int k = 0; k < 18; ++k) if (X[k] != 0.0f) { zero = false; break; }
			if (zero) memset(z, 0, sizeof(z));
			else
				for (int i = 0; i < 36; ++i) {
					float s = 0;
					for (int k = 0; k < 18; ++k) s += X[k] * t.cos36[k][i];
					z[i] = s * w[i];
				}
		} else {
			memset(z, 0, sizeof(z));
			for (int w = 0; w < 3; ++w) {
				const float *Y = X + 6 * w;
				for (int i = 0; i < 12; ++i) {
					float s = 0;
					for (int k = 0; k < 6; ++k) s += Y[k] * t.cos12[k][i];
					z[6 + 6 * w + i] += s * t.win[2][i];
				}
			}
		}
		float *ov = m_overlap[ch][sb];
		for (int i = 0; i < 18; ++i) {
			float v = z[i] + ov[i];
			ov[i] = z[i + 18];
			if ((sb & 1) && (i & 1)) v = -v;
			sbs[i][sb] = v;
		}
	}
	// polyphase synthesis
	float *V = m_V[ch];
	for (int s = 0; s < 18; ++s) {
		m_vOff[ch] = (m_vOff[ch] - 64) & 1023;
		float *v = V + m_vOff[ch];
		const float *S = sbs[s];
		for (int i = 0; i < 64; ++i) {
			float acc = 0;
			const float *n = t.synthN[i];
			for (int k = 0; k < 32; ++k) acc += n[k] * S[k];
			v[i] = acc;
		}
		for (int j = 0; j < 32; ++j) {
			float acc = 0;
			for (int i = 0; i < 8; ++i) {
				int base = m_vOff[ch] + i * 128;
				acc += V[(base + j) & 1023] * t.D[i * 64 + j];
				acc += V[(base + 96 + j) & 1023] * t.D[i * 64 + 32 + j];
			}
			pcm[s * 32 + j] = acc;
		}
	}
}

void Mp3Decoder::decodeGranule(BitReader &br, const Header &h, const SideInfo &si, int gr, bool valid)
{
	const int nch = h.channels;
	for (int ch = 0; ch < nch; ++ch) {
		const Granule &g = si.gr[gr][ch];
		if (!valid) { memset(m_xr[ch], 0, sizeof(m_xr[ch])); memset(m_is[ch], 0, sizeof(m_is[ch])); m_nonzero[ch] = 0; continue; }
		size_t part2Start = br.pos();
		if (h.version == 1) readScalefactorsMpeg1(br, g, ch, gr, si);
		else readScalefactorsLsf(br, g, ch, ch == 1 && (h.modeExt & 1));
		if (h.version != 1 && g.sfCompress >= 500 && !(ch == 1 && (h.modeExt & 1)) && !(g.ws && g.blockType == 2)) {
			Granule g2 = g; g2.preflag = 1;
			huffman(br, g2, h, part2Start + (size_t)g.part23, ch);
			requantize(g2, h, ch);
		} else {
			huffman(br, g, h, part2Start + (size_t)g.part23, ch);
			requantize(g, h, ch);
		}
		br.setPos(part2Start + (size_t)g.part23);
	}
	if (nch == 2 && h.mode == 1 && valid) stereo(h, si.gr[gr][0], si.gr[gr][1]);
	float pcm[2][576];
	for (int ch = 0; ch < nch; ++ch) hybridAndSynth(si.gr[gr][ch], h, ch, pcm[ch]);
	size_t base = m_pcm.size();
	m_pcm.resize(base + 576 * (size_t)nch);
	int16_t *o = m_pcm.data() + base;
	for (int i = 0; i < 576; ++i)
		for (int ch = 0; ch < nch; ++ch) {
			long v = lrintf(pcm[ch][i] * 32768.0f);
			*o++ = (int16_t)std::max(-32768L, std::min(32767L, v));
		}
}

} // namespace

std::unique_ptr<Decoder> OpenOwnMp3Decoder(std::unique_ptr<Source> source)
{
	auto d = std::make_unique<Mp3Decoder>();
	if (d->open(std::move(source))) return d;
	return nullptr;
}

} // namespace PortAudio

/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
*/
#include "audiodecode.h"
#include <algorithm>
#include <cstring>

namespace PortAudio {

std::unique_ptr<Decoder> OpenMp3Decoder(std::unique_ptr<Source> source);	// mp3.cpp

namespace {

class MemSource : public Source {
	const uint8_t *m_data; size_t m_size, m_pos = 0;
public:
	MemSource(const void *d, size_t n) : m_data((const uint8_t *)d), m_size(n) {}
	size_t read(void *dst, size_t bytes) override
	{
		size_t n = std::min(bytes, m_size - m_pos);
		memcpy(dst, m_data + m_pos, n); m_pos += n;
		return n;
	}
	bool seek(size_t off) override { if (off > m_size) return false; m_pos = off; return true; }
	size_t size() const override { return m_size; }
};

inline uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
inline uint32_t le32(const uint8_t *p) { return (uint32_t)(p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24)); }

const int kImaIndexTable[16] = { -1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8 };
const int kImaStepTable[89] = {
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107,
	118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
	1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894,
	6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

inline int16_t imaNibble(int nibble, int &pred, int &index)
{
	int step = kImaStepTable[index];
	int diff = step >> 3;
	if (nibble & 1) diff += step >> 2;
	if (nibble & 2) diff += step >> 1;
	if (nibble & 4) diff += step;
	if (nibble & 8) diff = -diff;
	pred += diff;
	if (pred > 32767) pred = 32767; else if (pred < -32768) pred = -32768;
	index += kImaIndexTable[nibble];
	if (index < 0) index = 0; else if (index > 88) index = 88;
	return (int16_t)pred;
}

// WAV decoder: whole-file or streamed through a Source.
class WavDecoder : public Decoder {
	std::unique_ptr<Source> m_src;
	WavInfo m_info;
	size_t m_dataOffset = 0;
	uint32_t m_framesDone = 0;
	std::vector<uint8_t> m_block;
	std::vector<int16_t> m_pcm;	// decoded ADPCM block
	size_t m_pcmPos = 0, m_pcmLen = 0;
public:
	bool open(std::unique_ptr<Source> src)
	{
		m_src = std::move(src);
		uint8_t hdr[12];
		if (m_src->read(hdr, 12) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) return false;
		size_t pos = 12;
		bool fmt = false;
		for (;;) {
			uint8_t ch[8];
			if (!m_src->seek(pos) || m_src->read(ch, 8) != 8) return false;
			uint32_t len = le32(ch + 4);
			if (!memcmp(ch, "fmt ", 4)) {
				uint8_t f[20] = { 0 };
				m_src->read(f, std::min<uint32_t>(len, 20));
				m_info.format = le16(f); m_info.channels = le16(f + 2); m_info.sampleRate = (int)le32(f + 4);
				m_info.blockAlign = le16(f + 12); m_info.bits = le16(f + 14);
				m_info.samplesPerBlock = len >= 20 ? le16(f + 18) : 0;
				fmt = true;
			} else if (!memcmp(ch, "data", 4)) {
				m_dataOffset = pos + 8;
				m_info.dataLen = (uint32_t)std::min<size_t>(len, m_src->size() > m_dataOffset ? m_src->size() - m_dataOffset : 0);
				break;
			}
			pos += 8 + len + (len & 1);
		}
		if (!fmt || m_info.channels < 1 || m_info.channels > 2 || m_info.sampleRate <= 0) return false;
		if (m_info.format == 1) {
			if (m_info.bits != 8 && m_info.bits != 16) return false;
			m_info.frames = m_info.dataLen / (uint32_t)(m_info.channels * m_info.bits / 8);
		} else if (m_info.format == 0x11) {
			if (m_info.blockAlign <= 4 * m_info.channels) return false;
			if (!m_info.samplesPerBlock) m_info.samplesPerBlock = (m_info.blockAlign - 4 * m_info.channels) * 8 / (4 * m_info.channels) + 1;
			uint32_t blocks = m_info.dataLen / (uint32_t)m_info.blockAlign;
			m_info.frames = blocks * (uint32_t)m_info.samplesPerBlock;
			m_block.resize((size_t)m_info.blockAlign);
			m_pcm.resize((size_t)m_info.samplesPerBlock * m_info.channels);
		} else {
			return false;
		}
		return rewind();
	}
	int sampleRate() const override { return m_info.sampleRate; }
	int channels() const override { return m_info.channels; }
	long long totalFrames() const override { return m_info.frames; }
	bool rewind() override { m_framesDone = 0; m_pcmPos = m_pcmLen = 0; return m_src->seek(m_dataOffset); }
	int read(int16_t *out, int frames) override
	{
		const int ch = m_info.channels;
		int done = 0;
		if (m_info.format == 1) {
			const int bps = m_info.bits / 8;
			while (done < frames && m_framesDone < m_info.frames) {
				int n = (int)std::min<uint32_t>((uint32_t)(frames - done), m_info.frames - m_framesDone);
				n = std::min(n, 4096);
				uint8_t raw[4096 * 4];
				size_t got = m_src->read(raw, (size_t)n * ch * bps) / (size_t)(ch * bps);
				if (!got) break;
				for (size_t i = 0; i < got * (size_t)ch; ++i)
					out[(size_t)done * ch + i] = bps == 1 ? (int16_t)((raw[i] - 128) << 8) : (int16_t)le16(raw + 2 * i);
				done += (int)got; m_framesDone += (uint32_t)got;
			}
			return done;
		}
		while (done < frames) {
			if (m_pcmPos >= m_pcmLen) {
				if (m_framesDone >= m_info.frames) break;
				size_t got = m_src->read(m_block.data(), m_block.size());
				if (got < (size_t)(4 * ch)) break;
				DecodeImaAdpcmBlock(m_block.data(), (int)got, ch, m_info.samplesPerBlock, m_pcm.data());
				m_pcmLen = (size_t)m_info.samplesPerBlock;
				m_pcmPos = 0;
			}
			int n = (int)std::min<size_t>((size_t)(frames - done), m_pcmLen - m_pcmPos);
			memcpy(out + (size_t)done * ch, m_pcm.data() + m_pcmPos * ch, (size_t)n * ch * sizeof(int16_t));
			done += n; m_pcmPos += (size_t)n; m_framesDone += (uint32_t)n;
		}
		return done;
	}
};

} // namespace

std::unique_ptr<Source> MemorySource(const void *data, size_t size) { return std::make_unique<MemSource>(data, size); }

void DecodeImaAdpcmBlock(const uint8_t *block, int blockBytes, int ch, int samplesPerBlock, int16_t *out)
{
	int pred[2], index[2];
	for (int c = 0; c < ch; ++c) {
		pred[c] = (int16_t)le16(block + 4 * c);
		index[c] = std::min(88, std::max(0, (int)block[4 * c + 2]));
		out[c] = (int16_t)pred[c];
	}
	// After the headers, data comes in groups of 4 bytes (8 samples) per channel.
	const uint8_t *p = block + 4 * ch, *end = block + blockBytes;
	int sample = 1;
	while (sample < samplesPerBlock && p + 4 * ch <= end) {
		for (int c = 0; c < ch; ++c) {
			for (int i = 0; i < 4; ++i) {
				uint8_t b = *p++;
				int s0 = sample + 2 * i, s1 = s0 + 1;
				int16_t v0 = imaNibble(b & 0x0F, pred[c], index[c]);
				int16_t v1 = imaNibble(b >> 4, pred[c], index[c]);
				if (s0 < samplesPerBlock) out[s0 * ch + c] = v0;
				if (s1 < samplesPerBlock) out[s1 * ch + c] = v1;
			}
		}
		sample += 8;
	}
}

bool ParseWav(const void *image, size_t size, WavInfo &info)
{
	const uint8_t *d = (const uint8_t *)image;
	if (size < 12 || memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4)) return false;
	size_t pos = 12;
	bool fmt = false;
	while (pos + 8 <= size) {
		uint32_t len = le32(d + pos + 4);
		const uint8_t *body = d + pos + 8;
		if (!memcmp(d + pos, "fmt ", 4) && pos + 8 + 16 <= size) {
			info.format = le16(body); info.channels = le16(body + 2); info.sampleRate = (int)le32(body + 4);
			info.blockAlign = le16(body + 12); info.bits = le16(body + 14);
			info.samplesPerBlock = (len >= 20 && pos + 8 + 20 <= size) ? le16(body + 18) : 0;
			fmt = true;
		} else if (!memcmp(d + pos, "data", 4)) {
			info.data = body;
			info.dataLen = (uint32_t)std::min<size_t>(len, size - (pos + 8));
			break;
		}
		pos += 8 + len + (len & 1);
	}
	if (!fmt || !info.data || info.channels < 1) return false;
	if (info.format == 1 && info.bits) info.frames = info.dataLen / (uint32_t)(info.channels * info.bits / 8);
	else if (info.format == 0x11 && info.blockAlign) {
		if (!info.samplesPerBlock) info.samplesPerBlock = (info.blockAlign - 4 * info.channels) * 8 / (4 * info.channels) + 1;
		info.frames = (info.dataLen / (uint32_t)info.blockAlign) * (uint32_t)info.samplesPerBlock;
	}
	return true;
}

std::unique_ptr<Decoder> OpenDecoder(std::unique_ptr<Source> source)
{
	uint8_t magic[4] = { 0 };
	source->seek(0);
	source->read(magic, 4);
	source->seek(0);
	if (!memcmp(magic, "RIFF", 4)) {
		auto w = std::make_unique<WavDecoder>();
		if (w->open(std::move(source))) return w;
		return nullptr;
	}
	return OpenMp3Decoder(std::move(source));
}

} // namespace PortAudio

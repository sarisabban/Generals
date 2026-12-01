/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	audiodecode.h: decoders for the game's audio formats.
**	  - RIFF WAVE: 8/16-bit PCM and IMA ADPCM (WAVE_FORMAT_IMA_ADPCM)
**	  - MPEG-1/2 Layer III (music and some speech)
**	Decoders produce interleaved 16-bit samples incrementally, so the same
**	code serves whole-file samples and streams.
*/
#pragma once
#ifndef PORT_AUDIO_AUDIODECODE_H
#define PORT_AUDIO_AUDIODECODE_H

#include <cstdint>
#include <cstddef>
#include <functional>
#include <memory>
#include <vector>

namespace PortAudio {

/// Byte source (memory image or a game file through the Miles callbacks).
struct Source {
	virtual ~Source() {}
	virtual size_t read(void *dst, size_t bytes) = 0;
	virtual bool seek(size_t offset) = 0;	///< absolute
	virtual size_t size() const = 0;
};
std::unique_ptr<Source> MemorySource(const void *data, size_t size);

class Decoder {
public:
	virtual ~Decoder() {}
	virtual int sampleRate() const = 0;
	virtual int channels() const = 0;
	/// Total frames if known, else -1.
	virtual long long totalFrames() const = 0;
	/// Decodes up to `frames` frames of interleaved int16. Returns frames
	/// produced; 0 at the end of the data.
	virtual int read(int16_t *out, int frames) = 0;
	/// Restarts from the beginning (for looping streams).
	virtual bool rewind() = 0;
};

/// Picks the decoder from the data (RIFF/WAVE or MPEG audio).
std::unique_ptr<Decoder> OpenDecoder(std::unique_ptr<Source> source);

struct WavInfo {
	int format = 0;			///< 1 = PCM, 0x11 = IMA ADPCM
	int channels = 0, sampleRate = 0, bits = 0, blockAlign = 0, samplesPerBlock = 0;
	const uint8_t *data = nullptr;
	uint32_t dataLen = 0;
	uint32_t frames = 0;
};
bool ParseWav(const void *image, size_t size, WavInfo &info);

/// IMA ADPCM block decoding (Microsoft/IMA layout), as used for speech.
void DecodeImaAdpcmBlock(const uint8_t *block, int blockBytes, int channels, int samplesPerBlock, int16_t *out);

} // namespace PortAudio

#endif

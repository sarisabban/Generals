/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	mp3.cpp: MPEG audio decoding for music and speech.
**	  macOS: AudioToolbox (OS decoder) reading through our Source callbacks;
**	         PORT_MP3_DECODER=own selects our decoder instead (for testing).
**	  Other platforms: our own Layer III decoder (mp3dec.cpp).
*/
#include "audiodecode.h"
#include "mp3dec.h"
#include <cstdlib>
#include <cstdio>
#include <cstring>

// AudioToolbox headers use Apple blocks, which only clang parses (g++ on macOS uses our decoder).
#if defined(__APPLE__) && defined(__clang__) && !defined(PORT_NO_APPLE_MP3)
#	define PORT_APPLE_MP3 1
#	include <AudioToolbox/AudioToolbox.h>
#endif

namespace PortAudio {

#if PORT_APPLE_MP3
namespace {

class AppleMp3Decoder : public Decoder {
	std::unique_ptr<Source> m_src;
	AudioFileID m_file = nullptr;
	ExtAudioFileRef m_ext = nullptr;
	int m_rate = 0, m_channels = 0;
	long long m_frames = -1;

	static OSStatus readProc(void *self, SInt64 pos, UInt32 req, void *buf, UInt32 *actual)
	{
		auto *d = (AppleMp3Decoder *)self;
		if (!d->m_src->seek((size_t)pos)) { *actual = 0; return noErr; }
		*actual = (UInt32)d->m_src->read(buf, req);
		return noErr;
	}
	static SInt64 sizeProc(void *self) { return (SInt64)((AppleMp3Decoder *)self)->m_src->size(); }

public:
	~AppleMp3Decoder() override
	{
		if (m_ext) ExtAudioFileDispose(m_ext);
		if (m_file) AudioFileClose(m_file);
	}

	bool open(std::unique_ptr<Source> src)
	{
		m_src = std::move(src);
		if (AudioFileOpenWithCallbacks(this, readProc, nullptr, sizeProc, nullptr, kAudioFileMP3Type, &m_file) != noErr) return false;
		if (ExtAudioFileWrapAudioFileID(m_file, false, &m_ext) != noErr) return false;
		AudioStreamBasicDescription in;
		UInt32 sz = sizeof(in);
		if (ExtAudioFileGetProperty(m_ext, kExtAudioFileProperty_FileDataFormat, &sz, &in) != noErr) return false;
		m_rate = (int)in.mSampleRate;
		m_channels = (int)in.mChannelsPerFrame;
		if (m_channels < 1 || m_channels > 2) return false;
		AudioStreamBasicDescription out;
		memset(&out, 0, sizeof(out));
		out.mSampleRate = in.mSampleRate;
		out.mFormatID = kAudioFormatLinearPCM;
		out.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
		out.mChannelsPerFrame = (UInt32)m_channels;
		out.mBitsPerChannel = 16;
		out.mBytesPerFrame = out.mBytesPerPacket = 2 * (UInt32)m_channels;
		out.mFramesPerPacket = 1;
		if (ExtAudioFileSetProperty(m_ext, kExtAudioFileProperty_ClientDataFormat, sizeof(out), &out) != noErr) return false;
		SInt64 frames = 0; sz = sizeof(frames);
		if (ExtAudioFileGetProperty(m_ext, kExtAudioFileProperty_FileLengthFrames, &sz, &frames) == noErr) m_frames = frames;
		return true;
	}

	int sampleRate() const override { return m_rate; }
	int channels() const override { return m_channels; }
	long long totalFrames() const override { return m_frames; }
	bool rewind() override { return ExtAudioFileSeek(m_ext, 0) == noErr; }
	int read(int16_t *out, int frames) override
	{
		AudioBufferList list;
		list.mNumberBuffers = 1;
		list.mBuffers[0].mNumberChannels = (UInt32)m_channels;
		list.mBuffers[0].mDataByteSize = (UInt32)(frames * 2 * m_channels);
		list.mBuffers[0].mData = out;
		UInt32 n = (UInt32)frames;
		if (ExtAudioFileRead(m_ext, &n, &list) != noErr) return 0;
		return (int)n;
	}
};

} // namespace

std::unique_ptr<Decoder> OpenAppleMp3Decoder(std::unique_ptr<Source> source)
{
	auto d = std::make_unique<AppleMp3Decoder>();
	if (d->open(std::move(source))) return d;
	return nullptr;
}

std::unique_ptr<Decoder> OpenMp3Decoder(std::unique_ptr<Source> source)
{
	const char *sel = getenv("PORT_MP3_DECODER");
	if (sel && !strcmp(sel, "own")) return OpenOwnMp3Decoder(std::move(source));
	return OpenAppleMp3Decoder(std::move(source));
}

#else

std::unique_ptr<Decoder> OpenMp3Decoder(std::unique_ptr<Source> source)
{
	return OpenOwnMp3Decoder(std::move(source));
}

#endif

} // namespace PortAudio

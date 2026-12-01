/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
*/
#include "paudio.h"
#include <atomic>
#include <cstring>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__APPLE__)
// The AudioQueue C API, declared here so the file also builds with g++
// (the SDK headers use Apple blocks).
extern "C" {
typedef int32_t OSStatus;
typedef uint32_t UInt32;
typedef struct OpaqueAudioQueue *AudioQueueRef;
struct AudioQueueBuffer {
	const UInt32 mAudioDataBytesCapacity;
	void *const mAudioData;
	UInt32 mAudioDataByteSize;
	void *mUserData;
	const UInt32 mPacketDescriptionCapacity;
	void *const mPacketDescriptions;
	UInt32 mPacketDescriptionCount;
};
typedef AudioQueueBuffer *AudioQueueBufferRef;
struct AudioStreamBasicDescription {
	double mSampleRate;
	UInt32 mFormatID, mFormatFlags, mBytesPerPacket, mFramesPerPacket, mBytesPerFrame, mChannelsPerFrame, mBitsPerChannel, mReserved;
};
typedef void (*AudioQueueOutputCallback)(void *, AudioQueueRef, AudioQueueBufferRef);
OSStatus AudioQueueNewOutput(const AudioStreamBasicDescription *, AudioQueueOutputCallback, void *, void *runLoop, void *runLoopMode, UInt32 flags, AudioQueueRef *);
OSStatus AudioQueueAllocateBuffer(AudioQueueRef, UInt32, AudioQueueBufferRef *);
OSStatus AudioQueueEnqueueBuffer(AudioQueueRef, AudioQueueBufferRef, UInt32, const void *);
OSStatus AudioQueueStart(AudioQueueRef, const void *);
OSStatus AudioQueueStop(AudioQueueRef, unsigned char immediate);
OSStatus AudioQueueDispose(AudioQueueRef, unsigned char immediate);
}
static const UInt32 kAudioFormatLinearPCM = 0x6C70636D;	// 'lpcm'
static const UInt32 kAudioFormatFlagIsFloat = 1, kAudioFormatFlagIsPacked = 8;
static const OSStatus noErr = 0;
#elif defined(__linux__)
#	include <dlfcn.h>
#elif defined(_WIN32)
#	define WIN32_LEAN_AND_MEAN
#	include <windows.h>
#	include <mmdeviceapi.h>
#	include <audioclient.h>
#endif

namespace Platform {
namespace Audio {

namespace {
std::mutex g_mutex;
RenderCallback g_callback;
Format g_format;
std::atomic<bool> g_open{ false };

void render(float *out, int frames)
{
	if (g_callback) g_callback(out, frames);
	else memset(out, 0, sizeof(float) * (size_t)frames * g_format.channels);
}
} // namespace

#if defined(__APPLE__)
// ------------------------------------------------------------------ CoreAudio (AudioQueue)
namespace {
AudioQueueRef g_queue = nullptr;
const int kBuffers = 3, kFramesPerBuffer = 1024;

void aqCallback(void *, AudioQueueRef q, AudioQueueBufferRef buf)
{
	int frames = (int)(buf->mAudioDataBytesCapacity / (sizeof(float) * g_format.channels));
	render((float *)buf->mAudioData, frames);
	buf->mAudioDataByteSize = (UInt32)(frames * sizeof(float) * g_format.channels);
	AudioQueueEnqueueBuffer(q, buf, 0, nullptr);
}
} // namespace

static bool backendOpen()
{
	AudioStreamBasicDescription d;
	memset(&d, 0, sizeof(d));
	d.mSampleRate = g_format.sampleRate;
	d.mFormatID = kAudioFormatLinearPCM;
	d.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
	d.mChannelsPerFrame = (UInt32)g_format.channels;
	d.mBitsPerChannel = 32;
	d.mBytesPerFrame = d.mBytesPerPacket = 4 * d.mChannelsPerFrame;
	d.mFramesPerPacket = 1;
	if (AudioQueueNewOutput(&d, aqCallback, nullptr, nullptr, nullptr, 0, &g_queue) != noErr) return false;
	for (int i = 0; i < kBuffers; ++i) {
		AudioQueueBufferRef b;
		if (AudioQueueAllocateBuffer(g_queue, (UInt32)(kFramesPerBuffer * d.mBytesPerFrame), &b) != noErr) return false;
		b->mAudioDataByteSize = b->mAudioDataBytesCapacity;
		memset(b->mAudioData, 0, b->mAudioDataByteSize);
		AudioQueueEnqueueBuffer(g_queue, b, 0, nullptr);
	}
	return AudioQueueStart(g_queue, nullptr) == noErr;
}

static void backendClose()
{
	if (g_queue) { AudioQueueStop(g_queue, true); AudioQueueDispose(g_queue, true); g_queue = nullptr; }
}

int DeviceChannels() { return 2; }

#elif defined(__linux__)
// ------------------------------------------------------------------ ALSA via dlopen
namespace {
typedef struct snd_pcm_ snd_pcm_t;
void *g_lib = nullptr;
snd_pcm_t *g_pcm = nullptr;
std::thread g_thread;
std::atomic<bool> g_run{ false };
int (*p_open)(snd_pcm_t **, const char *, int, int);
int (*p_set_params)(snd_pcm_t *, int, int, unsigned, unsigned, int, unsigned);
long (*p_writei)(snd_pcm_t *, const void *, unsigned long);
int (*p_recover)(snd_pcm_t *, int, int);
int (*p_close)(snd_pcm_t *);
typedef void (*snd_lib_error_handler_t)(const char *, int, const char *, int, const char *, ...);
int (*p_set_error_handler)(snd_lib_error_handler_t);
// ALSA prints its configuration errors (no card, no PipeWire/PulseAudio plugin...) to
// stderr by default; a missing device is reported once by Open() instead
void silentAlsaErrors(const char *, int, const char *, int, const char *, ...) {}
const int SND_PCM_STREAM_PLAYBACK = 0, SND_PCM_FORMAT_FLOAT_LE = 14, SND_PCM_ACCESS_RW_INTERLEAVED = 3;
} // namespace

static bool backendOpen()
{
	g_lib = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
	if (!g_lib) { fprintf(stderr, "audio: libasound.so.2 not found, sound disabled\n"); return false; }
	p_open = (decltype(p_open))dlsym(g_lib, "snd_pcm_open");
	p_set_params = (decltype(p_set_params))dlsym(g_lib, "snd_pcm_set_params");
	p_writei = (decltype(p_writei))dlsym(g_lib, "snd_pcm_writei");
	p_recover = (decltype(p_recover))dlsym(g_lib, "snd_pcm_recover");
	p_close = (decltype(p_close))dlsym(g_lib, "snd_pcm_close");
	p_set_error_handler = (decltype(p_set_error_handler))dlsym(g_lib, "snd_lib_error_set_handler");
	if (p_set_error_handler) p_set_error_handler(silentAlsaErrors);
	if (!p_open || !p_set_params || !p_writei || !p_recover || !p_close) return false;
	if (p_open(&g_pcm, "default", SND_PCM_STREAM_PLAYBACK, 0) < 0) return false;
	if (p_set_params(g_pcm, SND_PCM_FORMAT_FLOAT_LE, SND_PCM_ACCESS_RW_INTERLEAVED, (unsigned)g_format.channels,
		(unsigned)g_format.sampleRate, 1, 50000) < 0) { p_close(g_pcm); g_pcm = nullptr; return false; }
	g_run = true;
	g_thread = std::thread([] {
		std::vector<float> buf(1024 * (size_t)g_format.channels);
		while (g_run) {
			render(buf.data(), 1024);
			long r = p_writei(g_pcm, buf.data(), 1024);
			if (r < 0) p_recover(g_pcm, (int)r, 1);
		}
	});
	return true;
}

static void backendClose()
{
	g_run = false;
	if (g_thread.joinable()) g_thread.join();
	if (g_pcm) { p_close(g_pcm); g_pcm = nullptr; }
	if (g_lib) { dlclose(g_lib); g_lib = nullptr; }
}

int DeviceChannels() { return 2; }

#elif defined(_WIN32)
// ------------------------------------------------------------------ WASAPI (shared mode, event driven)
namespace {
std::thread g_thread;
std::atomic<bool> g_run{ false };
std::atomic<bool> g_ok{ false };
} // namespace

static bool backendOpen()
{
	g_run = true;
	std::atomic<int> state{ 0 };	// 0 pending, 1 ok, -1 failed
	g_thread = std::thread([&state] {
		CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		IMMDeviceEnumerator *en = nullptr; IMMDevice *dev = nullptr; IAudioClient *client = nullptr; IAudioRenderClient *rc = nullptr;
		HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		WAVEFORMATEXTENSIBLE wf; memset(&wf, 0, sizeof(wf));
		wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
		wf.Format.nChannels = (WORD)g_format.channels;
		wf.Format.nSamplesPerSec = (DWORD)g_format.sampleRate;
		wf.Format.wBitsPerSample = 32;
		wf.Format.nBlockAlign = (WORD)(4 * g_format.channels);
		wf.Format.nAvgBytesPerSec = wf.Format.nSamplesPerSec * wf.Format.nBlockAlign;
		wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
		wf.Samples.wValidBitsPerSample = 32;
		wf.dwChannelMask = g_format.channels == 2 ? (SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT) : SPEAKER_FRONT_CENTER;
		static const GUID kFloat = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
		wf.SubFormat = kFloat;
		UINT32 frames = 0;
		bool ok = SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void **)&en))
			&& SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))
			&& SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void **)&client))
			&& SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
				AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
				400000, 0, &wf.Format, nullptr))
			&& SUCCEEDED(client->SetEventHandle(ev))
			&& SUCCEEDED(client->GetBufferSize(&frames))
			&& SUCCEEDED(client->GetService(__uuidof(IAudioRenderClient), (void **)&rc))
			&& SUCCEEDED(client->Start());
		state = ok ? 1 : -1;
		while (ok && g_run) {
			WaitForSingleObject(ev, 100);
			UINT32 padding = 0;
			if (FAILED(client->GetCurrentPadding(&padding))) break;
			UINT32 avail = frames - padding;
			if (!avail) continue;
			BYTE *data = nullptr;
			if (FAILED(rc->GetBuffer(avail, &data))) break;
			render((float *)data, (int)avail);
			rc->ReleaseBuffer(avail, 0);
		}
		if (client) client->Stop();
		if (rc) rc->Release();
		if (client) client->Release();
		if (dev) dev->Release();
		if (en) en->Release();
		CloseHandle(ev);
		CoUninitialize();
	});
	while (state == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	return state == 1;
}

static void backendClose()
{
	g_run = false;
	if (g_thread.joinable()) g_thread.join();
}

int DeviceChannels() { return 2; }
#endif

bool Open(const Format &requested, RenderCallback callback, Format *actual)
{
	std::lock_guard<std::mutex> lock(g_mutex);
	if (g_open) return true;
	g_format = requested;
	if (g_format.channels != 1 && g_format.channels != 2) g_format.channels = 2;
	g_callback = std::move(callback);
	bool ok = backendOpen();
	if (!ok) { backendClose(); g_callback = nullptr; }
	g_open = ok;
	if (actual) *actual = g_format;
	return ok;
}

void Close()
{
	std::lock_guard<std::mutex> lock(g_mutex);
	if (!g_open) return;
	backendClose();
	g_open = false;
	g_callback = nullptr;
}

bool IsOpen() { return g_open; }

} // namespace Audio
} // namespace Platform

/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	mss.cpp: implementation of the Miles API subset (mss.h) on a software
**	mixer and Port/Platform/paudio.
**
**	Threading: voices are mixed on the OS audio thread. Stream data is
**	decoded on the game thread (AIL_serve and AIL_* calls) into per-stream
**	ring buffers, so the game's file system is never used from the audio
**	thread. End-of-sound callbacks are queued by the mixer and invoked on the
**	game thread from AIL_serve(), which the audio manager calls every frame.
*/
#include "mss.h"
#include "audiodecode.h"
#include "paudio.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

void AIL_serve(void);

namespace {

const int kUserData = 8;

struct PcmData {
	std::vector<int16_t> samples;	// interleaved
	int channels = 1, rate = 22050;
	size_t frames() const { return channels ? samples.size() / (size_t)channels : 0; }
};

enum class Kind { Sample2D, Sample3D, Stream };
enum class State { Idle, Playing, Paused, Done };

struct Voice {
	Kind kind;
	State state = State::Idle;
	std::shared_ptr<PcmData> pcm;		// samples
	double pos = 0;						// frame position (fractional)
	int rate = 22050;					// playback rate in Hz
	float volume = 1.0f, pan = 0.5f;
	int loopCount = 1;					// 0 = infinite
	int loopsDone = 0;
	SINTa user[kUserData] = { 0 };
	AILSAMPLECB eos2D = nullptr;
	AIL3DSAMPLECB eos3D = nullptr;
	AILSTREAMCB eosStream = nullptr;
	// 3D
	float x = 0, y = 0, z = 0, minDist = 1, maxDist = 1000, occlusion = 0;
	float lpL = 0, lpR = 0;				// low-pass state
	// delay filter
	bool delayFilter = false;
	float delayMs = 0;
	int delayFramesLeft = 0;
	// streams
	std::unique_ptr<PortAudio::Decoder> decoder;
	std::deque<int16_t> ring;			// decoded frames waiting for the mixer
	bool decoderEnded = false;
	long long framesPlayed = 0;
	bool isQuick = false;
	bool push = false;					// PCM fed by Port_AIL_queue_pcm
};

struct Listener { float x = 0, y = 0, z = 0, fx = 0, fy = 0, fz = 1, ux = 0, uy = 1, uz = 0; };

struct Driver {
	std::mutex mutex;
	std::vector<Voice *> voices;
	std::deque<std::pair<Voice *, Kind>> completed;
	Listener listener;
	int outRate = 44100, outChannels = 2;
	bool started = false;
	AIL_file_open_callback fopen = nullptr;
	AIL_file_close_callback fclose = nullptr;
	AIL_file_seek_callback fseek = nullptr;
	AIL_file_read_callback fread = nullptr;
};

Driver &drv()
{
	static Driver d;
	return d;
}

struct PortHDIGDRIVER_ { int dummy; } g_digital;

// ------------------------------------------------------------------ sources through the game's file callbacks
// Format holder for push streams (data arrives through Port_AIL_queue_pcm).
class PushDecoder : public PortAudio::Decoder {
	int m_rate, m_channels;
public:
	PushDecoder(int rate, int channels) : m_rate(rate), m_channels(channels) {}
	int sampleRate() const override { return m_rate; }
	int channels() const override { return m_channels; }
	long long totalFrames() const override { return -1; }
	int read(int16_t *, int) override { return 0; }
	bool rewind() override { return false; }
};

class CallbackSource : public PortAudio::Source {
	UINTa m_handle = 0;
	size_t m_size = 0, m_pos = 0;
	bool m_ok = false;
public:
	explicit CallbackSource(const char *name)
	{
		Driver &d = drv();
		if (d.fopen && (d.fopen)(name, &m_handle) && m_handle) {
			m_ok = true;
			S32 end = d.fseek(m_handle, 0, AIL_FILE_SEEK_END);
			m_size = end > 0 ? (size_t)end : 0;
			d.fseek(m_handle, 0, AIL_FILE_SEEK_BEGIN);
		} else {
			// fall back to the OS file system (no callbacks registered)
			if (FILE *f = ::fopen(name, "rb")) {
				m_ok = true;
				::fseek(f, 0, SEEK_END); m_size = (size_t)::ftell(f); ::fseek(f, 0, SEEK_SET);
				m_handle = (UINTa)f;
				m_osFile = true;
			}
		}
	}
	~CallbackSource() override
	{
		if (!m_ok) return;
		if (m_osFile) ::fclose((FILE *)m_handle);
		else if (drv().fclose) drv().fclose(m_handle);
	}
	bool ok() const { return m_ok; }
	size_t read(void *dst, size_t bytes) override
	{
		if (!m_ok) return 0;
		size_t n = m_osFile ? ::fread(dst, 1, bytes, (FILE *)m_handle) : (size_t)drv().fread(m_handle, dst, (U32)bytes);
		m_pos += n;
		return n;
	}
	bool seek(size_t off) override
	{
		if (!m_ok) return false;
		m_pos = off;
		if (m_osFile) return ::fseek((FILE *)m_handle, (long)off, SEEK_SET) == 0;
		return drv().fseek(m_handle, (S32)off, AIL_FILE_SEEK_BEGIN) >= 0;
	}
	size_t size() const override { return m_size; }
private:
	bool m_osFile = false;
};

// ------------------------------------------------------------------ decoding helpers
std::shared_ptr<PcmData> decodeImage(const void *image, size_t size)
{
	auto d = PortAudio::OpenDecoder(PortAudio::MemorySource(image, size));
	if (!d) return nullptr;
	auto pcm = std::make_shared<PcmData>();
	pcm->channels = d->channels();
	pcm->rate = d->sampleRate();
	if (d->totalFrames() > 0) pcm->samples.reserve((size_t)d->totalFrames() * pcm->channels);
	int16_t buf[4096 * 2];
	for (;;) {
		int n = d->read(buf, 4096);
		if (n <= 0) break;
		pcm->samples.insert(pcm->samples.end(), buf, buf + (size_t)n * pcm->channels);
	}
	return pcm;
}

// Size of a RIFF image given only its pointer (Miles reads the RIFF length).
size_t riffSize(const void *image)
{
	const uint8_t *p = (const uint8_t *)image;
	if (!memcmp(p, "RIFF", 4)) return 8 + (size_t)(p[4] | (p[5] << 8) | (p[6] << 16) | ((uint32_t)p[7] << 24));
	return 0;
}

// Keep ~0.75 s of decoded audio per stream.
void refillStream(Voice *v, int outRate)
{
	if (!v->decoder || v->decoderEnded || v->push) return;
	const int ch = v->decoder->channels();
	const size_t want = (size_t)(v->decoder->sampleRate() * 3 / 4) * ch;
	int16_t buf[4096 * 2];
	(void)outRate;
	while (true) {
		size_t have;
		{ std::lock_guard<std::mutex> lock(drv().mutex); have = v->ring.size(); }
		if (have >= want) break;
		int n = v->decoder->read(buf, 2048);
		if (n <= 0) {
			bool loop = v->loopCount == 0 || v->loopsDone + 1 < v->loopCount;
			if (loop && v->decoder->rewind()) { v->loopsDone++; continue; }
			v->decoderEnded = true;
			break;
		}
		std::lock_guard<std::mutex> lock(drv().mutex);
		v->ring.insert(v->ring.end(), buf, buf + (size_t)n * ch);
	}
}

// ------------------------------------------------------------------ mixer (audio thread)
inline void panGains(float pan, float &l, float &r)
{
	// Miles-style balance: centre plays at full level on both sides.
	pan = std::min(1.0f, std::max(0.0f, pan));
	l = pan <= 0.5f ? 1.0f : (1.0f - pan) * 2.0f;
	r = pan >= 0.5f ? 1.0f : pan * 2.0f;
}

void spatialize(const Voice *v, const Listener &L, float &gain, float &pan)
{
	float rx = v->x - L.x, ry = v->y - L.y, rz = v->z - L.z;
	float dist = sqrtf(rx * rx + ry * ry + rz * rz);
	if (dist <= v->minDist) gain = 1.0f;
	else if (dist >= v->maxDist) gain = 0.0f;
	else gain = v->minDist / dist;
	// right = up x front (left-handed, as in Miles/DirectSound)
	float rgx = L.uy * L.fz - L.uz * L.fy, rgy = L.uz * L.fx - L.ux * L.fz, rgz = L.ux * L.fy - L.uy * L.fx;
	float rl = sqrtf(rgx * rgx + rgy * rgy + rgz * rgz);
	if (dist > 1e-4f && rl > 1e-6f) pan = 0.5f + 0.5f * (rx * rgx + ry * rgy + rz * rgz) / (dist * rl);
	else pan = 0.5f;
}

void mix(float *out, int frames)
{
	Driver &d = drv();
	const int och = d.outChannels;
	memset(out, 0, sizeof(float) * (size_t)frames * och);
	std::lock_guard<std::mutex> lock(d.mutex);
	for (Voice *v : d.voices) {
		if (v->state != State::Playing) continue;
		float gain = v->volume, pan = v->pan;
		if (v->kind == Kind::Sample3D) {
			float g3, p3;
			spatialize(v, d.listener, g3, p3);
			gain *= g3; pan = p3;
		}
		float gl, gr;
		panGains(pan, gl, gr);
		gl *= gain; gr *= gain;
		const float lpA = 1.0f - std::min(0.95f, v->occlusion * 0.95f);	// one-pole low-pass for occlusion
		int start = 0;
		if (v->delayFramesLeft > 0) {
			start = std::min(frames, v->delayFramesLeft);
			v->delayFramesLeft -= start;
		}
		if (v->kind == Kind::Stream) {
			const int ch = v->decoder ? v->decoder->channels() : 1;
			const int srcRate = v->decoder ? v->decoder->sampleRate() : d.outRate;
			const double step = (double)srcRate / d.outRate;
			for (int i = start; i < frames; ++i) {
				size_t idx = (size_t)v->pos;
				if ((idx + 1) * (size_t)ch >= v->ring.size()) {
					if (v->decoderEnded && idx * (size_t)ch >= v->ring.size()) {
						v->state = State::Done;
						d.completed.push_back({ v, Kind::Stream });
					}
					break;
				}
				double fr = v->pos - (double)idx;
				float a0 = v->ring[idx * ch], a1 = v->ring[(idx + 1) * ch];
				float sl = (float)(a0 + (a1 - a0) * fr) / 32768.0f, sr = sl;
				if (ch == 2) {
					float b0 = v->ring[idx * 2 + 1], b1 = v->ring[(idx + 1) * 2 + 1];
					sr = (float)(b0 + (b1 - b0) * fr) / 32768.0f;
				}
				out[(size_t)i * och] += sl * gl;
				if (och > 1) out[(size_t)i * och + 1] += sr * gr;
				v->pos += step;
				v->framesPlayed++;
			}
			size_t consumed = (size_t)v->pos;
			if (consumed > 0) {
				size_t n = std::min(consumed * (size_t)ch, v->ring.size());
				v->ring.erase(v->ring.begin(), v->ring.begin() + (long)n);
				v->pos -= (double)consumed;
			}
			continue;
		}
		const PcmData *p = v->pcm.get();
		if (!p || !p->frames()) { v->state = State::Done; d.completed.push_back({ v, v->kind }); continue; }
		const int ch = p->channels;
		const size_t nf = p->frames();
		const double step = (double)v->rate / d.outRate;
		for (int i = start; i < frames; ++i) {
			size_t idx = (size_t)v->pos;
			if (idx >= nf) {
				v->loopsDone++;
				if (v->loopCount == 0 || v->loopsDone < v->loopCount) { v->pos -= (double)nf; idx = (size_t)v->pos; }
				else { v->state = State::Done; d.completed.push_back({ v, v->kind }); break; }
			}
			size_t nx = idx + 1 < nf ? idx + 1 : idx;
			double fr = v->pos - (double)idx;
			float a0 = p->samples[idx * ch], a1 = p->samples[nx * ch];
			float sl = (float)(a0 + (a1 - a0) * fr) / 32768.0f, sr = sl;
			if (ch == 2) {
				float b0 = p->samples[idx * 2 + 1], b1 = p->samples[nx * 2 + 1];
				sr = (float)(b0 + (b1 - b0) * fr) / 32768.0f;
			}
			if (v->kind == Kind::Sample3D) {
				float m = 0.5f * (sl + sr);	// 3D sources are positioned as mono
				v->lpL += lpA * (m - v->lpL);
				sl = sr = v->lpL;
			}
			out[(size_t)i * och] += sl * gl;
			if (och > 1) out[(size_t)i * och + 1] += sr * gr;
			v->pos += step;
		}
	}
	for (int i = 0; i < frames * och; ++i) out[i] = std::max(-1.0f, std::min(1.0f, out[i]));
}

Voice *newVoice(Kind k)
{
	Voice *v = new Voice;
	v->kind = k;
	std::lock_guard<std::mutex> lock(drv().mutex);
	drv().voices.push_back(v);
	return v;
}

void deleteVoice(Voice *v)
{
	if (!v) return;
	{
		std::lock_guard<std::mutex> lock(drv().mutex);
		auto &vs = drv().voices;
		vs.erase(std::remove(vs.begin(), vs.end(), v), vs.end());
		auto &c = drv().completed;
		c.erase(std::remove_if(c.begin(), c.end(), [v](const std::pair<Voice *, Kind> &e) { return e.first == v; }), c.end());
	}
	delete v;
}

Voice *V(void *h) { return (Voice *)h; }

void setFile(Voice *v, const void *image)
{
	size_t size = riffSize(image);
	std::shared_ptr<PcmData> pcm = size ? decodeImage(image, size) : nullptr;
	std::lock_guard<std::mutex> lock(drv().mutex);
	v->pcm = pcm;
	v->pos = 0;
	v->loopsDone = 0;
	v->state = State::Idle;
	if (pcm) v->rate = pcm->rate;
}

void startVoice(Voice *v)
{
	std::lock_guard<std::mutex> lock(drv().mutex);
	v->pos = 0;
	v->loopsDone = 0;
	v->delayFramesLeft = v->delayFilter ? (int)(v->delayMs * drv().outRate / 1000.0f) : 0;
	v->state = State::Playing;
	if (getenv("PORT_TRACE_AUDIO")) fprintf(stderr, "[audio] start: %s, volume %.2f, %d Hz, device %s\n", v->pcm ? "sound" : "NO SOUND", v->volume, v->rate, Platform::Audio::IsOpen() ? "open" : "NONE");	// (tests)
}

} // namespace

// ================================================================== system
S32 AIL_startup(void) { return 1; }

void AIL_shutdown(void)
{
	Platform::Audio::Close();
	Driver &d = drv();
	std::vector<Voice *> vs;
	{ std::lock_guard<std::mutex> lock(d.mutex); vs = d.voices; d.voices.clear(); d.completed.clear(); }
	for (Voice *v : vs) delete v;
	d.started = false;
}

void AIL_MSS_version(char *buffer, U32 length) { snprintf(buffer, length, "Port Audio 1.0 (Miles 6 API)"); }
char *AIL_set_redist_directory(const char *) { static char dir[2] = ""; return dir; }
S32 AIL_get_timer_highest_delay(void) { return 0; }

S32 AIL_quick_startup(S32 use_digital, S32, U32 output_rate, S32, S32 output_channels)
{
	Driver &d = drv();
	if (!use_digital) return 0;
	Platform::Audio::Format f;
	f.sampleRate = output_rate ? (int)output_rate : 44100;
	f.channels = output_channels == 1 ? 1 : 2;
	Platform::Audio::Format actual;
	bool ok = Platform::Audio::Open(f, [](float *out, int frames) { mix(out, frames); }, &actual);
	d.outRate = actual.sampleRate;
	d.outChannels = actual.channels;
	d.started = true;
	// Even without an output device the API keeps working (sounds are "played" silently).
	if (!ok && getenv("PORT_TRACE")) fprintf(stderr, "audio: no output device; continuing silently\n");
	return 1;
}

void AIL_quick_handles(HDIGDRIVER *pdig, void *, void *) { if (pdig) *pdig = (HDIGDRIVER)&g_digital; }

void AIL_set_file_callbacks(AIL_file_open_callback o, AIL_file_close_callback c, AIL_file_seek_callback s, AIL_file_read_callback r)
{
	Driver &d = drv();
	d.fopen = o; d.fclose = c; d.fseek = s; d.fread = r;
}

void AIL_mem_free_lock(void *ptr) { free(ptr); }

namespace {
struct SpeakerInfo : public IDirectSound {
	long GetSpeakerConfig(uint32_t *config) override
	{
		*config = Platform::Audio::DeviceChannels() >= 6 ? DSSPEAKER_5POINT1 : DSSPEAKER_STEREO;
		return 0;
	}
} g_speakerInfo;
}

S32 AIL_get_DirectSound_info(HSAMPLE, void *lplpDS, void *lplpDSB)
{
	if (lplpDS) *(IDirectSound **)lplpDS = &g_speakerInfo;
	if (lplpDSB) *(void **)lplpDSB = nullptr;
	return 1;
}

/// Game-thread service: refills streams and delivers end-of-sound callbacks.
void AIL_serve(void)
{
	Driver &d = drv();
	std::vector<Voice *> streams;
	std::vector<std::pair<Voice *, Kind>> done;
	{
		std::lock_guard<std::mutex> lock(d.mutex);
		for (Voice *v : d.voices) if (v->kind == Kind::Stream && v->state != State::Done) streams.push_back(v);
		done.assign(d.completed.begin(), d.completed.end());
		d.completed.clear();
	}
	for (Voice *v : streams) refillStream(v, d.outRate);
	for (auto &e : done) {
		Voice *v = e.first;
		if (e.second == Kind::Sample2D && v->eos2D) v->eos2D((HSAMPLE)v);
		else if (e.second == Kind::Sample3D && v->eos3D) v->eos3D((H3DSAMPLE)v);
		else if (e.second == Kind::Stream && v->eosStream) v->eosStream((HSTREAM)v);
	}
}

// ================================================================== quick API
HAUDIO AIL_quick_load_and_play(const char *filename, U32 loop_count, S32)
{
	HSTREAM s = AIL_open_stream((HDIGDRIVER)&g_digital, filename, 0);
	if (!s) return nullptr;
	V(s)->isQuick = true;
	AIL_set_stream_loop_count(s, (S32)loop_count);
	AIL_start_stream(s);
	return (HAUDIO)s;
}

void AIL_quick_set_volume(HAUDIO audio, F32 volume, F32 extravol)
{
	if (!audio) return;
	AIL_set_stream_volume_pan((HSTREAM)audio, volume, extravol);
}

void AIL_quick_unload(HAUDIO audio) { if (audio) AIL_close_stream((HSTREAM)audio); }

// ================================================================== 2D samples
HSAMPLE AIL_allocate_sample_handle(HDIGDRIVER) { return (HSAMPLE)newVoice(Kind::Sample2D); }
void AIL_release_sample_handle(HSAMPLE s) { deleteVoice(V(s)); }
void AIL_init_sample(HSAMPLE s)
{
	Voice *v = V(s);
	std::lock_guard<std::mutex> lock(drv().mutex);
	v->state = State::Idle; v->pcm.reset(); v->volume = 1.0f; v->pan = 0.5f; v->loopCount = 1; v->loopsDone = 0;
	v->delayFilter = false; v->delayMs = 0; v->delayFramesLeft = 0;
}
S32 AIL_set_sample_file(HSAMPLE s, const void *image, S32) { setFile(V(s), image); return V(s)->pcm ? 1 : 0; }
void AIL_start_sample(HSAMPLE s) { startVoice(V(s)); }
void AIL_stop_sample(HSAMPLE s) { std::lock_guard<std::mutex> lock(drv().mutex); if (V(s)->state == State::Playing) V(s)->state = State::Paused; }
void AIL_resume_sample(HSAMPLE s) { std::lock_guard<std::mutex> lock(drv().mutex); if (V(s)->state == State::Paused) V(s)->state = State::Playing; }
void AIL_end_sample(HSAMPLE s) { std::lock_guard<std::mutex> lock(drv().mutex); V(s)->state = State::Done; }
void AIL_set_sample_volume_pan(HSAMPLE s, F32 volume, F32 pan) { std::lock_guard<std::mutex> lock(drv().mutex); V(s)->volume = volume; V(s)->pan = pan; }
void AIL_sample_volume_pan(HSAMPLE s, F32 *volume, F32 *pan) { if (volume) *volume = V(s)->volume; if (pan) *pan = V(s)->pan; }
S32 AIL_sample_playback_rate(HSAMPLE s) { return V(s)->rate; }
void AIL_set_sample_playback_rate(HSAMPLE s, S32 rate) { std::lock_guard<std::mutex> lock(drv().mutex); V(s)->rate = std::max(1, (int)rate); }
SINTa AIL_sample_user_data(HSAMPLE s, U32 i) { return i < (U32)kUserData ? V(s)->user[i] : 0; }
void AIL_set_sample_user_data(HSAMPLE s, U32 i, SINTa value) { if (i < (U32)kUserData) V(s)->user[i] = value; }
AILSAMPLECB AIL_register_EOS_callback(HSAMPLE s, AILSAMPLECB cb) { AILSAMPLECB old = V(s)->eos2D; V(s)->eos2D = cb; return old; }

static char g_delayFilterName[] = "Mono Delay Filter";
const HPROVIDER kDelayFilter = 0x1001;

S32 AIL_enumerate_filters(HPROENUM *next, HPROVIDER *dest, char **name)
{
	if (*next != HPROENUM_FIRST) return 0;
	*next = 1;
	*dest = kDelayFilter;
	*name = g_delayFilterName;
	return 1;
}

HPROVIDER AIL_set_sample_processor(HSAMPLE s, SAMPLESTAGE stage, HPROVIDER provider)
{
	if (stage == DP_FILTER) V(s)->delayFilter = (provider == kDelayFilter);
	return 0;
}

void AIL_set_filter_sample_preference(HSAMPLE s, const char *name, const void *value)
{
	// The game uses the delay filter purely as a start delay (feedback 0, mix 0).
	if (name && value && !strcmp(name, "Mono Delay Time")) V(s)->delayMs = *(const float *)value;
}

// ================================================================== 3D samples
static char g_provider3DName[] = "Miles Fast 2D Positional Audio";
const HPROVIDER kProvider3D = 0x2001;
namespace { struct PortH3DPOBJECT_ { int dummy; } g_listenerObj; }

S32 AIL_enumerate_3D_providers(HPROENUM *next, HPROVIDER *dest, char **name)
{
	if (*next != HPROENUM_FIRST) return 0;
	*next = 1;
	*dest = kProvider3D;
	*name = g_provider3DName;
	return 1;
}

M3DRESULT AIL_open_3D_provider(HPROVIDER provider) { return provider == kProvider3D ? M3D_NOERR : M3D_NOTINIT; }
void AIL_close_3D_provider(HPROVIDER) {}
void AIL_set_3D_speaker_type(HPROVIDER, S32) {}
H3DPOBJECT AIL_open_3D_listener(HPROVIDER) { return (H3DPOBJECT)&g_listenerObj; }
void AIL_close_3D_listener(H3DPOBJECT) {}
H3DSAMPLE AIL_allocate_3D_sample_handle(HPROVIDER) { return (H3DSAMPLE)newVoice(Kind::Sample3D); }
void AIL_release_3D_sample_handle(H3DSAMPLE s) { deleteVoice(V(s)); }
U32 AIL_set_3D_sample_file(H3DSAMPLE s, const void *image) { setFile(V(s), image); return V(s)->pcm ? 1 : 0; }
void AIL_start_3D_sample(H3DSAMPLE s) { startVoice(V(s)); }
void AIL_stop_3D_sample(H3DSAMPLE s) { std::lock_guard<std::mutex> lock(drv().mutex); if (V(s)->state == State::Playing) V(s)->state = State::Paused; }
void AIL_resume_3D_sample(H3DSAMPLE s) { std::lock_guard<std::mutex> lock(drv().mutex); if (V(s)->state == State::Paused) V(s)->state = State::Playing; }
void AIL_set_3D_sample_volume(H3DSAMPLE s, F32 volume) { std::lock_guard<std::mutex> lock(drv().mutex); V(s)->volume = volume; }
S32 AIL_3D_sample_playback_rate(H3DSAMPLE s) { return V(s)->rate; }
void AIL_set_3D_sample_playback_rate(H3DSAMPLE s, S32 rate) { std::lock_guard<std::mutex> lock(drv().mutex); V(s)->rate = std::max(1, (int)rate); }
void AIL_set_3D_sample_distances(H3DSAMPLE s, F32 a, F32 b)
{
	// The game passes (min range, max range); order them so either convention works.
	std::lock_guard<std::mutex> lock(drv().mutex);
	V(s)->minDist = std::max(0.001f, std::min(a, b));
	V(s)->maxDist = std::max(a, b);
}
void AIL_set_3D_sample_occlusion(H3DSAMPLE s, F32 occlusion) { std::lock_guard<std::mutex> lock(drv().mutex); V(s)->occlusion = std::min(1.0f, std::max(0.0f, occlusion)); }

void AIL_set_3D_position(H3DPOBJECT obj, F32 x, F32 y, F32 z)
{
	std::lock_guard<std::mutex> lock(drv().mutex);
	if (obj == (H3DPOBJECT)&g_listenerObj) { Listener &l = drv().listener; l.x = x; l.y = y; l.z = z; return; }
	Voice *v = V(obj); v->x = x; v->y = y; v->z = z;
}

void AIL_set_3D_orientation(H3DPOBJECT obj, F32 fx, F32 fy, F32 fz, F32 ux, F32 uy, F32 uz)
{
	if (obj != (H3DPOBJECT)&g_listenerObj) return;
	{
		std::lock_guard<std::mutex> lock(drv().mutex);
		Listener &l = drv().listener;
		l.fx = fx; l.fy = fy; l.fz = fz; l.ux = ux; l.uy = uy; l.uz = uz;
	}
	AIL_serve();	// called once per frame by the audio manager
}

SINTa AIL_3D_user_data(H3DSAMPLE s, U32 i) { return i < (U32)kUserData ? V(s)->user[i] : 0; }
void AIL_set_3D_user_data(H3DSAMPLE s, U32 i, SINTa value) { if (i < (U32)kUserData) V(s)->user[i] = value; }
AIL3DSAMPLECB AIL_register_3D_EOS_callback(H3DSAMPLE s, AIL3DSAMPLECB cb) { AIL3DSAMPLECB old = V(s)->eos3D; V(s)->eos3D = cb; return old; }

// ================================================================== streams
HSTREAM AIL_open_stream(HDIGDRIVER, const char *filename, S32)
{
	auto src = std::make_unique<CallbackSource>(filename);
	if (!src->ok()) return nullptr;
	auto dec = PortAudio::OpenDecoder(std::move(src));
	if (!dec) return nullptr;
	Voice *v = newVoice(Kind::Stream);
	v->decoder = std::move(dec);
	v->rate = v->decoder->sampleRate();
	v->state = State::Idle;
	refillStream(v, drv().outRate);
	return (HSTREAM)v;
}

void AIL_close_stream(HSTREAM s) { deleteVoice(V(s)); }

void AIL_start_stream(HSTREAM s)
{
	Voice *v = V(s);
	{
		std::lock_guard<std::mutex> lock(drv().mutex);
		v->state = State::Playing;
	}
	refillStream(v, drv().outRate);
}

void AIL_pause_stream(HSTREAM s, S32 onoff)
{
	std::lock_guard<std::mutex> lock(drv().mutex);
	Voice *v = V(s);
	if (onoff && v->state == State::Playing) v->state = State::Paused;
	else if (!onoff && v->state == State::Paused) v->state = State::Playing;
}

void AIL_set_stream_volume_pan(HSTREAM s, F32 volume, F32 pan) { std::lock_guard<std::mutex> lock(drv().mutex); V(s)->volume = volume; V(s)->pan = pan; }
void AIL_stream_volume_pan(HSTREAM s, F32 *volume, F32 *pan) { if (volume) *volume = V(s)->volume; if (pan) *pan = V(s)->pan; }
S32 AIL_stream_loop_count(HSTREAM s) { return V(s)->loopCount == 0 ? 0 : std::max(0, V(s)->loopCount - V(s)->loopsDone); }
void AIL_set_stream_loop_count(HSTREAM s, S32 count) { V(s)->loopCount = count; }

void AIL_stream_ms_position(HSTREAM s, S32 *total_ms, S32 *current_ms)
{
	Voice *v = V(s);
	int rate = v->decoder ? v->decoder->sampleRate() : 1;
	if (total_ms) *total_ms = v->decoder && v->decoder->totalFrames() > 0 ? (S32)(v->decoder->totalFrames() * 1000 / rate) : 0;
	if (current_ms) {
		long long f = v->framesPlayed * rate / std::max(1, drv().outRate);
		*current_ms = (S32)(f * 1000 / rate);
	}
}

AILSTREAMCB AIL_register_stream_callback(HSTREAM s, AILSTREAMCB cb) { AILSTREAMCB old = V(s)->eosStream; V(s)->eosStream = cb; return old; }

// ================================================================== file helpers
S32 AIL_WAV_info(const void *data, AILSOUNDINFO *info)
{
	PortAudio::WavInfo w;
	size_t size = riffSize(data);
	if (!size || !PortAudio::ParseWav(data, size, w)) return 0;
	info->format = w.format;
	info->data_ptr = w.data;
	info->data_len = w.dataLen;
	info->rate = (U32)w.sampleRate;
	info->bits = w.bits;
	info->channels = w.channels;
	info->samples = w.frames;
	info->block_size = (U32)w.blockAlign;
	info->initial_ptr = data;
	return 1;
}

S32 AIL_decompress_ADPCM(const AILSOUNDINFO *info, void **outdata, U32 *outsize)
{
	if (info->format != WAVE_FORMAT_IMA_ADPCM || !info->block_size || info->channels < 1) return 0;
	const int ch = info->channels;
	const int spb = (int)((info->block_size - 4 * ch) * 8 / (4 * ch) + 1);
	const uint32_t blocks = info->data_len / info->block_size;
	const uint32_t frames = std::min<uint32_t>(info->samples ? info->samples : blocks * (uint32_t)spb, blocks * (uint32_t)spb);
	const uint32_t dataBytes = frames * (uint32_t)ch * 2;
	uint8_t *img = (uint8_t *)malloc(44 + dataBytes);
	if (!img) return 0;
	// 16-bit PCM WAV image
	auto put32 = [](uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); };
	auto put16 = [](uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); };
	memcpy(img, "RIFF", 4); put32(img + 4, 36 + dataBytes); memcpy(img + 8, "WAVEfmt ", 8);
	put32(img + 16, 16); put16(img + 20, 1); put16(img + 22, (uint16_t)ch); put32(img + 24, info->rate);
	put32(img + 28, info->rate * (uint32_t)ch * 2); put16(img + 32, (uint16_t)(ch * 2)); put16(img + 34, 16);
	memcpy(img + 36, "data", 4); put32(img + 40, dataBytes);
	int16_t *pcm = (int16_t *)(img + 44);
	std::vector<int16_t> block((size_t)spb * ch);
	const uint8_t *src = (const uint8_t *)info->data_ptr;
	uint32_t written = 0;
	for (uint32_t b = 0; b < blocks && written < frames; ++b) {
		PortAudio::DecodeImaAdpcmBlock(src + (size_t)b * info->block_size, (int)info->block_size, ch, spb, block.data());
		uint32_t n = std::min<uint32_t>((uint32_t)spb, frames - written);
		memcpy(pcm + (size_t)written * ch, block.data(), (size_t)n * ch * 2);
		written += n;
	}
	*outdata = img;
	*outsize = 44 + dataBytes;
	return 1;
}

// ================================================================== PCM push streams
HSTREAM Port_AIL_open_pcm_stream(S32 rate, S32 channels)
{
	if (rate <= 0 || channels < 1 || channels > 2) return nullptr;
	Voice *v = newVoice(Kind::Stream);
	std::lock_guard<std::mutex> lock(drv().mutex);
	v->decoder = std::make_unique<PushDecoder>((int)rate, (int)channels);
	v->push = true;
	v->rate = (int)rate;
	return (HSTREAM)v;
}

void Port_AIL_queue_pcm(HSTREAM s, const int16_t *frames, S32 count)
{
	Voice *v = V(s);
	if (!v || count <= 0) return;
	std::lock_guard<std::mutex> lock(drv().mutex);
	v->ring.insert(v->ring.end(), frames, frames + (size_t)count * v->decoder->channels());
}

S32 Port_AIL_pcm_queued(HSTREAM s)
{
	Voice *v = V(s);
	std::lock_guard<std::mutex> lock(drv().mutex);
	return (S32)(v->ring.size() / (size_t)v->decoder->channels());
}

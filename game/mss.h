/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	mss.h: the subset of the Miles Sound System 6 API used by the game's
**	MilesAudioManager and BinkVideoPlayer, implemented by Port/Audio on a
**	software mixer and the OS audio outputs (CoreAudio, WASAPI, ALSA).
**	Keeping this interface lets the game's audio logic (priorities, 3D
**	sounds, streams, caching) run unchanged. Nothing here is Miles code.
**
**	Differences from 32-bit Miles: file-callback handles and user data are
**	pointer-sized (UINTa / SINTa) so the game can keep pointers in them.
*/
#pragma once
#ifndef PORT_AUDIO_MSS_H
#define PORT_AUDIO_MSS_H

#include <cstdint>
#include <cstddef>

#ifndef AILCALLBACK
#	define AILCALLBACK
#	define AILEXPORT
#endif

typedef uint32_t U32;
typedef int32_t S32;
typedef float F32;
typedef uintptr_t UINTa;
typedef intptr_t SINTa;

typedef struct PortHDIGDRIVER *HDIGDRIVER;
typedef struct PortHSAMPLE *HSAMPLE;
typedef struct PortH3DPOBJECT *H3DPOBJECT;
typedef H3DPOBJECT H3DSAMPLE;
typedef struct PortHSTREAM *HSTREAM;
typedef struct PortHAUDIO *HAUDIO;
typedef UINTa HPROVIDER;
typedef U32 HPROENUM;
#define HPROENUM_FIRST 0

typedef S32 M3DRESULT;
#define M3D_NOERR 0
#define M3D_NOTINIT 1
#define M3D_INTERNALERR 4
#define PROVIDER_ERROR 1

typedef enum { DP_FILTER = 0, DP_MERGE, N_DIGDRV_STAGES } DIGDRVSTAGE;
typedef DIGDRVSTAGE SAMPLESTAGE;

// Miles: a loop count of 0 loops forever (the game defines INFINITE_LOOP_COUNT itself).

// speaker configurations for AIL_set_3D_speaker_type
#define AIL_3D_2_SPEAKER  0
#define AIL_3D_HEADPHONE  1
#define AIL_3D_SURROUND   2
#define AIL_3D_4_SPEAKER  3
#define AIL_3D_51_SPEAKER 4
#define AIL_3D_71_SPEAKER 5

#ifndef WAVE_FORMAT_PCM
#	define WAVE_FORMAT_PCM 1
#endif
#ifndef WAVE_FORMAT_IMA_ADPCM
#	define WAVE_FORMAT_IMA_ADPCM 0x0011
#endif

typedef struct _AILSOUNDINFO {
	S32 format;
	const void *data_ptr;
	U32 data_len;
	U32 rate;
	S32 bits;
	S32 channels;
	U32 samples;
	U32 block_size;
	const void *initial_ptr;
} AILSOUNDINFO;

typedef void (AILCALLBACK *AILSAMPLECB)(HSAMPLE sample);
typedef void (AILCALLBACK *AIL3DSAMPLECB)(H3DSAMPLE sample);
typedef void (AILCALLBACK *AILSTREAMCB)(HSTREAM stream);
typedef U32 (AILCALLBACK *AIL_file_open_callback)(const char *filename, UINTa *file_handle);
typedef void (AILCALLBACK *AIL_file_close_callback)(UINTa file_handle);
typedef S32 (AILCALLBACK *AIL_file_seek_callback)(UINTa file_handle, S32 offset, U32 type);
typedef U32 (AILCALLBACK *AIL_file_read_callback)(UINTa file_handle, void *buffer, U32 bytes);
#define AIL_FILE_SEEK_BEGIN   0
#define AIL_FILE_SEEK_CURRENT 1
#define AIL_FILE_SEEK_END     2

// ------------------------------------------------------------------ system
S32 AIL_startup(void);
void AIL_shutdown(void);
void AIL_MSS_version(char *buffer, U32 length);
char *AIL_set_redist_directory(const char *dir);
S32 AIL_get_timer_highest_delay(void);
S32 AIL_quick_startup(S32 use_digital, S32 use_MIDI, U32 output_rate, S32 output_bits, S32 output_channels);
void AIL_quick_handles(HDIGDRIVER *pdig, void *pmdi, void *pdls);
void AIL_set_file_callbacks(AIL_file_open_callback opencb, AIL_file_close_callback closecb, AIL_file_seek_callback seekcb, AIL_file_read_callback readcb);
void AIL_mem_free_lock(void *ptr);
/// Reports the speaker setup through a DirectSound-like object (see below).
/// lplpDS receives an IDirectSound* (AILLPDIRECTSOUND).
S32 AIL_get_DirectSound_info(HSAMPLE sample, void *lplpDS, void *lplpDSB);

// ------------------------------------------------------------------ quick API (speech / UI)
HAUDIO AIL_quick_load_and_play(const char *filename, U32 loop_count, S32 wait_request);
void AIL_quick_set_volume(HAUDIO audio, F32 volume, F32 extravol);
void AIL_quick_unload(HAUDIO audio);

// ------------------------------------------------------------------ 2D samples
HSAMPLE AIL_allocate_sample_handle(HDIGDRIVER dig);
void AIL_release_sample_handle(HSAMPLE sample);
void AIL_init_sample(HSAMPLE sample);
S32 AIL_set_sample_file(HSAMPLE sample, const void *file_image, S32 block);
void AIL_start_sample(HSAMPLE sample);
void AIL_stop_sample(HSAMPLE sample);
void AIL_resume_sample(HSAMPLE sample);
void AIL_end_sample(HSAMPLE sample);
void AIL_set_sample_volume_pan(HSAMPLE sample, F32 volume, F32 pan);
void AIL_sample_volume_pan(HSAMPLE sample, F32 *volume, F32 *pan);
S32 AIL_sample_playback_rate(HSAMPLE sample);
void AIL_set_sample_playback_rate(HSAMPLE sample, S32 rate);
SINTa AIL_sample_user_data(HSAMPLE sample, U32 index);
void AIL_set_sample_user_data(HSAMPLE sample, U32 index, SINTa value);
AILSAMPLECB AIL_register_EOS_callback(HSAMPLE sample, AILSAMPLECB cb);
HPROVIDER AIL_set_sample_processor(HSAMPLE sample, SAMPLESTAGE stage, HPROVIDER provider);
void AIL_set_filter_sample_preference(HSAMPLE sample, const char *name, const void *value);
S32 AIL_enumerate_filters(HPROENUM *next, HPROVIDER *dest, char **name);

// ------------------------------------------------------------------ 3D samples
S32 AIL_enumerate_3D_providers(HPROENUM *next, HPROVIDER *dest, char **name);
M3DRESULT AIL_open_3D_provider(HPROVIDER provider);
void AIL_close_3D_provider(HPROVIDER provider);
void AIL_set_3D_speaker_type(HPROVIDER provider, S32 speaker_type);
H3DPOBJECT AIL_open_3D_listener(HPROVIDER provider);
void AIL_close_3D_listener(H3DPOBJECT listener);
H3DSAMPLE AIL_allocate_3D_sample_handle(HPROVIDER provider);
void AIL_release_3D_sample_handle(H3DSAMPLE sample);
U32 AIL_set_3D_sample_file(H3DSAMPLE sample, const void *file_image);
void AIL_start_3D_sample(H3DSAMPLE sample);
void AIL_stop_3D_sample(H3DSAMPLE sample);
void AIL_resume_3D_sample(H3DSAMPLE sample);
void AIL_set_3D_sample_volume(H3DSAMPLE sample, F32 volume);
S32 AIL_3D_sample_playback_rate(H3DSAMPLE sample);
void AIL_set_3D_sample_playback_rate(H3DSAMPLE sample, S32 rate);
void AIL_set_3D_sample_distances(H3DSAMPLE sample, F32 a, F32 b);
void AIL_set_3D_sample_occlusion(H3DSAMPLE sample, F32 occlusion);
void AIL_set_3D_position(H3DPOBJECT object, F32 x, F32 y, F32 z);
void AIL_set_3D_orientation(H3DPOBJECT object, F32 fx, F32 fy, F32 fz, F32 ux, F32 uy, F32 uz);
SINTa AIL_3D_user_data(H3DSAMPLE sample, U32 index);
void AIL_set_3D_user_data(H3DSAMPLE sample, U32 index, SINTa value);
AIL3DSAMPLECB AIL_register_3D_EOS_callback(H3DSAMPLE sample, AIL3DSAMPLECB cb);

// ------------------------------------------------------------------ streams (music, speech)
HSTREAM AIL_open_stream(HDIGDRIVER dig, const char *filename, S32 stream_mem);
void AIL_close_stream(HSTREAM stream);
void AIL_start_stream(HSTREAM stream);
void AIL_pause_stream(HSTREAM stream, S32 onoff);
void AIL_set_stream_volume_pan(HSTREAM stream, F32 volume, F32 pan);
void AIL_stream_volume_pan(HSTREAM stream, F32 *volume, F32 *pan);
S32 AIL_stream_loop_count(HSTREAM stream);
void AIL_set_stream_loop_count(HSTREAM stream, S32 count);
void AIL_stream_ms_position(HSTREAM stream, S32 *total_ms, S32 *current_ms);
AILSTREAMCB AIL_register_stream_callback(HSTREAM stream, AILSTREAMCB cb);

// ------------------------------------------------------------------ port extension: PCM push streams (Bink audio)
/// Opens a stream fed by the caller with interleaved 16-bit PCM; start it with AIL_start_stream.
HSTREAM Port_AIL_open_pcm_stream(S32 rate, S32 channels);
void Port_AIL_queue_pcm(HSTREAM stream, const int16_t *frames, S32 count);
/// Frames queued but not yet mixed.
S32 Port_AIL_pcm_queued(HSTREAM stream);

// ------------------------------------------------------------------ file helpers
S32 AIL_WAV_info(const void *data, AILSOUNDINFO *info);
/// Decodes IMA ADPCM into a 16-bit PCM WAV image (free with AIL_mem_free_lock).
S32 AIL_decompress_ADPCM(const AILSOUNDINFO *info, void **outdata, U32 *outsize);

// ------------------------------------------------------------------ DirectSound speaker query
#define DSSPEAKER_DIRECTOUT 0x00000000
#define DSSPEAKER_HEADPHONE 0x00000001
#define DSSPEAKER_MONO      0x00000002
#define DSSPEAKER_QUAD      0x00000003
#define DSSPEAKER_STEREO    0x00000004
#define DSSPEAKER_SURROUND  0x00000005
#define DSSPEAKER_5POINT1   0x00000006
#define DSSPEAKER_7POINT1   0x00000007
#define DSSPEAKER_CONFIG(a) ((unsigned char)(a))
struct IDirectSound {
	virtual long GetSpeakerConfig(uint32_t *config) = 0;
	virtual ~IDirectSound() {}
};
typedef IDirectSound *LPDIRECTSOUND;
typedef IDirectSound *AILLPDIRECTSOUND;

#endif

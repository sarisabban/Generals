/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	paudio.h: audio output device. A render callback is pulled from the OS
**	audio thread for interleaved float frames.
**	Backends: CoreAudio AudioQueue (macOS), WASAPI (Windows), ALSA loaded
**	with dlopen (Linux, which also covers PipeWire/PulseAudio via their ALSA
**	plugins), and a null device.
*/
#pragma once
#ifndef PORT_PLATFORM_PAUDIO_H
#define PORT_PLATFORM_PAUDIO_H

#include <cstdint>
#include <functional>

namespace Platform {
namespace Audio {

/// Fill `frames` interleaved frames of `channels` floats in [-1, 1].
typedef std::function<void(float *out, int frames)> RenderCallback;

struct Format { int sampleRate = 44100; int channels = 2; };

/// Opens the default output. Returns false (and plays nothing) if no device
/// is available; the callback is then never called.
bool Open(const Format &requested, RenderCallback callback, Format *actual);
void Close();
bool IsOpen();
/// Speaker layout of the default device (2 = stereo, 6 = 5.1, ...).
int DeviceChannels();

} // namespace Audio
} // namespace Platform

#endif

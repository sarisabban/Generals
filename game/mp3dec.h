/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	mp3dec.h: our own MPEG-1 / MPEG-2 / MPEG-2.5 Layer III decoder
**	(ISO/IEC 11172-3, 13818-3), used on platforms without an OS MP3 decoder.
**	Handles ID3v2 tags, Xing/Info/LAME headers (incl. gapless delay/padding
**	trimming), CRC, bit reservoir, LSF scalefactors, M/S and intensity
**	stereo, long/short/mixed blocks. Output: interleaved int16.
*/
#pragma once
#ifndef PORT_AUDIO_MP3DEC_H
#define PORT_AUDIO_MP3DEC_H

#include "audiodecode.h"
#include <memory>

namespace PortAudio {

/// Returns null if the data is not MPEG audio Layer III.
std::unique_ptr<Decoder> OpenOwnMp3Decoder(std::unique_ptr<Source> source);

} // namespace PortAudio

#endif

/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	lzhl.h: interface of the LZH-Light library the game used for "NOX"
**	compressed blocks. The library's source is not part of the release and
**	the game never writes this format (it writes RefPack "EAR"), so the port
**	keeps the API but provides no codec: decompression reports failure and
**	is logged, and compression is refused so callers fall back.
*/
#pragma once
#ifndef PORT_CODECS_LZHL_H
#define PORT_CODECS_LZHL_H

#include <cstddef>

typedef void *LZHL_CHANDLE;
typedef void *LZHL_DHANDLE;
#define LZHL_CHANDLE_NULL ((LZHL_CHANDLE)0)
#define LZHL_DHANDLE_NULL ((LZHL_DHANDLE)0)

LZHL_CHANDLE LZHLCreateCompressor(void);
size_t LZHLCompressorCalcMaxBuf(size_t rawSize);
size_t LZHLCompress(LZHL_CHANDLE compressor, void *dst, const void *src, size_t srcSize);
void LZHLDestroyCompressor(LZHL_CHANDLE compressor);

LZHL_DHANDLE LZHLCreateDecompressor(void);
int LZHLDecompress(LZHL_DHANDLE decompressor, void *dst, unsigned int *dstSize, void *src, unsigned int *srcSize);
void LZHLDestroyDecompressor(LZHL_DHANDLE decompressor);

#endif

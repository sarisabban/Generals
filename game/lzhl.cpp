#include "compat.h"
/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**	See lzhl.h: API only, no codec (the format is never produced by the game).
*/
#include "lzhl.h"
#include <cstdio>

LZHL_CHANDLE LZHLCreateCompressor(void) { return LZHL_CHANDLE_NULL; }
size_t LZHLCompressorCalcMaxBuf(size_t rawSize) { return rawSize + rawSize / 8 + 64; }
size_t LZHLCompress(LZHL_CHANDLE, void *, const void *, size_t) { return 0; }
void LZHLDestroyCompressor(LZHL_CHANDLE) {}

LZHL_DHANDLE LZHLCreateDecompressor(void)
{
	static bool warned = false;
	if (!warned && getenv("PORT_TRACE")) { fprintf(stderr, "LZH-Light (\"NOX\") data is not supported by this build\n"); warned = true; }
	return LZHL_DHANDLE_NULL;
}
int LZHLDecompress(LZHL_DHANDLE, void *, unsigned int *, void *, unsigned int *) { return 0; }
void LZHLDestroyDecompressor(LZHL_DHANDLE) {}

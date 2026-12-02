/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	zlib.h: the zlib utility API the game uses (compress2 / uncompress), with
**	the Z_PREFIX names the original build selected. Implemented from RFC 1950
**	(zlib) and RFC 1951 (DEFLATE) in Port/Codecs/deflate.cpp; no zlib code.
*/
#pragma once
#ifndef PORT_CODECS_ZLIB_H
#define PORT_CODECS_ZLIB_H

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned char Bytef;
typedef unsigned long uLongf;
typedef unsigned long uLong;

#define Z_OK            0
#define Z_STREAM_END    1
#define Z_NEED_DICT     2
#define Z_ERRNO        (-1)
#define Z_STREAM_ERROR (-2)
#define Z_DATA_ERROR   (-3)
#define Z_MEM_ERROR    (-4)
#define Z_BUF_ERROR    (-5)
#define Z_VERSION_ERROR (-6)

#define Z_NO_COMPRESSION      0
#define Z_BEST_SPEED          1
#define Z_BEST_COMPRESSION    9
#define Z_DEFAULT_COMPRESSION (-1)

/// zlib-format compression. *destLen is the buffer size on input and the
/// compressed size on output.
int z_compress2(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen, int level);
int z_compress(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen);
/// zlib-format decompression. *destLen is the buffer size on input and the
/// decompressed size on output.
int z_uncompress(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen);
/// Raw DEFLATE (RFC 1951, no zlib header or checksum), e.g. the body of a gzip file.
int z_inflate_raw(Bytef *dest, uLongf *destLen, const Bytef *source, uLong sourceLen);
uLong z_compressBound(uLong sourceLen);
uLong z_adler32(uLong adler, const Bytef *buf, unsigned int len);

#ifndef Z_PREFIX
#	define compress2 z_compress2
#	define compress z_compress
#	define uncompress z_uncompress
#	define compressBound z_compressBound
#	define adler32 z_adler32
#endif

#ifdef __cplusplus
}
#endif

#endif

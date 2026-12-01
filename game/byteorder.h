/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	byteorder.h: host <-> network byte order without the socket headers.
**	All supported targets are little-endian.
*/
#pragma once
#ifndef PORT_COMPAT_BYTEORDER_H
#define PORT_COMPAT_BYTEORDER_H

#include <cstdint>

inline uint32_t Port_htonl(uint32_t v) { return __builtin_bswap32(v); }
inline uint32_t Port_ntohl(uint32_t v) { return __builtin_bswap32(v); }
inline uint16_t Port_htons(uint16_t v) { return __builtin_bswap16(v); }
inline uint16_t Port_ntohs(uint16_t v) { return __builtin_bswap16(v); }

#endif

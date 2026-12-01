/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	GameSpy HTTP (ghttp) API subset used by the game (MOTD, config and patch
**	checks). Implemented in Port/Online with a small HTTP/1.1 client over the
**	platform sockets. Nothing here is GameSpy code.
*/
#pragma once
#ifndef PORT_GAMESPY_GHTTP_H
#define PORT_GAMESPY_GHTTP_H

#ifdef __cplusplus
extern "C" {
#endif

typedef int GHTTPBool;
#define GHTTPFalse 0
#define GHTTPTrue  1

typedef int GHTTPRequest;
#define GHTTPInvalidRequest (-1)

typedef enum {
	GHTTPSuccess,
	GHTTPOutOfMemory,
	GHTTPBufferOverflow,
	GHTTPParseURLFailed,
	GHTTPHostLookupFailed,
	GHTTPSocketFailed,
	GHTTPConnectFailed,
	GHTTPBadResponse,
	GHTTPRequestRejected,
	GHTTPUnauthorized,
	GHTTPForbidden,
	GHTTPFileNotFound,
	GHTTPServerError,
	GHTTPFileWriteFailed,
	GHTTPFileReadFailed,
	GHTTPFileIncomplete,
	GHTTPFileToBig,
	GHTTPEncryptionError,
	GHTTPRequestCancelled
} GHTTPResult;

/// Called once when a request finishes. Return GHTTPTrue to let the library
/// free the buffer.
typedef GHTTPBool (*ghttpCompletedCallback)(GHTTPRequest request, GHTTPResult result, char *buffer, int bufferLen, void *param);

void ghttpStartup(void);
void ghttpCleanup(void);
void ghttpThink(void);
GHTTPBool ghttpSetProxy(const char *server);
GHTTPRequest ghttpGet(const char *URL, GHTTPBool blocking, ghttpCompletedCallback completedCallback, void *param);
GHTTPRequest ghttpHead(const char *URL, GHTTPBool blocking, ghttpCompletedCallback completedCallback, void *param);
const char *ghttpGetHeaders(GHTTPRequest request);

#ifdef __cplusplus
}
#endif

#endif

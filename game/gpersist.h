/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	GameSpy persistent storage (gstats/gpersist) API subset used by the
**	game's PersistentStorageThread (player stats, locale, preorder flag).
**	Implemented in Port/Online against the lobby server's stats store.
**	Nothing here is GameSpy code.
*/
#pragma once
#ifndef PORT_GAMESPY_GPERSIST_H
#define PORT_GAMESPY_GPERSIST_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { pd_private_ro, pd_private_rw, pd_public_ro, pd_public_rw } persisttype_t;

#define GE_NOERROR 0
#define GE_NODNS   1
#define GE_NOSOCKET 2
#define GE_NOCONNECT 3
#define GE_BADDATA 4
#define GE_DATAERROR 5
#define GE_CONNECTING 6

extern char gcd_gamename[];
extern char gcd_secret_key[];

typedef void (*PersAuthCallbackFn)(int localid, int profileid, int authenticated, char *errmsg, void *instance);
typedef void (*PersDataCallbackFn)(int localid, int profileid, persisttype_t type, int index, int success, char *data, int len, void *instance);
typedef void (*PersDataSaveCallbackFn)(int localid, int profileid, persisttype_t type, int index, int success, void *instance);

int InitStatsConnection(int gameport);
int IsStatsConnected(void);
void CloseStatsConnection(void);
char *GetChallenge(void *unused);
char *GenerateAuth(char *challenge, char *password, char response[33]);
void PreAuthenticatePlayerPM(int localid, int profileid, char *challengeresponse, PersAuthCallbackFn callback, void *instance);
void PreAuthenticatePlayerCD(int localid, const char *nick, const char *keyhash, char *challengeresponse, PersAuthCallbackFn callback, void *instance);
void GetPersistDataValues(int localid, int profileid, persisttype_t type, int index, const char *keys, PersDataCallbackFn callback, void *instance);
void SetPersistDataValues(int localid, int profileid, persisttype_t type, int index, const char *keyvalues, PersDataSaveCallbackFn callback, void *instance);
int PersistThink(void);

// Game reporting (gstats) used to submit match results.
#define SNAP_UPDATE 0
#define SNAP_FINAL  1
typedef struct PortGameReport *statsgame_t;
statsgame_t NewGame(int usebucket);
int SendGameSnapShot(statsgame_t game, const char *snapshot, int final);
void FreeGame(statsgame_t game);

#ifdef __cplusplus
}
#endif

#endif

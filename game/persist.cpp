#include "compat.h"
/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	persist.cpp: persistent storage and game reporting (GameSpy/gstats/
**	gpersist.h) on the lobby server's stats store. Results are delivered from
**	PersistThink(), as with the original SDK.
*/
#include "gpersist.h"
#include "wire.h"

#include <cstring>
#include <mutex>
#include <string>

using namespace PortOnline;

char gcd_gamename[64] = "";
char gcd_secret_key[64] = "";

struct PortGameReport { int bucket; };

namespace {
std::recursive_mutex g_mutex;	// the storage thread owns the connection; guards odd cross-thread use
Client g_net;
bool g_connected = false;
char g_challenge[64] = "";
PortGameReport g_currentGame = { 0 };
}

int InitStatsConnection(int)
{
	std::lock_guard<std::recursive_mutex> l(g_mutex);
	if (g_connected && g_net.isConnected()) return GE_NOERROR;
	SocketsInit();
	if (!g_net.connect()) { g_connected = false; return GE_NOCONNECT; }
	g_connected = true;
	strncpy(g_challenge, g_net.challenge().c_str(), sizeof(g_challenge) - 1);
	g_challenge[sizeof(g_challenge) - 1] = 0;
	return GE_NOERROR;
}

int IsStatsConnected(void)
{
	std::lock_guard<std::recursive_mutex> l(g_mutex);
	return g_connected && g_net.isConnected() ? 1 : 0;
}

void CloseStatsConnection(void)
{
	std::lock_guard<std::recursive_mutex> l(g_mutex);
	g_net.close();
	g_connected = false;
}

char *GetChallenge(void *)
{
	return g_challenge;
}

char *GenerateAuth(char *challenge, char *password, char response[33])
{
	std::string r = Md5Hex(std::string(challenge ? challenge : "") + Md5Hex(password ? password : ""));
	memcpy(response, r.c_str(), 33);
	return response;
}

void PreAuthenticatePlayerPM(int localid, int profileid, char *challengeresponse, PersAuthCallbackFn callback, void *instance)
{
	std::lock_guard<std::recursive_mutex> l(g_mutex);
	if (!g_connected) { if (callback) callback(localid, profileid, 0, (char *)"Not connected", instance); return; }
	g_net.post("ps.authpm", { Str(profileid), challengeresponse ? challengeresponse : "" }, [=](const Fields &r) {
		std::string msg = r.size() > 1 && r[0] != "ok" ? r[1] : std::string();
		if (callback) callback(localid, profileid, !r.empty() && r[0] == "ok", &msg[0], instance);
	});
}

void PreAuthenticatePlayerCD(int localid, const char *nick, const char *keyhash, char *challengeresponse, PersAuthCallbackFn callback, void *instance)
{
	std::lock_guard<std::recursive_mutex> l(g_mutex);
	if (!g_connected) { if (callback) callback(localid, 0, 0, (char *)"Not connected", instance); return; }
	g_net.post("ps.authcd", { nick ? nick : "", keyhash ? keyhash : "", challengeresponse ? challengeresponse : "" }, [=](const Fields &r) {
		bool ok = !r.empty() && r[0] == "ok";
		std::string msg = !ok && r.size() > 1 ? r[1] : std::string();
		if (callback) callback(localid, ok && r.size() > 1 ? ToInt(r[1]) : 0, ok, &msg[0], instance);
	});
}

void GetPersistDataValues(int localid, int profileid, persisttype_t type, int index, const char *keys, PersDataCallbackFn callback, void *instance)
{
	std::lock_guard<std::recursive_mutex> l(g_mutex);
	if (!g_connected) { if (callback) callback(localid, profileid, type, index, 0, (char *)"", 0, instance); return; }
	g_net.post("ps.get", { Str(profileid), Str(type), Str(index), keys ? keys : "" }, [=](const Fields &r) {
		bool ok = !r.empty() && r[0] == "ok";
		std::string data = ok && r.size() > 1 ? r[1] : std::string();
		if (callback) callback(localid, profileid, type, index, ok, &data[0], (int)data.size(), instance);
	});
}

void SetPersistDataValues(int localid, int profileid, persisttype_t type, int index, const char *keyvalues, PersDataSaveCallbackFn callback, void *instance)
{
	std::lock_guard<std::recursive_mutex> l(g_mutex);
	if (!g_connected) { if (callback) callback(localid, profileid, type, index, 0, instance); return; }
	g_net.post("ps.set", { Str(profileid), Str(type), Str(index), keyvalues ? keyvalues : "" }, [=](const Fields &r) {
		if (callback) callback(localid, profileid, type, index, !r.empty() && r[0] == "ok", instance);
	});
}

int PersistThink(void)
{
	std::lock_guard<std::recursive_mutex> l(g_mutex);
	if (!g_connected) return 0;
	if (!g_net.dispatch(nullptr) || !g_net.isConnected()) {
		g_connected = false;
		g_net.close();
		return 0;
	}
	return 1;
}

statsgame_t NewGame(int usebucket)
{
	g_currentGame.bucket = usebucket;
	return &g_currentGame;
}

int SendGameSnapShot(statsgame_t, const char *snapshot, int final)
{
	std::lock_guard<std::recursive_mutex> l(g_mutex);
	if (!g_connected) return GE_NOCONNECT;
	Fields r;
	if (!g_net.call("ps.report", { Str(final), snapshot ? snapshot : "" }, r)) return GE_NOCONNECT;
	return !r.empty() && r[0] == "ok" ? GE_NOERROR : GE_DATAERROR;
}

void FreeGame(statsgame_t) {}

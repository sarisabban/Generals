#include "compat.h"
/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	gp.cpp: the Presence & Messaging API (GameSpy/GP/GP.h) on the open lobby
**	protocol: accounts, buddy lists, buddy status and messages.
*/
#include "gp.h"
#include "wire.h"

#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace PortOnline;

namespace {

enum { CB_ERROR, CB_REQUEST, CB_STATUS, CB_MESSAGE, CB_INVITE, CB_COUNT };

struct GPImpl {
	Client net;
	bool connected = false;
	GPProfile profile = 0;
	struct Callback { GPCallback fn = nullptr; void *param = nullptr; } cbs[CB_COUNT];
	std::vector<GPBuddyStatus> buddies;
	struct Info { std::string nick, email; };
	std::map<GPProfile, Info> info;
};

GPImpl *G(GPConnection *c) { return c ? (GPImpl *)*c : nullptr; }

void copyStr(char *dst, size_t size, const std::string &src)
{
	strncpy(dst, src.c_str(), size - 1);
	dst[size - 1] = 0;
}

void raiseError(GPConnection *con, GPResult result, GPErrorCode code, const char *text, GPEnum fatal)
{
	GPImpl *g = G(con);
	if (!g || !g->cbs[CB_ERROR].fn) return;
	GPErrorArg arg;
	arg.result = result;
	arg.errorCode = code;
	std::string s = text ? text : "";
	arg.errorString = &s[0];
	arg.fatal = fatal;
	g->cbs[CB_ERROR].fn(con, &arg, g->cbs[CB_ERROR].param);
}

void lost(GPConnection *con)
{
	GPImpl *g = G(con);
	if (!g->connected) return;
	g->connected = false;
	g->net.close();
	raiseError(con, GP_NETWORK_ERROR, GP_CONNECTION_CLOSED, "The connection to the lobby server was closed", GP_FATAL);
}

void onEvent(GPConnection *con, const Fields &e)
{
	GPImpl *g = G(con);
	auto arg = [&](size_t i) { return i < e.size() ? e[i] : std::string(); };
	const std::string &n = e[0];
	GPProfile who = ToInt(arg(1));
	if (n == "gp.status") {
		// profile status statusString location ip port nick email
		g->info[who] = { arg(7), arg(8) };
		int index = -1;
		for (size_t i = 0; i < g->buddies.size(); ++i) if (g->buddies[i].profile == who) index = (int)i;
		if (index < 0) { g->buddies.push_back(GPBuddyStatus()); index = (int)g->buddies.size() - 1; memset(&g->buddies.back(), 0, sizeof(GPBuddyStatus)); }
		GPBuddyStatus &b = g->buddies[(size_t)index];
		b.profile = who;
		b.status = (GPEnum)ToInt(arg(2));
		copyStr(b.statusString, sizeof(b.statusString), arg(3));
		copyStr(b.locationString, sizeof(b.locationString), arg(4));
		b.ip = ToUInt(arg(5));
		b.port = ToInt(arg(6));
		if (g->cbs[CB_STATUS].fn) {
			GPRecvBuddyStatusArg a;
			a.profile = who;
			a.date = 0;
			a.index = index;
			g->cbs[CB_STATUS].fn(con, &a, g->cbs[CB_STATUS].param);
		}
	} else if (n == "gp.req") {
		// profile date reason nick email
		g->info[who] = { arg(4), arg(5) };
		if (g->cbs[CB_REQUEST].fn) {
			GPRecvBuddyRequestArg a;
			memset(&a, 0, sizeof(a));
			a.profile = who;
			a.date = ToUInt(arg(2));
			copyStr(a.reason, sizeof(a.reason), arg(3));
			g->cbs[CB_REQUEST].fn(con, &a, g->cbs[CB_REQUEST].param);
		}
	} else if (n == "gp.msg") {
		// profile date text nick email
		g->info[who] = { arg(4), arg(5) };
		if (g->cbs[CB_MESSAGE].fn) {
			std::string text = arg(3);
			GPRecvBuddyMessageArg a;
			a.profile = who;
			a.date = ToUInt(arg(2));
			a.message = &text[0];
			g->cbs[CB_MESSAGE].fn(con, &a, g->cbs[CB_MESSAGE].param);
		}
	}
}

GPResult login(GPConnection *con, const char *cmd, const char nick[], const char email[], const char password[],
	GPCallback callback, void *param, bool newUser)
{
	GPImpl *g = G(con);
	if (!g || !nick || !password) return GP_PARAMETER_ERROR;
	if (g->connected) gpDisconnect(con);
	GPConnectResponseArg resp;
	resp.profile = 0;
	if (!g->net.connect()) {
		raiseError(con, GP_NETWORK_ERROR, GP_LOGIN_CONNECTION_FAILED, "Could not connect to the lobby server", GP_NON_FATAL);
		resp.result = GP_NETWORK_ERROR;
		if (callback) callback(con, &resp, param);
		return GP_NETWORK_ERROR;
	}
	std::string pw = newUser ? Md5Hex(password) : Md5Hex(g->net.challenge() + Md5Hex(password));
	Fields r;
	if (!g->net.call(cmd, { nick, email ? email : "", pw }, r) || r.empty()) {
		g->net.close();
		raiseError(con, GP_NETWORK_ERROR, GP_LOGIN_TIMEOUT, "The lobby server did not answer", GP_NON_FATAL);
		resp.result = GP_NETWORK_ERROR;
		if (callback) callback(con, &resp, param);
		return GP_NETWORK_ERROR;
	}
	if (r[0] != "ok") {
		g->net.close();
		GPErrorCode code = (GPErrorCode)(r.size() > 1 ? ToInt(r[1]) : GP_LOGIN);
		raiseError(con, GP_SERVER_ERROR, code, "Login rejected", GP_NON_FATAL);
		resp.result = GP_SERVER_ERROR;
		if (callback) callback(con, &resp, param);
		return GP_SERVER_ERROR;
	}
	g->connected = true;
	g->profile = r.size() > 1 ? ToInt(r[1]) : 0;
	g->buddies.clear();
	g->info[g->profile] = { nick, email ? email : "" };
	resp.result = GP_NO_ERROR;
	resp.profile = g->profile;
	if (callback) callback(con, &resp, param);
	return GP_NO_ERROR;
}

bool post(GPConnection *con, const std::string &cmd, const Fields &args)
{
	GPImpl *g = G(con);
	if (!g || !g->connected) return false;
	g->net.post(cmd, args);
	return true;
}

} // namespace

GPResult gpInitialize(GPConnection *connection, int)
{
	if (!connection) return GP_PARAMETER_ERROR;
	SocketsInit();
	*connection = new GPImpl;
	return GP_NO_ERROR;
}

void gpDestroy(GPConnection *connection)
{
	GPImpl *g = G(connection);
	if (!g) return;
	gpDisconnect(connection);
	delete g;
	*connection = nullptr;
}

GPResult gpProcess(GPConnection *connection)
{
	GPImpl *g = G(connection);
	if (!g) return GP_PARAMETER_ERROR;
	if (!g->connected) return GP_NO_ERROR;
	bool ok = g->net.dispatch([&](const Fields &e) { onEvent(connection, e); });
	if (!ok || !g->net.isConnected()) lost(connection);
	return GP_NO_ERROR;
}

GPResult gpSetCallback(GPConnection *connection, GPEnum func, GPCallback callback, void *param)
{
	GPImpl *g = G(connection);
	if (!g) return GP_PARAMETER_ERROR;
	int slot;
	switch (func) {
	case GP_ERROR: slot = CB_ERROR; break;
	case GP_RECV_BUDDY_REQUEST: slot = CB_REQUEST; break;
	case GP_RECV_BUDDY_STATUS: slot = CB_STATUS; break;
	case GP_RECV_BUDDY_MESSAGE: slot = CB_MESSAGE; break;
	case GP_RECV_GAME_INVITE: slot = CB_INVITE; break;
	default: return GP_PARAMETER_ERROR;
	}
	g->cbs[slot].fn = callback;
	g->cbs[slot].param = param;
	return GP_NO_ERROR;
}

GPResult gpConnect(GPConnection *connection, const char nick[], const char email[], const char password[],
	GPEnum, GPEnum, GPCallback callback, void *param)
{
	return login(connection, "gp.login", nick, email, password, callback, param, false);
}

GPResult gpConnectNewUser(GPConnection *connection, const char nick[], const char email[], const char password[],
	GPEnum, GPEnum, GPCallback callback, void *param)
{
	return login(connection, "gp.newuser", nick, email, password, callback, param, true);
}

void gpDisconnect(GPConnection *connection)
{
	GPImpl *g = G(connection);
	if (!g || !g->connected) return;
	g->net.post("gp.logout", {});
	Fields ignore;
	g->net.call("ping", {}, ignore, 2000);
	g->net.close();
	g->connected = false;
	g->buddies.clear();
}

GPResult gpIsConnected(GPConnection *connection, GPEnum *connected)
{
	GPImpl *g = G(connection);
	if (!g || !connected) return GP_PARAMETER_ERROR;
	*connected = g->connected ? GP_CONNECTED : GP_NOT_CONNECTED;
	return GP_NO_ERROR;
}

GPResult gpGetInfo(GPConnection *connection, GPProfile profile, GPEnum checkCache, GPEnum, GPCallback callback, void *param)
{
	GPImpl *g = G(connection);
	if (!g) return GP_PARAMETER_ERROR;
	GPGetInfoResponseArg arg;
	memset(&arg, 0, sizeof(arg));
	arg.profile = profile;
	auto it = g->info.find(profile);
	if (checkCache == GP_CHECK_CACHE && it != g->info.end()) {
		arg.result = GP_NO_ERROR;
		copyStr(arg.nick, sizeof(arg.nick), it->second.nick);
		copyStr(arg.email, sizeof(arg.email), it->second.email);
	} else {
		Fields r;
		if (g->connected && g->net.call("gp.info", { Str(profile) }, r) && r.size() >= 4 && r[0] == "ok") {
			arg.result = GP_NO_ERROR;
			g->info[profile] = { r[2], r[3] };
			copyStr(arg.nick, sizeof(arg.nick), r[2]);
			copyStr(arg.email, sizeof(arg.email), r[3]);
			if (r.size() > 4) copyStr(arg.countrycode, sizeof(arg.countrycode), r[4]);
		} else {
			arg.result = GP_SERVER_ERROR;
		}
	}
	arg.sex = GP_PAT;
	if (callback) callback(connection, &arg, param);
	return arg.result;
}

GPResult gpSetInfoMask(GPConnection *connection, GPEnum) { return G(connection) ? GP_NO_ERROR : GP_PARAMETER_ERROR; }

GPResult gpSendBuddyRequest(GPConnection *connection, GPProfile profile, const char reason[])
{
	return post(connection, "gp.addbuddy", { Str(profile), reason ? reason : "" }) ? GP_NO_ERROR : GP_NETWORK_ERROR;
}

GPResult gpAuthBuddyRequest(GPConnection *connection, GPProfile profile)
{
	return post(connection, "gp.auth", { Str(profile) }) ? GP_NO_ERROR : GP_NETWORK_ERROR;
}

GPResult gpDenyBuddyRequest(GPConnection *connection, GPProfile profile)
{
	return post(connection, "gp.deny", { Str(profile) }) ? GP_NO_ERROR : GP_NETWORK_ERROR;
}

GPResult gpDeleteBuddy(GPConnection *connection, GPProfile profile)
{
	GPImpl *g = G(connection);
	if (!post(connection, "gp.delbuddy", { Str(profile) })) return GP_NETWORK_ERROR;
	for (size_t i = 0; i < g->buddies.size(); ++i)
		if (g->buddies[i].profile == profile) { g->buddies.erase(g->buddies.begin() + (long)i); break; }
	return GP_NO_ERROR;
}

GPResult gpGetBuddyIndex(GPConnection *connection, GPProfile profile, int *index)
{
	GPImpl *g = G(connection);
	if (!g || !index) return GP_PARAMETER_ERROR;
	*index = -1;
	for (size_t i = 0; i < g->buddies.size(); ++i) if (g->buddies[i].profile == profile) *index = (int)i;
	return GP_NO_ERROR;
}

GPResult gpGetBuddyStatus(GPConnection *connection, int index, GPBuddyStatus *status)
{
	GPImpl *g = G(connection);
	if (!g || !status || index < 0 || index >= (int)g->buddies.size()) return GP_PARAMETER_ERROR;
	*status = g->buddies[(size_t)index];
	return GP_NO_ERROR;
}

GPResult gpSetStatus(GPConnection *connection, GPEnum status, const char statusString[], const char locationString[])
{
	return post(connection, "gp.status", { Str(status), statusString ? statusString : "", locationString ? locationString : "" })
		? GP_NO_ERROR : GP_NETWORK_ERROR;
}

GPResult gpSendBuddyMessage(GPConnection *connection, GPProfile profile, const char message[])
{
	return post(connection, "gp.msg", { Str(profile), message ? message : "" }) ? GP_NO_ERROR : GP_NETWORK_ERROR;
}

GPResult gpDeleteProfile(GPConnection *connection)
{
	GPImpl *g = G(connection);
	if (!g || !g->connected) return GP_NETWORK_ERROR;
	Fields r;
	if (!g->net.call("gp.delete", {}, r)) { lost(connection); return GP_NETWORK_ERROR; }
	// the server closes the connection; gpProcess reports it as a fatal disconnect
	return GP_NO_ERROR;
}

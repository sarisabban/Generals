#include "compat.h"
/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	peer.cpp: the Peer / Server Browser / QR2 API (GameSpy/Peer/Peer.h) on the
**	open lobby protocol. Callbacks run on the calling thread, from the API
**	call itself (requests the game makes "blocking") or from peerThink().
*/
#include "peer.h"
#include "wire.h"

#include <cctype>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace PortOnline;

// ================================================================== QR2 key registry and buffers
const char *qr2_registered_key_list[MAX_REGISTERED_KEYS] = {
	"", "hostname", "gamename", "gamever", "hostport", "mapname", "gametype", "gamevariant", "numplayers", "numteams",
	"maxplayers", "gamemode", "teamplay", "fraglimit", "teamfraglimit", "timeelapsed", "timelimit", "roundtime",
	"roundelapsed", "password", "groupid", "player_", "score_", "skill_", "ping_", "team_", "deaths_", "pid_",
	"team_t", "score_t"
};

struct PortQR2Buffer { std::string value; };
struct PortQR2KeyBuffer { std::vector<int> keys; };

namespace {
int icmp(const char *a, const char *b)
{
	for (;; ++a, ++b) {
		int ca = tolower((unsigned char)*a), cb = tolower((unsigned char)*b);
		if (ca != cb || !ca) return ca - cb;
	}
}
std::map<int, std::string> &registeredKeys()
{
	static std::map<int, std::string> keys;	// owns strings for qr2_registered_key_list
	return keys;
}
uint32_t g_chatLocalIP = 0;
}

void qr2_register_key(int keyid, const char *key)
{
	if (keyid < NUM_RESERVED_KEYS || keyid >= MAX_REGISTERED_KEYS || !key) return;
	std::string &s = registeredKeys()[keyid];
	s = key;
	qr2_registered_key_list[keyid] = s.c_str();
}

void qr2_buffer_add(qr2_buffer_t outbuf, const char *value)
{
	if (outbuf) outbuf->value = value ? value : "";
}

void qr2_buffer_add_int(qr2_buffer_t outbuf, int value)
{
	if (outbuf) outbuf->value = std::to_string(value);
}

void qr2_keybuffer_add(qr2_keybuffer_t keybuffer, int keyid)
{
	if (keybuffer && keyid > 0 && keyid < MAX_REGISTERED_KEYS) keybuffer->keys.push_back(keyid);
}

void chatSetLocalIP(unsigned int ip) { g_chatLocalIP = ip; }

namespace { int g_qr2Hosting = 0; }
/// Debug overlay in the game's lobby menus: 1 while a staging room is being reported.
extern "C" int getQR2HostingStatus(void) { return g_qr2Hosting; }

// ================================================================== server browser entries
namespace {
struct ServerEntry : public PortSBServer {
	int id = 0;
	std::string name;
	bool staging = true;
	uint32_t publicIP = 0, privateIP = 0;
	uint16_t privatePort = 0;
	std::map<std::string, std::string> keys;
};

ServerEntry *E(SBServer s) { return static_cast<ServerEntry *>(s); }

const std::string *findKey(SBServer server, const std::string &key)
{
	if (!server || !server->keyvals) return nullptr;
	auto &k = E(server)->keys;
	auto it = k.find(key);
	return it == k.end() ? nullptr : &it->second;
}
}

const char *SBServerGetStringValue(SBServer server, const char *key, const char *def)
{
	const std::string *v = key ? findKey(server, key) : nullptr;
	return v ? v->c_str() : def;
}

int SBServerGetIntValue(SBServer server, const char *key, int def)
{
	const std::string *v = key ? findKey(server, key) : nullptr;
	return v && !v->empty() ? atoi(v->c_str()) : def;
}

static std::string playerKey(int playernum, const char *key)
{
	std::string k = key ? key : "";
	if (!k.empty() && k.back() == '_') k.pop_back();
	return k + "_" + std::to_string(playernum);
}

const char *SBServerGetPlayerStringValue(SBServer server, int playernum, const char *key, const char *def)
{
	const std::string *v = findKey(server, playerKey(playernum, key));
	return v ? v->c_str() : def;
}

int SBServerGetPlayerIntValue(SBServer server, int playernum, const char *key, int def)
{
	const std::string *v = findKey(server, playerKey(playernum, key));
	return v && !v->empty() ? atoi(v->c_str()) : def;
}

unsigned int SBServerGetPublicInetAddress(SBServer server) { return server ? E(server)->publicIP : 0; }
unsigned int SBServerGetPrivateInetAddress(SBServer server) { return server ? E(server)->privateIP : 0; }
unsigned short SBServerGetPublicQueryPort(SBServer server) { return server ? E(server)->privatePort : 0; }
unsigned short SBServerGetPrivateQueryPort(SBServer server) { return server ? E(server)->privatePort : 0; }
PEERBool SBServerHasBasicKeys(SBServer server) { return server && server->keyvals && !E(server)->keys.empty() ? PEERTrue : PEERFalse; }
PEERBool SBServerHasFullKeys(SBServer server) { return SBServerHasBasicKeys(server); }

void SBServerEnumKeys(SBServer server, SBServerKeyEnumFn KeyFn, void *instance)
{
	if (!server || !server->keyvals || !KeyFn) return;
	for (auto &kv : E(server)->keys) {
		std::string k = kv.first, v = kv.second;
		KeyFn(&k[0], &v[0], instance);
	}
}

// ================================================================== peer object
namespace {

struct Member {
	std::string nick;
	int flags = 0;
	uint32_t ip = 0;
	int profile = 0;
	std::map<std::string, std::string> globalKeys, roomKeys;
};

struct RoomState {
	bool in = false;
	int id = 0;
	std::vector<Member> members;
	Member *find(const std::string &nick)
	{
		for (auto &m : members) if (icmp(m.nick.c_str(), nick.c_str()) == 0) return &m;
		return nullptr;
	}
};

struct PeerImpl {
	PEERCallbacks cb;
	Client net;
	std::string title, nick;
	int profile = 0;
	bool connected = false;
	RoomState rooms[NumRooms];
	struct Known { uint32_t ip = 0; int profile = 0; std::map<std::string, std::string> globalKeys; };
	std::map<std::string, Known> players;	///< lower-case nick
	// hosting
	bool hosting = false, stateDirty = false;
	uint64_t lastReport = 0;
	// game listing
	bool listing = false, listComplete = false;
	peerListingGamesCallback listCb = nullptr;
	void *listParam = nullptr;
	std::map<int, std::unique_ptr<ServerEntry>> servers;
	// nick retry during connect
	bool retryAnswered = false;
	std::string retryNick;
	bool retryCancel = false;

	static std::string lower(const std::string &s)
	{
		std::string o = s;
		for (char &c : o) c = (char)tolower((unsigned char)c);
		return o;
	}

	void learn(const Member &m)
	{
		Known &k = players[lower(m.nick)];
		k.ip = m.ip;
		k.profile = m.profile;
		for (auto &kv : m.globalKeys) k.globalKeys[kv.first] = kv.second;
	}

	/// Parses one member record at f[pos...]; advances pos.
	static bool parseMember(const Fields &f, size_t &pos, Member &m)
	{
		if (pos + 5 > f.size()) return false;
		m.nick = f[pos++];
		m.flags = ToInt(f[pos++]);
		m.ip = ToUInt(f[pos++]);
		m.profile = ToInt(f[pos++]);
		int ng = ToInt(f[pos++]);
		for (int i = 0; i < ng && pos + 2 <= f.size(); ++i, pos += 2) m.globalKeys[f[pos]] = f[pos + 1];
		if (pos >= f.size()) return false;
		int nr = ToInt(f[pos++]);
		for (int i = 0; i < nr && pos + 2 <= f.size(); ++i, pos += 2) m.roomKeys[f[pos]] = f[pos + 1];
		return true;
	}

	void setMembers(RoomType type, int id, const Fields &f, size_t pos)
	{
		RoomState &r = rooms[type];
		r.in = true;
		r.id = id;
		r.members.clear();
		int n = pos < f.size() ? ToInt(f[pos++]) : 0;
		for (int i = 0; i < n; ++i) {
			Member m;
			if (!parseMember(f, pos, m)) break;
			learn(m);
			r.members.push_back(std::move(m));
		}
	}

	void leaveLocal(RoomType type)
	{
		rooms[type] = RoomState();
		if (type == StagingRoom) hosting = false;
	}

	ServerEntry *entryFromEvent(const Fields &f, size_t pos)
	{
		// id name staging publicIP privateIP privatePort nkeys (k v)*
		if (pos + 7 > f.size()) return nullptr;
		int id = ToInt(f[pos]);
		std::unique_ptr<ServerEntry> &slot = servers[id];
		if (!slot) slot = std::make_unique<ServerEntry>();
		ServerEntry *e = slot.get();
		e->id = id;
		e->name = f[pos + 1];
		e->staging = f[pos + 2] == "1";
		e->publicIP = ToUInt(f[pos + 3]);
		e->privateIP = ToUInt(f[pos + 4]);
		e->privatePort = (uint16_t)ToInt(f[pos + 5]);
		int n = ToInt(f[pos + 6]);
		e->keys.clear();
		size_t p = pos + 7;
		for (int i = 0; i < n && p + 2 <= f.size(); ++i, p += 2) e->keys[f[p]] = f[p + 1];
		e->keyvals = &e->keys;
		return e;
	}

	void report(PEER peer)
	{
		if (!hosting || !connected) return;
		Fields kv;
		int count = 0;
		auto add = [&](const std::string &k, const std::string &v) { kv.push_back(k); kv.push_back(v); ++count; };
		if (cb.qrKeyList && cb.qrServerKey) {
			PortQR2KeyBuffer keys;
			cb.qrKeyList(peer, key_server, &keys, cb.param);
			for (int key : keys.keys) {
				PortQR2Buffer b;
				cb.qrServerKey(peer, key, &b, cb.param);
				if (!hosting) return;	// the game may stop hosting from inside its callbacks
				add(qr2_registered_key_list[key] ? qr2_registered_key_list[key] : "", b.value);
			}
		}
		if (cb.qrKeyList && cb.qrPlayerKey && cb.qrCount) {
			int n = cb.qrCount(peer, key_player, cb.param);
			PortQR2KeyBuffer keys;
			cb.qrKeyList(peer, key_player, &keys, cb.param);
			for (int i = 0; i < n; ++i) {
				for (int key : keys.keys) {
					PortQR2Buffer b;
					cb.qrPlayerKey(peer, key, i, &b, cb.param);
					if (!hosting) return;
					std::string name = qr2_registered_key_list[key] ? qr2_registered_key_list[key] : "";
					if (!name.empty() && name.back() == '_') name.pop_back();
					add(name + "_" + std::to_string(i), b.value);
				}
			}
			add("numplayers", std::to_string(n));
		}
		Fields args{ Str(count) };
		args.insert(args.end(), kv.begin(), kv.end());
		net.post("peer.report", args);
		g_qr2Hosting = 1;
		lastReport = NowMs();
		stateDirty = false;
	}

	void lost(PEER peer)
	{
		bool was = connected;
		connected = false;
		for (int t = 0; t < NumRooms; ++t) rooms[t] = RoomState();
		hosting = false;
		listing = false;
		net.close();
		if (was && cb.disconnected) cb.disconnected(peer, "Connection to the lobby server was lost", cb.param);
	}

	/// The SDK delivers UTM commands without the trailing '/' senders add
	/// ("NAT/" arrives as "NAT"), which is what the game compares against.
	static std::string utmCommand(std::string c)
	{
		if (!c.empty() && c.back() == '/') c.pop_back();
		return c;
	}

	void onEvent(PEER peer, const Fields &e)
	{
		const std::string &n = e[0];
		auto arg = [&](size_t i) { return i < e.size() ? e[i] : std::string(); };
		auto roomOf = [&](size_t i) { int t = ToInt(arg(i)); return (t >= 0 && t < NumRooms) ? (RoomType)t : TitleRoom; };
		if (n == "peer.join") {
			RoomType type = roomOf(1);
			size_t pos = 2;
			Member m;
			if (!parseMember(e, pos, m) || !rooms[type].in) return;
			learn(m);
			if (!rooms[type].find(m.nick)) rooms[type].members.push_back(m);
			if (cb.playerJoined) cb.playerJoined(peer, type, m.nick.c_str(), cb.param);
		} else if (n == "peer.left") {
			RoomType type = roomOf(1);
			std::string who = arg(2);
			auto &ms = rooms[type].members;
			for (size_t i = 0; i < ms.size(); ++i) if (icmp(ms[i].nick.c_str(), who.c_str()) == 0) { ms.erase(ms.begin() + (long)i); break; }
			if (cb.playerLeft) cb.playerLeft(peer, type, who.c_str(), arg(3).c_str(), cb.param);
		} else if (n == "peer.flags") {
			RoomType type = roomOf(1);
			if (Member *m = rooms[type].find(arg(2))) m->flags = ToInt(arg(4));
			if (cb.playerFlagsChanged) cb.playerFlagsChanged(peer, type, arg(2).c_str(), ToInt(arg(3)), ToInt(arg(4)), cb.param);
			if (cb.readyChanged) cb.readyChanged(peer, arg(2).c_str(), (ToInt(arg(4)) & PEER_FLAG_READY) ? PEERTrue : PEERFalse, cb.param);
		} else if (n == "peer.roommsg") {
			std::string text = arg(4);	// the game tokenises the text in place
			if (cb.roomMessage) cb.roomMessage(peer, roomOf(1), arg(2).c_str(), &text[0], (MessageType)ToInt(arg(3)), cb.param);
		} else if (n == "peer.playermsg") {
			std::string text = arg(3);
			if (cb.playerMessage) cb.playerMessage(peer, arg(1).c_str(), &text[0], (MessageType)ToInt(arg(2)), cb.param);
		} else if (n == "peer.roomutm") {
			if (cb.roomUTM) cb.roomUTM(peer, roomOf(1), arg(2).c_str(), utmCommand(arg(3)).c_str(), arg(4).c_str(), PEERFalse, cb.param);
		} else if (n == "peer.playerutm") {
			if (cb.playerUTM) cb.playerUTM(peer, arg(1).c_str(), utmCommand(arg(2)).c_str(), arg(3).c_str(), PEERFalse, cb.param);
		} else if (n == "peer.roomkey") {
			RoomType type = roomOf(1);
			if (Member *m = rooms[type].find(arg(2))) m->roomKeys[arg(3)] = arg(4);
			if (cb.roomKeyChanged) cb.roomKeyChanged(peer, type, arg(2).c_str(), arg(3).c_str(), arg(4).c_str(), cb.param);
		} else if (n == "peer.globalkey") {
			players[lower(arg(1))].globalKeys[arg(2)] = arg(3);
			for (auto &r : rooms) if (Member *m = r.find(arg(1))) m->globalKeys[arg(2)] = arg(3);
			if (cb.globalKeyChanged) cb.globalKeyChanged(peer, arg(1).c_str(), arg(2).c_str(), arg(3).c_str(), cb.param);
		} else if (n == "peer.gamestarted") {
			if (cb.gameStarted) cb.gameStarted(peer, ToUInt(arg(1)), arg(2).c_str(), cb.param);
		} else if (n == "peer.game") {
			if (!listing) return;
			int action = ToInt(arg(1));
			ServerEntry *s = entryFromEvent(e, 2);
			if (!s) return;
			if (action == PEER_REMOVE) {
				if (listCb) listCb(peer, PEERTrue, s->name.c_str(), s, s->staging ? PEERTrue : PEERFalse, PEER_REMOVE, listComplete ? 100 : 0, listParam);
				s->keyvals = nullptr;	// stays allocated: the game may still hold the pointer
			} else {
				if (listCb) listCb(peer, PEERTrue, s->name.c_str(), s, s->staging ? PEERTrue : PEERFalse, action, listComplete ? 100 : 0, listParam);
			}
		} else if (n == "peer.listdone") {
			if (!listing) return;
			listComplete = true;
			if (listCb) listCb(peer, PEERTrue, nullptr, nullptr, PEERFalse, PEER_COMPLETE, 100, listParam);
		}
	}
};

PeerImpl *P(PEER p) { return (PeerImpl *)p; }

/// Synchronous request; on transport failure marks the peer disconnected.
bool call(PEER peer, const std::string &cmd, const Fields &args, Fields &reply)
{
	PeerImpl *p = P(peer);
	if (!p->connected) return false;
	if (!p->net.call(cmd, args, reply)) { p->lost(peer); return false; }
	return true;
}

} // namespace

// ================================================================== lifetime / connection
PEER peerInitialize(PEERCallbacks *callbacks)
{
	SocketsInit();
	PeerImpl *p = new PeerImpl;
	if (callbacks) p->cb = *callbacks;
	else memset(&p->cb, 0, sizeof(p->cb));
	return (PEER)p;
}

PEERBool peerSetTitle(PEER peer, const char *title, const char *, const char *, const char *, int, int, PEERBool, PEERBool *, PEERBool *)
{
	if (!peer || !title) return PEERFalse;
	P(peer)->title = title;
	return PEERTrue;
}

void peerShutdown(PEER peer)
{
	if (!peer) return;
	peerDisconnect(peer);
	delete P(peer);
}

void peerThink(PEER peer)
{
	PeerImpl *p = P(peer);
	if (!p || !p->connected) return;
	if (p->hosting && (p->stateDirty || NowMs() - p->lastReport > 30000)) p->report(peer);
	bool ok = p->net.dispatch([&](const Fields &e) { p->onEvent(peer, e); });
	if (!ok) p->lost(peer);
}

void peerConnect(PEER peer, const char *nick, int profileID, peerNickErrorCallback nickErrorCallback,
	peerConnectCallback connectCallback, void *param, PEERBool)
{
	PeerImpl *p = P(peer);
	if (!p) return;
	if (p->connected) peerDisconnect(peer);
	if (!nick || !p->net.connect()) {
		if (connectCallback) connectCallback(peer, PEERFalse, param);
		return;
	}
	p->connected = true;
	std::string tryNick = nick;
	for (int attempt = 0; attempt < 32; ++attempt) {
		Fields reply;
		if (!p->net.call("peer.login", { tryNick, Str(profileID), p->title }, reply)) break;
		if (!reply.empty() && reply[0] == "ok") {
			p->nick = tryNick;
			p->profile = profileID;
			if (connectCallback) connectCallback(peer, PEERTrue, param);
			return;
		}
		int type = reply.size() > 1 ? ToInt(reply[1]) : PEER_INVALID;
		if (!nickErrorCallback) break;
		p->retryAnswered = false;
		p->retryCancel = false;
		nickErrorCallback(peer, type, tryNick.c_str(), param);
		if (!p->retryAnswered || p->retryCancel) break;
		tryNick = p->retryNick;
	}
	p->connected = false;
	p->net.close();
	if (connectCallback) connectCallback(peer, PEERFalse, param);
}

void peerRetryWithNick(PEER peer, const char *nick)
{
	PeerImpl *p = P(peer);
	if (!p) return;
	p->retryAnswered = true;
	p->retryCancel = nick == nullptr;
	p->retryNick = nick ? nick : "";
}

void peerDisconnect(PEER peer)
{
	PeerImpl *p = P(peer);
	if (!p || !p->connected) return;
	p->net.post("peer.logout", {});
	Fields ignore;
	p->net.call("ping", {}, ignore, 2000);	// lets the logout reach the server
	p->net.close();
	p->connected = false;
	for (int t = 0; t < NumRooms; ++t) p->rooms[t] = RoomState();
	p->hosting = false;
	p->listing = false;
}

PEERBool peerIsConnected(PEER peer) { return peer && P(peer)->connected && P(peer)->net.isConnected() ? PEERTrue : PEERFalse; }

unsigned int peerGetLocalIP(PEER peer) { return peer ? P(peer)->net.publicAddress() : 0; }

void peerAuthenticateCDKey(PEER peer, const char *cdkey, peerAuthenticateCDKeyCallback callback, void *param, PEERBool)
{
	Fields reply;
	if (!call(peer, "peer.cdkey", { cdkey ? cdkey : "" }, reply) || reply.size() < 3) {
		if (callback) callback(peer, 0, "Not connected", param);
		return;
	}
	if (callback) callback(peer, ToInt(reply[1]), reply[2].c_str(), param);
}

// ================================================================== rooms
void peerJoinTitleRoom(PEER peer, peerJoinRoomCallback callback, void *param, PEERBool)
{
	if (callback) callback(peer, PEERFalse, PEERJoinFailed, TitleRoom, param);
}

void peerListGroupRooms(PEER peer, const char *, peerListGroupRoomsCallback callback, void *param, PEERBool)
{
	Fields r;
	if (!call(peer, "peer.groups", {}, r) || r.empty() || r[0] != "ok") {
		if (callback) callback(peer, PEERFalse, 0, nullptr, nullptr, 0, 0, 0, 0, param);
		return;
	}
	int n = r.size() > 1 ? ToInt(r[1]) : 0;
	size_t pos = 2;
	for (int i = 0; i < n && pos + 6 <= r.size(); ++i, pos += 6) {
		if (callback) callback(peer, PEERTrue, ToInt(r[pos]), nullptr, r[pos + 1].c_str(), ToInt(r[pos + 2]), ToInt(r[pos + 3]),
			ToInt(r[pos + 4]), ToInt(r[pos + 5]), param);
	}
	if (callback) callback(peer, PEERTrue, 0, nullptr, nullptr, 0, 0, 0, 0, param);
}

void peerJoinGroupRoom(PEER peer, int groupID, peerJoinRoomCallback callback, void *param, PEERBool)
{
	Fields r;
	if (!call(peer, "peer.joingroup", { Str(groupID) }, r)) {
		if (callback) callback(peer, PEERFalse, PEERNoConnection, GroupRoom, param);
		return;
	}
	if (r.empty() || r[0] != "ok") {
		if (callback) callback(peer, PEERFalse, (PEERJoinResult)(r.size() > 1 ? ToInt(r[1]) : PEERJoinFailed), GroupRoom, param);
		return;
	}
	PeerImpl *p = P(peer);
	p->setMembers(GroupRoom, groupID, r, 1);
	if (callback) callback(peer, PEERTrue, PEERJoinSuccess, GroupRoom, param);
	// like the GameSpy SDK (whose room member list arrives after the join completes): the
	// players already in the room are reported as joining, after the join result, so the
	// lobby screen that the result opens lists them (later arrivals come as peer.join events)
	if (p->cb.playerJoined && p->rooms[GroupRoom].in && p->rooms[GroupRoom].id == groupID) {
		std::vector<std::string> nicks;
		for (const auto &m : p->rooms[GroupRoom].members) nicks.push_back(m.nick);
		for (const std::string &n : nicks)
			if (icmp(n.c_str(), p->nick.c_str()) != 0) p->cb.playerJoined(peer, GroupRoom, n.c_str(), p->cb.param);
	}
}

void peerJoinStagingRoom(PEER peer, SBServer server, const char *password, peerJoinRoomCallback callback, void *param, PEERBool)
{
	Fields r;
	if (!server || !call(peer, "peer.joinstaging", { Str(E(server)->id), password ? password : "" }, r)) {
		if (callback) callback(peer, PEERFalse, server ? PEERNoConnection : PEERJoinFailed, StagingRoom, param);
		return;
	}
	if (r.empty() || r[0] != "ok") {
		if (callback) callback(peer, PEERFalse, (PEERJoinResult)(r.size() > 1 ? ToInt(r[1]) : PEERJoinFailed), StagingRoom, param);
		return;
	}
	P(peer)->setMembers(StagingRoom, E(server)->id, r, 1);
	if (callback) callback(peer, PEERTrue, PEERJoinSuccess, StagingRoom, param);
}

void peerCreateStagingRoomWithSocket(PEER peer, const char *name, int maxPlayers, const char *password, int,
	unsigned short port, peerJoinRoomCallback callback, void *param, PEERBool)
{
	PeerImpl *p = P(peer);
	Fields r;
	uint32_t privateIP = g_chatLocalIP ? g_chatLocalIP : (p ? p->net.localAddress() : 0);
	if (!p || !call(peer, "peer.create", { name ? name : "", Str(maxPlayers), password ? password : "", Str(port), Str(privateIP) }, r)
		|| r.size() < 2 || r[0] != "ok") {
		if (callback) callback(peer, PEERFalse, PEERJoinFailed, StagingRoom, param);
		return;
	}
	p->setMembers(StagingRoom, ToInt(r[1]), r, 2);
	p->hosting = true;
	p->stateDirty = true;	// first report on the next peerThink, once the game has its settings
	if (callback) callback(peer, PEERTrue, PEERJoinSuccess, StagingRoom, param);
}

void peerLeaveRoom(PEER peer, RoomType roomType, const char *reason)
{
	PeerImpl *p = P(peer);
	if (!p || roomType < 0 || roomType >= NumRooms || !p->rooms[roomType].in) return;
	p->leaveLocal(roomType);
	if (p->connected) p->net.post("peer.leave", { Str(roomType), reason ? reason : "" });
}

// ================================================================== chat
void peerMessageRoom(PEER peer, RoomType roomType, const char *message, MessageType messageType)
{
	PeerImpl *p = P(peer);
	if (!p || !p->connected || !message || roomType < 0 || roomType >= NumRooms || !p->rooms[roomType].in) return;
	p->net.post("peer.msgroom", { Str(roomType), Str(messageType), message });
}

void peerMessagePlayer(PEER peer, const char *nick, const char *message, MessageType messageType)
{
	PeerImpl *p = P(peer);
	if (!p || !p->connected || !nick || !message) return;
	p->net.post("peer.msgplayer", { nick, Str(messageType), message });
}

void peerUTMRoom(PEER peer, RoomType roomType, const char *command, const char *parameters, PEERBool)
{
	PeerImpl *p = P(peer);
	if (!p || !p->connected || !command || roomType < 0 || roomType >= NumRooms || !p->rooms[roomType].in) return;
	p->net.post("peer.utmroom", { Str(roomType), command, parameters ? parameters : "" });
}

void peerUTMPlayer(PEER peer, const char *nick, const char *command, const char *parameters, PEERBool)
{
	PeerImpl *p = P(peer);
	if (!p || !p->connected || !nick || !command) return;
	p->net.post("peer.utmplayer", { nick, command, parameters ? parameters : "" });
}

// ================================================================== players
void peerEnumPlayers(PEER peer, RoomType roomType, peerEnumPlayersCallback callback, void *param)
{
	PeerImpl *p = P(peer);
	if (!callback) return;
	if (!p || roomType < 0 || roomType >= NumRooms || !p->rooms[roomType].in) {
		callback(peer, PEERFalse, roomType, -1, nullptr, 0, param);
		return;
	}
	std::vector<Member> copy = p->rooms[roomType].members;	// callbacks may change the room
	for (size_t i = 0; i < copy.size(); ++i) callback(peer, PEERTrue, roomType, (int)i, copy[i].nick.c_str(), copy[i].flags, param);
	callback(peer, PEERTrue, roomType, -1, nullptr, 0, param);
}

PEERBool peerGetPlayerInfoNoWait(PEER peer, const char *nick, unsigned int *IP, int *profileID)
{
	PeerImpl *p = P(peer);
	if (!p || !nick) return PEERFalse;
	auto it = p->players.find(PeerImpl::lower(nick));
	if (it == p->players.end()) {
		if (PeerImpl::lower(nick) != PeerImpl::lower(p->nick)) return PEERFalse;
		if (IP) *IP = p->net.publicAddress();
		if (profileID) *profileID = p->profile;
		return PEERTrue;
	}
	if (IP) *IP = it->second.ip;
	if (profileID) *profileID = it->second.profile;
	return PEERTrue;
}

void peerGetPlayerProfileID(PEER peer, const char *nick, peerGetPlayerProfileIDCallback callback, void *param, PEERBool)
{
	unsigned int ip = 0;
	int id = 0;
	if (peerGetPlayerInfoNoWait(peer, nick, &ip, &id)) {
		if (callback) callback(peer, PEERTrue, nick, id, param);
		return;
	}
	Fields r;
	if (nick && call(peer, "peer.player", { nick }, r) && r.size() >= 3 && r[0] == "ok") {
		PeerImpl::Known &k = P(peer)->players[PeerImpl::lower(nick)];
		k.profile = ToInt(r[1]);
		k.ip = ToUInt(r[2]);
		if (callback) callback(peer, PEERTrue, nick, k.profile, param);
		return;
	}
	if (callback) callback(peer, PEERFalse, nick, 0, param);
}

PEERBool peerGetPlayerFlags(PEER peer, const char *nick, RoomType roomType, int *flags)
{
	PeerImpl *p = P(peer);
	if (!p || !nick || roomType < 0 || roomType >= NumRooms) return PEERFalse;
	Member *m = p->rooms[roomType].find(nick);
	if (!m) return PEERFalse;
	if (flags) *flags = m->flags;
	return PEERTrue;
}

// ================================================================== keys
void peerSetGlobalKeys(PEER peer, int num, const char **keys, const char **values)
{
	PeerImpl *p = P(peer);
	if (!p || !p->connected || num <= 0 || !keys || !values) return;
	Fields args{ Str(num) };
	for (int i = 0; i < num; ++i) { args.push_back(keys[i] ? keys[i] : ""); args.push_back(values[i] ? values[i] : ""); }
	p->net.post("peer.globalkeys", args);
}

void peerSetGlobalWatchKeys(PEER, RoomType, int, const char **, PEERBool) {}	// every key is delivered

const char *peerGetGlobalWatchKey(PEER peer, const char *nick, const char *key)
{
	PeerImpl *p = P(peer);
	if (!p || !nick || !key) return nullptr;
	auto it = p->players.find(PeerImpl::lower(nick));
	if (it == p->players.end()) return nullptr;
	auto k = it->second.globalKeys.find(key);
	return k == it->second.globalKeys.end() ? nullptr : k->second.c_str();
}

void peerSetRoomKeys(PEER peer, RoomType roomType, const char *, int num, const char **keys, const char **values)
{
	PeerImpl *p = P(peer);
	if (!p || !p->connected || num <= 0 || !keys || !values || roomType < 0 || roomType >= NumRooms || !p->rooms[roomType].in) return;
	Fields args{ Str(roomType), Str(num) };
	for (int i = 0; i < num; ++i) { args.push_back(keys[i] ? keys[i] : ""); args.push_back(values[i] ? values[i] : ""); }
	p->net.post("peer.roomkeys", args);
}

void peerSetRoomWatchKeys(PEER, RoomType, int, const char **, PEERBool) {}	// every key is delivered

void peerGetRoomKeys(PEER peer, RoomType roomType, const char *nick, int num, const char **keys,
	peerGetRoomKeysCallback callback, void *param, PEERBool)
{
	PeerImpl *p = P(peer);
	if (!callback) return;
	if (!p || roomType < 0 || roomType >= NumRooms || !p->rooms[roomType].in || num < 0) {
		callback(peer, PEERFalse, roomType, nullptr, 0, nullptr, nullptr, param);
		return;
	}
	std::vector<Member> copy = p->rooms[roomType].members;
	bool all = !nick || strcmp(nick, "*") == 0;
	for (auto &m : copy) {
		if (!all && icmp(m.nick.c_str(), nick) != 0) continue;
		std::vector<std::string> k((size_t)num), v((size_t)num);
		std::vector<char *> kp((size_t)num + 1), vp((size_t)num + 1);
		for (int i = 0; i < num; ++i) {
			k[(size_t)i] = keys && keys[i] ? keys[i] : "";
			auto f = m.roomKeys.find(k[(size_t)i]);
			v[(size_t)i] = f == m.roomKeys.end() ? "" : f->second;
			kp[(size_t)i] = &k[(size_t)i][0];
			vp[(size_t)i] = &v[(size_t)i][0];
		}
		callback(peer, PEERTrue, roomType, m.nick.c_str(), num, kp.data(), vp.data(), param);
	}
	if (all) callback(peer, PEERTrue, roomType, nullptr, 0, nullptr, nullptr, param);
}

void peerSetReady(PEER peer, PEERBool ready)
{
	PeerImpl *p = P(peer);
	if (p && p->connected) p->net.post("peer.ready", { ready ? "1" : "0" });
}

// ================================================================== game listing and hosting
void peerStartListingGames(PEER peer, const unsigned char *, int, const char *, peerListingGamesCallback callback, void *param)
{
	PeerImpl *p = P(peer);
	if (!p) return;
	if (!p->connected) {
		if (callback) callback(peer, PEERFalse, nullptr, nullptr, PEERFalse, PEER_CLEAR, 0, param);
		return;
	}
	p->listing = true;
	p->listComplete = false;
	p->listCb = callback;
	p->listParam = param;
	for (auto &s : p->servers) s.second->keyvals = nullptr;	// a new listing starts empty
	p->net.post("peer.list", {});
}

void peerStopListingGames(PEER peer)
{
	PeerImpl *p = P(peer);
	if (!p || !p->listing) return;
	p->listing = false;
	if (p->connected) p->net.post("peer.unlist", {});
}

void peerUpdateGame(PEER peer, SBServer server, PEERBool)
{
	PeerImpl *p = P(peer);
	if (p && p->connected && server) p->net.post("peer.update", { Str(E(server)->id) });
}

void peerStartGame(PEER peer, const char *message, int reportingOptions)
{
	PeerImpl *p = P(peer);
	if (!p || !p->connected) return;
	p->net.post("peer.startgame", { message ? message : "", Str(reportingOptions) });
	if (reportingOptions & PEER_STOP_REPORTING) p->hosting = false;
}

void peerStopGame(PEER peer)
{
	PeerImpl *p = P(peer);
	if (!p || !p->hosting) return;
	p->hosting = false;
	g_qr2Hosting = 0;
	if (p->connected) p->net.post("peer.unreport", {});
}

void peerStateChanged(PEER peer)
{
	if (peer) P(peer)->stateDirty = true;
}

void peerParseQuery(PEER, char *, int, struct sockaddr *) {}	// listing is server-mediated; no direct queries

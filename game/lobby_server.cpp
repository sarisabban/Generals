#include "compat.h"
/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
*/
#include "lobby_server.h"
#include "wire.h"
#include "sockets.h"
#include "gp.h"
#include "peer.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <map>
#include <random>
#include <set>
#include <vector>

#if !defined(_WIN32)
#	include <sys/stat.h>
#endif

using namespace PortOnline;

namespace PortServer {

namespace {

std::string lower(std::string s)
{
	for (char &c : s) c = (char)tolower((unsigned char)c);
	return s;
}

const int kGroup = GroupRoom, kStaging = StagingRoom;

struct PendingRequest { int from; uint32_t date; std::string reason; };
struct OfflineMessage { int from; uint32_t date; std::string text; };

struct Account {
	int id = 0;
	std::string nick, email, pwhash;
	std::set<int> buddies;					///< profiles on this account's buddy list
	std::vector<PendingRequest> requests;	///< buddy requests waiting for an answer
	std::vector<OfflineMessage> messages;	///< buddy messages sent while offline
	std::map<std::string, std::map<std::string, std::string>> data;	///< persistent storage: "type:index" -> key/value
};

struct Room;

struct Session {
	LineConn conn;
	bool greeted = false, http = false, dead = false;
	uint32_t ip = 0;		///< remote address, network order
	uint16_t rport = 0;
	std::string challenge;
	uint64_t created = 0;
	// presence (gp)
	int gpProfile = 0;
	int gpStatus = GP_OFFLINE;
	std::string gpStatusString, gpLocation;
	// chat / lobby (peer)
	bool peer = false;
	std::string nick, title;
	int peerProfile = 0;
	Room *rooms[NumRooms] = { nullptr, nullptr, nullptr };
	std::map<std::string, std::string> globalKeys;
	bool listing = false;
	// persistent storage
	std::set<int> authed;
};

struct Room {
	int id = 0;
	int type = kGroup;
	std::string name, password;
	int maxPlayers = 0;
	std::vector<Session *> members;
	std::map<Session *, int> flags;
	std::map<Session *, std::map<std::string, std::string>> keys;
	bool quickMatch = false;	///< the QuickMatch channel: the matchbot is a member
	// staging rooms: the game listing
	Session *host = nullptr;
	bool listed = false, started = false;
	std::map<std::string, std::string> sbKeys;
	uint32_t privateIP = 0;
	uint16_t qrPort = 0;
};

// ------------------------------------------------------------------ NAT traversal
/// A UDP relay between two players. Player i sends to end[i].sock; the
/// server forwards what it receives there out of end[1-i].sock to the other
/// player's address. Each side's address is learnt from the first packet it
/// sends (it must come from the IP its lobby connection uses), so the relay
/// works through any NAT that lets the player send.
struct RelayEnd {
	SOCKET sock = INVALID_SOCKET;
	uint16_t port = 0;
	std::string nick;			///< lower-case nick of the player who sends to this end
	uint32_t expectIP = 0;		///< that player's public address (network order)
	sockaddr_in peer;			///< latched address of that player
	bool latched = false;
	uint64_t packets = 0;
};

struct Relay {
	std::string key;
	RelayEnd end[2];
	uint64_t lastActive = 0;
};

/// One player waiting in the QuickMatch pool (from the game's \CINFO message).
struct QMEntry {
	Session *s = nullptr;
	int ladder = 0, ladderPass = 0, numPlayers = 2, points = 0, pointsMin = 0, pointsMax = 100;
	int discons = 0, disconMax = 0, side = -1, color = -1, nat = 0, exeCRC = 0, iniCRC = 0;
	std::string maps;			///< '1' / '0' per QuickMatch map
	std::string pings;			///< two hex digits per ping server (ping * 255 / timeout), as the game's ping string
	int maxPing = 0;			///< the player's limit in ms (0 or >= the ping timeout: any)
	uint64_t joined = 0;
	bool widened = false;
};

/// The game's CRC (Common/crc.h): rotate-left-with-add over the bytes.
uint32_t gameCRC(const unsigned char *p, size_t n)
{
	uint32_t c = 0;
	for (size_t i = 0; i < n; ++i) c = (c << 1) + p[i] + (c >> 31);
	return c;
}

SOCKET openUdp(uint32_t addrNet, uint16_t port, uint16_t &actual)
{
	SOCKET u = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (u == INVALID_SOCKET) return INVALID_SOCKET;
	sockaddr_in sa;
	memset(&sa, 0, sizeof(sa));
	sa.sin_family = AF_INET;
	sa.sin_port = htons(port);
	sa.sin_addr.s_addr = addrNet;
	if (bind(u, (sockaddr *)&sa, sizeof(sa)) != 0) { closesocket(u); return INVALID_SOCKET; }
	socklen_t len = sizeof(sa);
	getsockname(u, (sockaddr *)&sa, &len);
	actual = ntohs(sa.sin_port);
	unsigned long nb = 1;
	ioctlsocket(u, (long)FIONBIO, &nb);
	return u;
}

std::string hex8(uint32_t v)
{
	char b[16];
	snprintf(b, sizeof(b), "%08X", v);
	return b;
}

} // namespace

struct LobbyServer::Impl {
	Options opt;
	SOCKET listenSock = INVALID_SOCKET;
	uint16_t port = 0;
	std::vector<std::unique_ptr<Session>> sessions;
	std::map<int, Account> accounts;
	std::map<std::string, int> nickIndex;	///< lower(nick) -> profile
	std::map<std::string, int> cdkeys;		///< cd key hash -> profile
	int nextProfile = 100001;
	std::map<int, std::unique_ptr<Room>> rooms;
	int nextRoom = 1000;
	bool dirty = false;
	std::mt19937 rng{ std::random_device{}() };
	// NAT traversal
	SOCKET manglerSock = INVALID_SOCKET;
	uint16_t manglerPort = 0;
	uint32_t bindAddr = 0;		///< network order (INADDR_ANY when not bound to one address)
	std::vector<std::unique_ptr<Relay>> relays;
	// QuickMatch
	Room *qmRoom = nullptr;
	std::vector<QMEntry> qmPool;
	uint64_t lastQMCheck = 0;

	void log(const char *fmt, const std::string &a = std::string(), const std::string &b = std::string())
	{
		if (opt.verbose) { fprintf(stderr, "[lobby] "); fprintf(stderr, fmt, a.c_str(), b.c_str()); fprintf(stderr, "\n"); }
	}

	// -------------------------------------------------------------- persistence
	std::string dbPath() const { return opt.dataDir + "/accounts.db"; }

	void load()
	{
		FILE *f = fopen(dbPath().c_str(), "rb");
		if (f) {
			std::string all;
			char buf[65536];
			size_t n;
			while ((n = fread(buf, 1, sizeof(buf), f)) > 0) all.append(buf, n);
			fclose(f);
			size_t pos = 0;
			while (pos < all.size()) {
				size_t nl = all.find('\n', pos);
				std::string line = all.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
				pos = nl == std::string::npos ? all.size() : nl + 1;
				if (line.empty()) continue;
				Fields fl = DecodeLine(line);
				const std::string &t = fl[0];
				if (t == "S" && fl.size() >= 2) nextProfile = std::max(nextProfile, ToInt(fl[1]));
				else if (t == "A" && fl.size() >= 5) {
					Account &a = accounts[ToInt(fl[1])];
					a.id = ToInt(fl[1]); a.nick = fl[2]; a.email = fl[3]; a.pwhash = fl[4];
					nickIndex[lower(a.nick)] = a.id;
					nextProfile = std::max(nextProfile, a.id + 1);
				} else if (t == "B" && fl.size() >= 3) accounts[ToInt(fl[1])].buddies.insert(ToInt(fl[2]));
				else if (t == "Q" && fl.size() >= 5) accounts[ToInt(fl[1])].requests.push_back({ ToInt(fl[2]), ToUInt(fl[3]), fl[4] });
				else if (t == "M" && fl.size() >= 5) accounts[ToInt(fl[1])].messages.push_back({ ToInt(fl[2]), ToUInt(fl[3]), fl[4] });
				else if (t == "D" && fl.size() >= 5) accounts[ToInt(fl[1])].data[fl[2]][fl[3]] = fl[4];
				else if (t == "K" && fl.size() >= 3) cdkeys[fl[1]] = ToInt(fl[2]);
			}
		}
		FILE *r = fopen((opt.dataDir + "/rooms.txt").c_str(), "rb");
		if (r) {
			char line[512];
			while (fgets(line, sizeof(line), r)) {
				std::string s(line);
				while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
				if (s.empty() || s[0] == '#') continue;
				size_t sep = s.find_first_of("\t ");
				if (sep == std::string::npos) continue;
				int id = ToInt(s.substr(0, sep));
				std::string name = s.substr(s.find_first_not_of("\t ", sep));
				if (id > 0 && id < 1000) addGroupRoom(id, name);
			}
			fclose(r);
		}
		if (rooms.empty()) {
			addGroupRoom(1, "LobbyChat1");
			addGroupRoom(2, "LobbyChat2");
			addGroupRoom(3, "LobbyChat3");
		}
		if (opt.quickMatch) {
			for (auto &r : rooms) if (lower(r.second->name) == lower(opt.qmRoomName)) qmRoom = r.second.get();
			if (!qmRoom) {
				int id = 999;
				while (id > 0 && rooms.count(id)) --id;
				if (id > 0) { addGroupRoom(id, opt.qmRoomName); qmRoom = rooms[id].get(); }
			}
			if (qmRoom) qmRoom->quickMatch = true;
		}
	}

	void addGroupRoom(int id, const std::string &name)
	{
		auto room = std::make_unique<Room>();
		room->id = id;
		room->type = kGroup;
		room->name = name;
		room->maxPlayers = 300;
		rooms[id] = std::move(room);
	}

	void save()
	{
		if (!dirty) return;
		dirty = false;
		std::string out;
		out += EncodeLine({ "S", Str(nextProfile) });
		for (auto &kv : accounts) {
			const Account &a = kv.second;
			out += EncodeLine({ "A", Str(a.id), a.nick, a.email, a.pwhash });
			for (int b : a.buddies) out += EncodeLine({ "B", Str(a.id), Str(b) });
			for (auto &q : a.requests) out += EncodeLine({ "Q", Str(a.id), Str(q.from), Str(q.date), q.reason });
			for (auto &m2 : a.messages) out += EncodeLine({ "M", Str(a.id), Str(m2.from), Str(m2.date), m2.text });
			for (auto &slot : a.data)
				for (auto &d : slot.second) out += EncodeLine({ "D", Str(a.id), slot.first, d.first, d.second });
		}
		for (auto &k : cdkeys) out += EncodeLine({ "K", k.first, Str(k.second) });
		std::string tmp = dbPath() + ".tmp";
		FILE *f = fopen(tmp.c_str(), "wb");
		if (!f) return;
		fwrite(out.data(), 1, out.size(), f);
		fclose(f);
		remove(dbPath().c_str());
		rename(tmp.c_str(), dbPath().c_str());
	}

	// -------------------------------------------------------------- helpers
	Account *account(int id)
	{
		auto it = accounts.find(id);
		return it == accounts.end() ? nullptr : &it->second;
	}

	Session *gpSession(int profile)
	{
		for (auto &s : sessions) if (!s->dead && s->gpProfile == profile) return s.get();
		return nullptr;
	}

	Session *peerByNick(const std::string &nick)
	{
		std::string l = lower(nick);
		for (auto &s : sessions) if (!s->dead && s->peer && lower(s->nick) == l) return s.get();
		return nullptr;
	}

	static void reply(Session *s, const std::string &id, const Fields &values)
	{
		Fields f{ "A", id };
		f.insert(f.end(), values.begin(), values.end());
		s->conn.send(f);
	}

	static void event(Session *s, const Fields &values)
	{
		Fields f{ "E" };
		f.insert(f.end(), values.begin(), values.end());
		s->conn.send(f);
	}

	std::string makeChallenge()
	{
		static const char *chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZ";
		std::string c;
		for (int i = 0; i < 10; ++i) c += chars[rng() % 26];
		return c;
	}

	// member description: nick flags ip profile nGlobal (k v)* nRoom (k v)*
	void appendMember(Fields &f, Room *r, Session *m)
	{
		f.push_back(m->nick);
		f.push_back(Str(r->flags[m]));
		f.push_back(Str(m->ip));
		f.push_back(Str(m->peerProfile));
		f.push_back(Str((long long)m->globalKeys.size()));
		for (auto &kv : m->globalKeys) { f.push_back(kv.first); f.push_back(kv.second); }
		auto &rk = r->keys[m];
		f.push_back(Str((long long)rk.size()));
		for (auto &kv : rk) { f.push_back(kv.first); f.push_back(kv.second); }
	}

	/// The QuickMatch bot's member record (it is an op of the QuickMatch room).
	void appendBot(Fields &f)
	{
		f.push_back(opt.qmBotNick);
		f.push_back(Str(PEER_FLAG_OP));
		f.push_back("0");
		f.push_back(Str(opt.qmBotProfile));
		f.push_back("0");
		f.push_back("0");
	}

	bool isBot(const std::string &nick) const { return qmRoom && lower(nick) == lower(opt.qmBotNick); }

	void appendGame(Fields &f, Room *r)
	{
		f.push_back(Str(r->id));
		f.push_back(r->name);
		f.push_back(r->started ? "0" : "1");
		f.push_back(Str(r->host ? r->host->ip : 0));
		f.push_back(Str(r->privateIP));
		f.push_back(Str(r->qrPort));
		f.push_back(Str((long long)r->sbKeys.size()));
		for (auto &kv : r->sbKeys) { f.push_back(kv.first); f.push_back(kv.second); }
	}

	void notifyListers(Room *r, int action)
	{
		for (auto &s : sessions) {
			if (s->dead || !s->listing) continue;
			Fields f{ "peer.game", Str(action) };
			appendGame(f, r);
			event(s.get(), f);
		}
	}

	void unlist(Room *r)
	{
		if (!r->listed) return;
		r->listed = false;
		notifyListers(r, PEER_REMOVE);
	}

	// -------------------------------------------------------------- rooms
	void leaveRoom(Session *s, int type, const std::string &reason)
	{
		Room *r = s->rooms[type];
		if (!r) return;
		s->rooms[type] = nullptr;
		r->members.erase(std::remove(r->members.begin(), r->members.end(), s), r->members.end());
		r->flags.erase(s);
		r->keys.erase(s);
		if (r->quickMatch) qmRemove(s);
		for (Session *m : r->members) event(m, { "peer.left", Str(type), s->nick, reason });
		if (r->type == kStaging) {
			if (r->host == s) { unlist(r); r->host = nullptr; }
			if (r->members.empty()) { unlist(r); rooms.erase(r->id); }
		}
	}

	int joinRoom(Session *s, Room *r, const std::string &password, Fields &out)
	{
		if (s->rooms[r->type] == r) return PEERAlreadyInRoom;
		if (r->type == kStaging) {
			if (!r->password.empty() && r->password != password) return PEERBadPassword;
			if ((int)r->members.size() >= r->maxPlayers) return PEERFullRoom;
		}
		if (s->rooms[r->type]) leaveRoom(s, r->type, "");
		r->members.push_back(s);
		r->flags[s] = (r->type == kStaging && r->host == s) ? (PEER_FLAG_OP | PEER_FLAG_HOST) : 0;
		r->keys[s];
		s->rooms[r->type] = r;
		Fields joinEv{ "peer.join", Str(r->type) };
		appendMember(joinEv, r, s);
		for (Session *m : r->members) if (m != s) event(m, joinEv);
		out.push_back(Str((long long)r->members.size() + (r->quickMatch ? 1 : 0)));
		if (r->quickMatch) appendBot(out);
		for (Session *m : r->members) appendMember(out, r, m);
		return PEERJoinSuccess;
	}

	// -------------------------------------------------------------- presence
	Fields statusEvent(Account &a)
	{
		Session *s = gpSession(a.id);
		int status = s ? s->gpStatus : GP_OFFLINE;
		return { "gp.status", Str(a.id), Str(status), s ? s->gpStatusString : "", s ? s->gpLocation : "",
			Str(s ? s->ip : 0), "0", a.nick, a.email };
	}

	/// Tells everyone who has `profile` on their buddy list about its status.
	void broadcastStatus(int profile)
	{
		Account *a = account(profile);
		if (!a) return;
		Fields ev = statusEvent(*a);
		for (auto &s : sessions) {
			if (s->dead || !s->gpProfile || s->gpProfile == profile) continue;
			Account *w = account(s->gpProfile);
			if (w && w->buddies.count(profile)) event(s.get(), ev);
		}
	}

	void gpLoggedIn(Session *s, Account &a, const std::string &id)
	{
		if (Session *old = gpSession(a.id)) if (old != s) { old->gpProfile = 0; old->dead = true; }
		s->gpProfile = a.id;
		s->gpStatus = GP_ONLINE;
		reply(s, id, { "ok", Str(a.id) });
		for (int b : a.buddies) if (Account *ba = account(b)) event(s, statusEvent(*ba));
		for (auto &q : a.requests) if (Account *from = account(q.from)) event(s, { "gp.req", Str(q.from), Str(q.date), q.reason, from->nick, from->email });
		for (auto &m2 : a.messages) if (Account *from = account(m2.from)) event(s, { "gp.msg", Str(m2.from), Str(m2.date), m2.text, from->nick, from->email });
		if (!a.messages.empty()) { a.messages.clear(); dirty = true; }
		broadcastStatus(a.id);
	}

	void handleGP(Session *s, const std::string &id, const std::string &cmd, const Fields &a)
	{
		auto arg = [&](size_t i) { return i < a.size() ? a[i] : std::string(); };
		if (cmd == "gp.login") {
			auto it = nickIndex.find(lower(arg(0)));
			if (it == nickIndex.end()) { reply(s, id, { "err", Str(GP_LOGIN_BAD_NICK) }); return; }
			Account &acc = accounts[it->second];
			if (!arg(1).empty() && lower(arg(1)) != lower(acc.email)) { reply(s, id, { "err", Str(GP_LOGIN_BAD_EMAIL) }); return; }
			if (Md5Hex(s->challenge + acc.pwhash) != arg(2)) { reply(s, id, { "err", Str(GP_LOGIN_BAD_PASSWORD) }); return; }
			gpLoggedIn(s, acc, id);
			return;
		}
		if (cmd == "gp.newuser") {
			std::string nick = arg(0);
			if (nick.empty() || nick.size() >= GP_NICK_LEN) { reply(s, id, { "err", Str(GP_NEWUSER_BAD_NICK) }); return; }
			if (arg(2).size() != 32) { reply(s, id, { "err", Str(GP_NEWUSER_BAD_PASSWORD) }); return; }
			if (nickIndex.count(lower(nick))) { reply(s, id, { "err", Str(GP_NEWUSER_BAD_NICK) }); return; }
			Account &acc = accounts[nextProfile];
			acc.id = nextProfile++;
			acc.nick = nick;
			acc.email = arg(1);
			acc.pwhash = arg(2);
			nickIndex[lower(nick)] = acc.id;
			dirty = true;
			log("new account %s", nick);
			gpLoggedIn(s, acc, id);
			return;
		}
		if (cmd == "gp.info") {
			Account *acc = account(ToInt(arg(0)));
			if (!acc) { reply(s, id, { "err", Str(GP_GETPROFILE_BAD_PROFILE) }); return; }
			reply(s, id, { "ok", Str(acc->id), acc->nick, acc->email, "" });
			return;
		}
		Account *me = account(s->gpProfile);
		if (!me) { reply(s, id, { "err", Str(GP_NOT_LOGGED_IN) }); return; }
		if (cmd == "gp.status") {
			s->gpStatus = ToInt(arg(0));
			s->gpStatusString = arg(1);
			s->gpLocation = arg(2);
			reply(s, id, { "ok" });
			broadcastStatus(me->id);
		} else if (cmd == "gp.addbuddy") {
			int target = ToInt(arg(0));
			Account *t = account(target);
			if (!t || target == me->id) { reply(s, id, { "err", Str(GP_ADDBUDDY_BAD_NEW) }); return; }
			if (me->buddies.count(target)) { reply(s, id, { "err", Str(GP_ADDBUDDY_ALREADY_BUDDY) }); return; }
			uint32_t now = (uint32_t)time(nullptr);
			t->requests.erase(std::remove_if(t->requests.begin(), t->requests.end(), [&](const PendingRequest &q) { return q.from == me->id; }), t->requests.end());
			t->requests.push_back({ me->id, now, arg(1) });
			dirty = true;
			reply(s, id, { "ok" });
			if (Session *ts = gpSession(target)) event(ts, { "gp.req", Str(me->id), Str(now), arg(1), me->nick, me->email });
		} else if (cmd == "gp.auth" || cmd == "gp.deny") {
			int from = ToInt(arg(0));
			size_t before = me->requests.size();
			me->requests.erase(std::remove_if(me->requests.begin(), me->requests.end(), [&](const PendingRequest &q) { return q.from == from; }), me->requests.end());
			bool had = before != me->requests.size();
			reply(s, id, { "ok" });
			if (had) dirty = true;
			if (had && cmd == "gp.auth") {
				if (Account *req = account(from)) {
					req->buddies.insert(me->id);
					if (Session *rs = gpSession(from)) event(rs, statusEvent(*me));
				}
			}
		} else if (cmd == "gp.delbuddy") {
			me->buddies.erase(ToInt(arg(0)));
			dirty = true;
			reply(s, id, { "ok" });
		} else if (cmd == "gp.msg") {
			int target = ToInt(arg(0));
			Account *t = account(target);
			if (!t) { reply(s, id, { "err", Str(GP_BM_NOT_BUDDY) }); return; }
			uint32_t now = (uint32_t)time(nullptr);
			if (Session *ts = gpSession(target)) event(ts, { "gp.msg", Str(me->id), Str(now), arg(1), me->nick, me->email });
			else { t->messages.push_back({ me->id, now, arg(1) }); dirty = true; }
			reply(s, id, { "ok" });
		} else if (cmd == "gp.delete") {
			int pid = me->id;
			reply(s, id, { "ok" });
			nickIndex.erase(lower(me->nick));
			accounts.erase(pid);
			for (auto &kv : accounts) {
				kv.second.buddies.erase(pid);
				auto &rq = kv.second.requests;
				rq.erase(std::remove_if(rq.begin(), rq.end(), [&](const PendingRequest &q) { return q.from == pid; }), rq.end());
			}
			dirty = true;
			s->gpProfile = 0;
			s->conn.flush();
			s->dead = true;
		} else if (cmd == "gp.logout") {
			int pid = me->id;
			s->gpProfile = 0;
			reply(s, id, { "ok" });
			broadcastStatus(pid);
		} else {
			reply(s, id, { "err", "0" });
		}
	}

	// -------------------------------------------------------------- chat / lobby
	int roomCount(bool started)
	{
		int n = 0;
		for (auto &r : rooms) if (r.second->type == kStaging && r.second->listed == !started && r.second->started == started) ++n;
		return n;
	}

	void handlePeer(Session *s, const std::string &id, const std::string &cmd, const Fields &a)
	{
		auto arg = [&](size_t i) { return i < a.size() ? a[i] : std::string(); };
		if (cmd == "peer.login") {
			std::string nick = arg(0);
			bool bad = nick.empty() || nick.size() > 30 || nick.find_first_of(" ,\\*") != std::string::npos;
			if (bad) { reply(s, id, { "err", Str(PEER_INVALID) }); return; }
			if (Session *o = peerByNick(nick)) if (o != s) { reply(s, id, { "err", Str(PEER_IN_USE) }); return; }
			if (isBot(nick)) { reply(s, id, { "err", Str(PEER_IN_USE) }); return; }
			s->peer = true;
			s->nick = nick;
			s->peerProfile = ToInt(arg(1));
			s->title = arg(2);
			reply(s, id, { "ok" });
			return;
		}
		if (!s->peer) { reply(s, id, { "err", Str(PEERNoConnection) }); return; }
		if (cmd == "peer.cdkey") {
			bool ok = !arg(0).empty();
			reply(s, id, { "ok", ok ? "1" : "0", ok ? "CD key accepted" : "Missing CD key" });
		} else if (cmd == "peer.groups") {
			Fields out{ "ok" };
			std::vector<Room *> groups;
			for (auto &r : rooms) if (r.second->type == kGroup) groups.push_back(r.second.get());
			out.push_back(Str((long long)groups.size()));
			int games = roomCount(false), playing = roomCount(true);
			for (Room *r : groups) {
				out.push_back(Str(r->id));
				out.push_back(r->name);
				out.push_back(Str((long long)r->members.size()));
				out.push_back(Str(r->maxPlayers));
				out.push_back(Str(games));
				out.push_back(Str(playing));
			}
			reply(s, id, out);
		} else if (cmd == "peer.joingroup") {
			auto it = rooms.find(ToInt(arg(0)));
			if (it == rooms.end() || it->second->type != kGroup) {
				log("%s: join group room %s failed: no such room", s->nick, arg(0));
				reply(s, id, { "err", Str(PEERJoinFailed) });
				return;
			}
			Fields out;
			int res = joinRoom(s, it->second.get(), "", out);
			if (res != PEERJoinSuccess) {
				log("%s: join group room failed (error %s)", s->nick, Str(res));
				reply(s, id, { "err", Str(res) });
				return;
			}
			out.insert(out.begin(), "ok");
			reply(s, id, out);
		} else if (cmd == "peer.create") {
			if (s->rooms[kStaging]) leaveRoom(s, kStaging, "");
			auto room = std::make_unique<Room>();
			Room *r = room.get();
			r->id = nextRoom++;
			r->type = kStaging;
			r->name = arg(0);
			r->maxPlayers = std::max(1, ToInt(arg(1), 8));
			r->password = arg(2);
			r->qrPort = (uint16_t)ToInt(arg(3));
			r->privateIP = ToUInt(arg(4));
			r->host = s;
			rooms[r->id] = std::move(room);
			Fields out;
			joinRoom(s, r, r->password, out);
			out.insert(out.begin(), Str(r->id));
			out.insert(out.begin(), "ok");
			reply(s, id, out);
			log("staging room created by %s: %s", s->nick, r->name);
		} else if (cmd == "peer.joinstaging") {
			auto it = rooms.find(ToInt(arg(0)));
			if (it == rooms.end() || it->second->type != kStaging) { reply(s, id, { "err", Str(PEERJoinFailed) }); return; }
			Fields out;
			int res = joinRoom(s, it->second.get(), arg(1), out);
			if (res != PEERJoinSuccess) { reply(s, id, { "err", Str(res) }); return; }
			out.insert(out.begin(), "ok");
			reply(s, id, out);
		} else if (cmd == "peer.leave") {
			int type = ToInt(arg(0));
			if (type == kGroup || type == kStaging) leaveRoom(s, type, arg(1));
			reply(s, id, { "ok" });
		} else if (cmd == "peer.msgroom") {
			int type = ToInt(arg(0));
			Room *r = (type == kGroup || type == kStaging) ? s->rooms[type] : nullptr;
			if (r) for (Session *m : r->members) event(m, { "peer.roommsg", Str(type), s->nick, arg(1), arg(2) });
			reply(s, id, { "ok" });
		} else if (cmd == "peer.msgplayer" || cmd == "peer.utmplayer") {
			std::set<Session *> sent;
			std::string list = arg(0);
			size_t start = 0;
			while (start <= list.size()) {
				size_t comma = list.find(',', start);
				std::string nick = list.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
				if (cmd == "peer.msgplayer" && isBot(nick)) {
					qmMessage(s, arg(2));
				} else if (cmd == "peer.utmplayer" && isRelayRequest(arg(1), arg(2))) {
					relayRequest(s, nick, arg(2));
				} else if (Session *t = peerByNick(nick)) {
					if (sent.insert(t).second) {
						if (cmd == "peer.msgplayer") event(t, { "peer.playermsg", s->nick, arg(1), arg(2) });
						else event(t, { "peer.playerutm", s->nick, arg(1), arg(2) });
					}
				}
				if (comma == std::string::npos) break;
				start = comma + 1;
			}
			reply(s, id, { "ok" });
		} else if (cmd == "peer.utmroom") {
			int type = ToInt(arg(0));
			Room *r = (type == kGroup || type == kStaging) ? s->rooms[type] : nullptr;
			if (r) for (Session *m : r->members) if (m != s) event(m, { "peer.roomutm", Str(type), s->nick, arg(1), arg(2) });
			reply(s, id, { "ok" });
		} else if (cmd == "peer.roomkeys") {
			int type = ToInt(arg(0));
			Room *r = (type == kGroup || type == kStaging) ? s->rooms[type] : nullptr;
			int n = ToInt(arg(1));
			if (r) {
				for (int i = 0; i < n; ++i) {
					std::string k = arg(2 + 2 * (size_t)i), v = arg(3 + 2 * (size_t)i);
					r->keys[s][k] = v;
					for (Session *m : r->members) event(m, { "peer.roomkey", Str(type), s->nick, k, v });
				}
			}
			reply(s, id, { "ok" });
		} else if (cmd == "peer.globalkeys") {
			int n = ToInt(arg(0));
			std::set<Session *> audience;
			for (Room *r : s->rooms) if (r) for (Session *m : r->members) audience.insert(m);
			for (int i = 0; i < n; ++i) {
				std::string k = arg(1 + 2 * (size_t)i), v = arg(2 + 2 * (size_t)i);
				s->globalKeys[k] = v;
				for (Session *m : audience) event(m, { "peer.globalkey", s->nick, k, v });
			}
			reply(s, id, { "ok" });
		} else if (cmd == "peer.ready") {
			for (int type : { kGroup, kStaging }) {
				Room *r = s->rooms[type];
				if (!r) continue;
				int old = r->flags[s];
				int nw = ToInt(arg(0)) ? (old | PEER_FLAG_READY) : (old & ~PEER_FLAG_READY);
				if (nw == old) continue;
				r->flags[s] = nw;
				for (Session *m : r->members) event(m, { "peer.flags", Str(type), s->nick, Str(old), Str(nw) });
			}
			reply(s, id, { "ok" });
		} else if (cmd == "peer.player") {
			if (isBot(arg(0))) { reply(s, id, { "ok", Str(opt.qmBotProfile), "0" }); return; }
			Session *t = peerByNick(arg(0));
			if (!t) { reply(s, id, { "err", "0" }); return; }
			reply(s, id, { "ok", Str(t->peerProfile), Str(t->ip) });
		} else if (cmd == "peer.list") {
			s->listing = true;
			reply(s, id, { "ok" });
			for (auto &r : rooms) {
				if (r.second->type != kStaging || !r.second->listed) continue;
				Fields f{ "peer.game", Str(PEER_ADD) };
				appendGame(f, r.second.get());
				event(s, f);
			}
			event(s, { "peer.listdone" });
		} else if (cmd == "peer.unlist") {
			s->listing = false;
			reply(s, id, { "ok" });
		} else if (cmd == "peer.report") {
			Room *r = s->rooms[kStaging];
			if (!r || r->host != s) { reply(s, id, { "err", "0" }); return; }
			r->sbKeys.clear();
			int n = ToInt(arg(0));
			for (int i = 0; i < n; ++i) r->sbKeys[arg(1 + 2 * (size_t)i)] = arg(2 + 2 * (size_t)i);
			r->sbKeys["gamename"] = s->title;
			bool wasListed = r->listed;
			r->listed = true;
			reply(s, id, { "ok" });
			notifyListers(r, wasListed ? PEER_UPDATE : PEER_ADD);
		} else if (cmd == "peer.unreport") {
			if (Room *r = s->rooms[kStaging]) if (r->host == s) unlist(r);
			reply(s, id, { "ok" });
		} else if (cmd == "peer.update") {
			auto it = rooms.find(ToInt(arg(0)));
			reply(s, id, { "ok" });
			if (it != rooms.end() && it->second->listed) {
				Fields f{ "peer.game", Str(PEER_UPDATE) };
				appendGame(f, it->second.get());
				event(s, f);
			}
		} else if (cmd == "peer.startgame") {
			Room *r = s->rooms[kStaging];
			if (r && r->host == s) {
				r->started = true;
				for (Session *m : r->members) if (m != s) event(m, { "peer.gamestarted", Str(s->ip), arg(0) });
				if (ToInt(arg(1)) == PEER_STOP_REPORTING) unlist(r);
				else if (r->listed) notifyListers(r, PEER_UPDATE);
			}
			reply(s, id, { "ok" });
		} else if (cmd == "peer.logout") {
			peerLogout(s);
			reply(s, id, { "ok" });
		} else {
			reply(s, id, { "err", "0" });
		}
	}

	void peerLogout(Session *s)
	{
		leaveRoom(s, kStaging, "Quit");
		leaveRoom(s, kGroup, "Quit");
		s->peer = false;
		s->listing = false;
	}

	// -------------------------------------------------------------- NAT traversal: relay
	// The game negotiates connections with "NAT" UTMs between players
	// (GameNetwork/NAT.cpp). A player whose punch-through failed sends the UTM
	// "RELAY<round>" to its peer; the server consumes it, opens a relay for the
	// pair and tells both players the relay address to use for each other
	// ("RELAYADDR <round> <ipHex> <port>", or "RELAYFAILED <round>").
	static bool isRelayRequest(const std::string &utmCmd, const std::string &params)
	{
		std::string c = utmCmd;
		if (!c.empty() && c.back() == '/') c.pop_back();
		return lower(c) == "nat" && params.compare(0, 5, "RELAY") == 0 && params.compare(0, 9, "RELAYADDR") != 0
			&& params.compare(0, 11, "RELAYFAILED") != 0;
	}

	/// Address the client should send relayed traffic to (host order).
	uint32_t relayAddressFor(Session *s)
	{
		uint32_t a = 0;
		if (!opt.relayAddress.empty() && ResolveIPv4(opt.relayAddress, a)) return ntohl(a);
		if (bindAddr != htonl(INADDR_ANY)) return ntohl(bindAddr);
		return ntohl(s->conn.localAddress());
	}

	void natUTM(Session *to, const std::string &fromNick, const std::string &params)
	{
		event(to, { "peer.playerutm", fromNick, "NAT", params });
	}

	SOCKET openRelaySocket(uint16_t &port)
	{
		if (opt.relayPortMin && opt.relayPortMax >= opt.relayPortMin) {
			int span = opt.relayPortMax - opt.relayPortMin + 1;
			int startAt = (int)(rng() % (unsigned)span);
			for (int i = 0; i < span; ++i) {
				SOCKET u = openUdp(bindAddr, (uint16_t)(opt.relayPortMin + (startAt + i) % span), port);
				if (u != INVALID_SOCKET) return u;
			}
			return INVALID_SOCKET;
		}
		return openUdp(bindAddr, 0, port);
	}

	void logRelay(const Relay &r, const char *what)
	{
		std::string key = r.key;
		for (char &c : key) if (c == '\t') c = ' ';
		log("%s", std::string("relay ") + what + " (" + key + "): forwarded " + Str((long long)r.end[0].packets) + " / "
			+ Str((long long)r.end[1].packets) + " packets");
	}

	static void closeRelay(Relay &r)
	{
		for (auto &e : r.end) if (e.sock != INVALID_SOCKET) { closesocket(e.sock); e.sock = INVALID_SOCKET; }
	}

	void relayRequest(Session *s, const std::string &targetNick, const std::string &params)
	{
		std::string round = Str(ToInt(params.substr(5)));
		Session *t = peerByNick(targetNick);
		if (!opt.relay || !t || t == s) {
			natUTM(s, t ? t->nick : targetNick, "RELAYFAILED " + round);
			return;
		}
		std::string a = lower(s->nick), b = lower(t->nick);
		bool swapped = b < a;
		std::string key = (swapped ? b + "\t" + a : a + "\t" + b) + "\t" + round;
		Relay *r = nullptr;
		for (auto &x : relays) if (x->key == key) r = x.get();
		if (!r) {
			int held = 0;
			for (auto &x : relays) if (x->end[0].nick == a || x->end[1].nick == a) ++held;
			auto nr = std::make_unique<Relay>();
			nr->key = key;
			bool ok = held < opt.relaysPerPlayer;
			for (int i = 0; ok && i < 2; ++i) {
				nr->end[i].sock = openRelaySocket(nr->end[i].port);
				ok = nr->end[i].sock != INVALID_SOCKET;
			}
			if (!ok) {
				closeRelay(*nr);
				natUTM(s, t->nick, "RELAYFAILED " + round);
				log("relay for %s refused or out of ports (%s)", s->nick, t->nick);
				return;
			}
			Session *first = swapped ? t : s, *second = swapped ? s : t;
			nr->end[0].nick = lower(first->nick);
			nr->end[0].expectIP = first->ip;
			nr->end[1].nick = lower(second->nick);
			nr->end[1].expectIP = second->ip;
			nr->lastActive = NowMs();
			r = nr.get();
			relays.push_back(std::move(nr));
			log("relay opened between %s and %s", s->nick, t->nick);
		}
		r->lastActive = NowMs();
		for (int i = 0; i < 2; ++i) {
			Session *me = r->end[i].nick == a ? s : t;
			Session *other = me == s ? t : s;
			r->end[i].expectIP = me->ip;
			natUTM(me, other->nick, "RELAYADDR " + round + " " + hex8(relayAddressFor(me)) + " " + Str(r->end[i].port));
		}
	}

	/// Forwards what arrived on one end of a relay.
	void relayRead(Relay &r, int i)
	{
		unsigned char buf[2048];
		for (int n = 0; n < 64; ++n) {
			sockaddr_in from;
			socklen_t fl = sizeof(from);
			int len = (int)recvfrom(r.end[i].sock, (char *)buf, sizeof(buf), 0, (sockaddr *)&from, &fl);
			if (len < 0) break;
			RelayEnd &in = r.end[i], &out = r.end[1 - i];
			if (in.expectIP && from.sin_addr.s_addr != in.expectIP) continue;	// not the player this end belongs to
			in.peer = from;	// latch (and follow NAT re-mappings from the same address)
			in.latched = true;
			r.lastActive = NowMs();
			if (!out.latched) continue;	// the other player has not sent anything yet
			sendto(out.sock, (const char *)buf, len, 0, (const sockaddr *)&out.peer, sizeof(out.peer));
			++in.packets;
		}
	}

	void relayExpire()
	{
		uint64_t now = NowMs();
		for (size_t i = 0; i < relays.size();) {
			if (now - relays[i]->lastActive > (uint64_t)opt.relayIdleMs) {
				logRelay(*relays[i], "closed");
				closeRelay(*relays[i]);
				relays.erase(relays.begin() + (long)i);
			} else {
				++i;
			}
		}
	}

	// -------------------------------------------------------------- NAT traversal: mangler
	// FirewallHelper sends a packed 20-byte ManglerData: CRC(4) magic(2)
	// PacketID(2) MyMangledPortNumber(2) OriginalPortNumber(2)
	// MyMangledAddress(4) NetCommandType(1) BlitzMe(1) Padding(2), 16-bit
	// fields big-endian, CRC (big-endian) over bytes 4..19. The mangler fills
	// in the address and port it saw the packet come from.
	void manglerRead()
	{
		unsigned char buf[512];
		for (int n = 0; n < 64; ++n) {
			sockaddr_in from;
			socklen_t fl = sizeof(from);
			int len = (int)recvfrom(manglerSock, (char *)buf, sizeof(buf), 0, (sockaddr *)&from, &fl);
			if (len < 0) break;
			if (len != 20) continue;
			uint32_t crc = ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) | ((uint32_t)buf[2] << 8) | buf[3];
			if (crc != gameCRC(buf + 4, 16)) continue;
			memcpy(buf + 8, &from.sin_port, 2);			// MyMangledPortNumber (network order)
			memcpy(buf + 12, &from.sin_addr.s_addr, 4);	// MyMangledAddress
			buf[16] = 44;								// NetCommandType: mangler response
			crc = gameCRC(buf + 4, 16);
			buf[0] = (unsigned char)(crc >> 24);
			buf[1] = (unsigned char)(crc >> 16);
			buf[2] = (unsigned char)(crc >> 8);
			buf[3] = (unsigned char)crc;
			sendto(manglerSock, (const char *)buf, 20, 0, (const sockaddr *)&from, sizeof(from));
		}
	}

	// -------------------------------------------------------------- QuickMatch bot
	// The game (PeerThread's doQuickMatch) joins the QuickMatch group room,
	// looks for the member whose profile is <QMBot> id from config.txt and
	// sends it its preferences privately:
	//   \CINFO\Widen\n\LadID\n\LadPass\n\PointsMin\n\PointsMax\n\Points\n
	//   \Discons\n\DisconMax\n\NumPlayers\n\Pings\s\IP\n\Side\n\Color\n\NAT\n
	//   \EXE\n\INI\n\Maps\0110...
	// and "\WIDEN" when the user widens the search. The bot answers privately
	// "MBOT:WORKING <poolSize>", "MBOT:WIDENINGSEARCH", and once a match is
	// made "MBOT:MATCHED <mapIndex> <seed> (<nick> <ip> <side> <color> <nat>)*"
	// to every player in it (ip as a host-order decimal; slot order = team
	// order). The room also gets "MBOT:POOLSIZE (<ladder> <size>)*".
	void botSay(Session *to, const std::string &text)
	{
		event(to, { "peer.playermsg", opt.qmBotNick, Str(NormalMessage), text });
	}

	QMEntry *qmFind(Session *s)
	{
		for (auto &e : qmPool) if (e.s == s) return &e;
		return nullptr;
	}

	void qmRemove(Session *s)
	{
		qmPool.erase(std::remove_if(qmPool.begin(), qmPool.end(), [&](const QMEntry &e) { return e.s == s; }), qmPool.end());
	}

	int qmPoolSize(int ladder)
	{
		int n = 0;
		for (auto &e : qmPool) if (e.ladder == ladder) ++n;
		return n;
	}

	void qmAnnouncePools()
	{
		if (!qmRoom) return;
		std::map<int, int> sizes;
		for (auto &e : qmPool) ++sizes[e.ladder];
		std::string text = "MBOT:POOLSIZE";
		for (auto &kv : sizes) text += " " + Str(kv.first) + " " + Str(kv.second);
		for (Session *m : qmRoom->members) event(m, { "peer.roommsg", Str(kGroup), opt.qmBotNick, Str(NormalMessage), text });
	}

	void qmMessage(Session *s, const std::string &text)
	{
		if (!qmRoom || s->rooms[kGroup] != qmRoom) return;	// only players in the QuickMatch channel
		std::vector<std::string> tok;
		size_t p = 0;
		while (p <= text.size()) {
			size_t e = text.find('\\', p);
			tok.push_back(text.substr(p, e == std::string::npos ? std::string::npos : e - p));
			if (e == std::string::npos) break;
			p = e + 1;
		}
		if (!tok.empty() && tok[0].empty()) tok.erase(tok.begin());
		if (tok.empty()) return;
		std::string what = lower(tok[0]);
		if (what == "widen") {
			if (QMEntry *e = qmFind(s)) {
				e->widened = true;
				botSay(s, "MBOT:WIDENINGSEARCH");
				qmMatch();
			}
			return;
		}
		if (what != "cinfo") return;
		std::map<std::string, std::string> kv;
		for (size_t i = 1; i + 1 < tok.size(); i += 2) kv[lower(tok[i])] = tok[i + 1];
		auto num = [&](const char *k, int def) { auto it = kv.find(k); return it == kv.end() ? def : ToInt(it->second, def); };
		qmRemove(s);
		QMEntry e;
		e.s = s;
		e.ladder = num("ladid", 0);
		e.ladderPass = num("ladpass", 0);
		e.numPlayers = std::max(2, std::min(8, num("numplayers", 2)));
		e.points = num("points", 0);
		e.pointsMin = num("pointsmin", 0);
		e.pointsMax = num("pointsmax", 100);
		e.discons = num("discons", 0);
		e.disconMax = num("disconmax", 0);
		e.side = num("side", -1);
		e.color = num("color", -1);
		e.nat = num("nat", 0);
		e.exeCRC = num("exe", 0);
		e.iniCRC = num("ini", 0);
		e.maps = kv["maps"];
		e.pings = kv["pings"];
		e.maxPing = num("maxping", 0);
		e.joined = NowMs();
		qmPool.push_back(e);
		log("quickmatch: %s joined the pool (maps %s)", s->nick, e.maps);
		botSay(s, "MBOT:WORKING " + Str(qmPoolSize(e.ladder)));
		qmAnnouncePools();
		qmMatch();
	}

	bool qmWidened(const QMEntry &e, uint64_t now) const
	{
		return e.widened || now - e.joined >= (uint64_t)opt.qmWidenMs;
	}

	/// Estimated ping between two players in ms, as the game's GameSpyInfo::getPingValue:
	/// the best sum of both players' pings to the same ping server.
	int qmPingValue(const QMEntry &a, const QMEntry &b) const
	{
		const int timeout = opt.qmPingTimeoutMs;
		if (a.pings.empty() || b.pings.empty()) return 0;	// no ping servers configured / measured: unknown, don't filter
		if (a.pings.size() != b.pings.size() || a.pings.size() % 2) return timeout;
		auto hex = [](const std::string &s, size_t i) { return (int)strtol(s.substr(i, 2).c_str(), nullptr, 16); };
		int best = 255 + 255;
		for (size_t i = 0; i < a.pings.size(); i += 2) best = std::min(best, hex(a.pings, i) + hex(b.pings, i));
		return best * timeout / (255 + 255);
	}

	/// Whether `b` fits `a`'s limits.
	bool qmAccepts(const QMEntry &a, const QMEntry &b, uint64_t now) const
	{
		if (a.maxPing > 0 && a.maxPing < opt.qmPingTimeoutMs && qmPingValue(a, b) > a.maxPing) return false;	// never widened
		if (qmWidened(a, now)) return true;
		if (a.disconMax > 0 && b.discons > a.disconMax) return false;
		if (a.points <= 100 && b.points <= 100) return true;	// beginners always fit each other
		long long lo = (long long)a.points * a.pointsMin / 100, hi = (long long)a.points * std::max(100, a.pointsMax) / 100;
		return b.points >= lo && b.points <= hi;
	}

	bool qmCompatible(const QMEntry &a, const QMEntry &b, uint64_t now) const
	{
		if (a.ladder != b.ladder || a.ladderPass != b.ladderPass || a.numPlayers != b.numPlayers) return false;
		if (a.exeCRC != b.exeCRC || a.iniCRC != b.iniCRC) return false;	// same game build and data
		if (a.maps.size() != b.maps.size()) return false;
		bool commonMap = false;
		for (size_t i = 0; i < a.maps.size() && !commonMap; ++i) commonMap = a.maps[i] == '1' && b.maps[i] == '1';
		return commonMap && qmAccepts(a, b, now) && qmAccepts(b, a, now);
	}

	/// Forms every complete match the pool allows (players in arrival order).
	void qmMatch()
	{
		uint64_t now = NowMs();
		bool changed = false;
		for (size_t i = 0; i < qmPool.size();) {
			std::vector<size_t> group{ i };
			for (size_t j = i + 1; j < qmPool.size() && (int)group.size() < qmPool[i].numPlayers; ++j) {
				bool fits = true;
				for (size_t g : group) fits = fits && qmCompatible(qmPool[g], qmPool[j], now);
				if (fits) {
					// the group must still share a map
					bool shared = false;
					for (size_t m = 0; m < qmPool[i].maps.size() && !shared; ++m) {
						bool all = qmPool[j].maps[m] == '1';
						for (size_t g : group) all = all && qmPool[g].maps[m] == '1';
						shared = all;
					}
					if (shared) group.push_back(j);
				}
			}
			if ((int)group.size() < qmPool[i].numPlayers) { ++i; continue; }
			std::vector<int> maps;
			for (size_t m = 0; m < qmPool[i].maps.size(); ++m) {
				bool all = true;
				for (size_t g : group) all = all && qmPool[g].maps[m] == '1';
				if (all) maps.push_back((int)m);
			}
			int mapIndex = maps[rng() % maps.size()];
			int seed = (int)(rng() & 0x7fffffff);
			std::string text = "MBOT:MATCHED " + Str(mapIndex) + " " + Str(seed);
			for (size_t g : group) {
				const QMEntry &e = qmPool[g];
				text += " " + e.s->nick + " " + Str((int32_t)ntohl(e.s->ip)) + " " + Str(e.side) + " " + Str(e.color) + " " + Str(e.nat);
			}
			std::vector<Session *> players;
			for (size_t g : group) players.push_back(qmPool[g].s);
			for (Session *p : players) botSay(p, text);
			for (Session *p : players) qmRemove(p);
			log("quickmatch: %s", text);
			changed = true;
		}
		if (changed) qmAnnouncePools();
	}

	// -------------------------------------------------------------- persistent storage
	static std::string slotName(const std::string &type, const std::string &index) { return type + ":" + index; }

	void handlePS(Session *s, const std::string &id, const std::string &cmd, const Fields &a)
	{
		auto arg = [&](size_t i) { return i < a.size() ? a[i] : std::string(); };
		if (cmd == "ps.authpm") {
			Account *acc = account(ToInt(arg(0)));
			if (!acc || Md5Hex(s->challenge + acc->pwhash) != arg(1)) { reply(s, id, { "err", "Invalid profile or password" }); return; }
			s->authed.insert(acc->id);
			reply(s, id, { "ok", Str(acc->id) });
		} else if (cmd == "ps.authcd") {
			std::string hash = arg(1);
			if (hash.empty()) { reply(s, id, { "err", "Missing CD key" }); return; }
			auto it = cdkeys.find(hash);
			int pid;
			if (it == cdkeys.end()) {
				pid = nextProfile++;
				Account &acc = accounts[pid];
				acc.id = pid;
				acc.nick = "cdkey_" + hash.substr(0, 8);
				cdkeys[hash] = pid;
				dirty = true;
			} else {
				pid = it->second;
			}
			s->authed.insert(pid);
			reply(s, id, { "ok", Str(pid) });
		} else if (cmd == "ps.get") {
			Account *acc = account(ToInt(arg(0)));
			if (!acc) { reply(s, id, { "err" }); return; }
			auto slot = acc->data.find(slotName(arg(1), arg(2)));
			std::string keys = arg(3), out;
			// "\key1\key2" selects keys; empty selects everything
			std::vector<std::string> want;
			size_t p = 0;
			while (p < keys.size()) {
				if (keys[p] == '\\') { ++p; continue; }
				size_t e = keys.find('\\', p);
				want.push_back(keys.substr(p, e == std::string::npos ? std::string::npos : e - p));
				p = e == std::string::npos ? keys.size() : e;
			}
			if (slot != acc->data.end()) {
				if (want.empty()) {
					for (auto &kv : slot->second) out += "\\" + kv.first + "\\" + kv.second;
				} else {
					for (auto &k : want) {
						auto f = slot->second.find(k);
						if (f != slot->second.end()) out += "\\" + k + "\\" + f->second;
					}
				}
			}
			reply(s, id, { "ok", out });
		} else if (cmd == "ps.set") {
			int pid = ToInt(arg(0));
			Account *acc = account(pid);
			bool privateWrite = arg(1) == "1" || arg(1) == "3";	// pd_private_rw / pd_public_rw need authentication
			if (!acc || (privateWrite && !s->authed.count(pid)) || arg(1) == "0" || arg(1) == "2") { reply(s, id, { "err" }); return; }
			auto &slot = acc->data[slotName(arg(1), arg(2))];
			// "\key\value\key\value"
			std::string kv = arg(3);
			std::vector<std::string> parts;
			size_t p = 0;
			if (!kv.empty() && kv[0] == '\\') p = 1;
			while (p <= kv.size()) {
				size_t e = kv.find('\\', p);
				parts.push_back(kv.substr(p, e == std::string::npos ? std::string::npos : e - p));
				if (e == std::string::npos) break;
				p = e + 1;
			}
			for (size_t i = 0; i + 1 < parts.size(); i += 2) if (!parts[i].empty()) slot[parts[i]] = parts[i + 1];
			dirty = true;
			reply(s, id, { "ok" });
		} else if (cmd == "ps.report") {
			FILE *f = fopen((opt.dataDir + "/gamereports.log").c_str(), "ab");
			if (f) {
				std::string line = EncodeLine({ Str((long long)time(nullptr)), Str(s->ip), arg(0), arg(1) });
				fwrite(line.data(), 1, line.size(), f);
				fclose(f);
			}
			reply(s, id, { "ok" });
		} else {
			reply(s, id, { "err" });
		}
	}

	// -------------------------------------------------------------- HTTP
	/// config.txt served when <www> has none: points the game at this server's
	/// QuickMatch bot and mangler. (QuickMatch maps, ladders and the rest come
	/// from a real config.txt; see GameSpy/GSConfig.cpp for the format.)
	std::string defaultConfig(Session *s)
	{
		std::string c = "# Generated by port_lobby_server. Put a config.txt in the www directory to replace it.\n";
		if (qmRoom) c += "<QMBot>\nid = " + Str(opt.qmBotProfile) + "\n</QMBot>\n";
		if (manglerSock != INVALID_SOCKET) {
			uint32_t a = relayAddressFor(s);
			char host[32];
			snprintf(host, sizeof(host), "%u.%u.%u.%u", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
			c += "<Manglers>\n" + std::string(host) + ":" + Str(manglerPort) + "\n</Manglers>\n";
		}
		{
			// ping servers: the games' ping strings (QuickMatch's ping limit) measure the way to this server
			uint32_t a = relayAddressFor(s);
			char host[32];
			snprintf(host, sizeof(host), "%u.%u.%u.%u", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
			c += "<PingServers>\n" + std::string(host) + "\n</PingServers>\n";
			c += "<PingDuration>\ntimeout = " + Str(opt.qmPingTimeoutMs) + "\n</PingDuration>\n";
		}
		c += "<Custom>\nrestricted = 0\n</Custom>\n";
		return c;
	}

	void handleHttp(Session *s)
	{
		std::string &in = s->conn.inBuffer();
		size_t end = in.find("\r\n\r\n");
		if (end == std::string::npos) end = in.find("\n\n");
		if (end == std::string::npos) { if (in.size() > 16384) s->dead = true; return; }
		std::string reqLine = in.substr(0, in.find_first_of("\r\n"));
		in.clear();
		std::string method = reqLine.substr(0, reqLine.find(' '));
		size_t p1 = reqLine.find(' ');
		size_t p2 = reqLine.find(' ', p1 + 1);
		std::string path = p1 == std::string::npos ? "/" : reqLine.substr(p1 + 1, p2 == std::string::npos ? std::string::npos : p2 - p1 - 1);
		if (path.compare(0, 7, "http://") == 0) {	// proxy-style absolute URI
			size_t slash = path.find('/', 7);
			path = slash == std::string::npos ? "/" : path.substr(slash);
		}
		size_t q = path.find('?');
		if (q != std::string::npos) path.resize(q);
		bool okPath = !path.empty() && path[0] == '/' && path.find("..") == std::string::npos && path.find('\\') == std::string::npos;
		std::string body;
		bool found = false;
		if (okPath) {
			std::string file = (opt.wwwDir.empty() ? opt.dataDir + "/www" : opt.wwwDir) + path;
			if (FILE *f = fopen(file.c_str(), "rb")) {
				char buf[65536];
				size_t n;
				while ((n = fread(buf, 1, sizeof(buf), f)) > 0) body.append(buf, n);
				fclose(f);
				found = true;
			}
		}
		const bool isConfig = okPath && path.size() >= 11 && lower(path.substr(path.size() - 11)) == "/config.txt";
		if (!found && isConfig) {
			body = defaultConfig(s);
			found = true;
		}
		// message of the day: a short default when the www directory has none
		if (!found && okPath && path.find("/MOTD-") != std::string::npos) {
			body = "Welcome to this port_lobby_server. Put MOTD-<language>.txt files in its www directory to change this message.\n";
			found = true;
		}
		// the game treats a config.txt under 100 bytes as a failed download ("cannot connect")
		if (found && isConfig && body.size() < 100)
			body += "\n# (padded by port_lobby_server: the game rejects a config.txt shorter than 100 bytes)\n";
		std::string resp = found ? "HTTP/1.0 200 OK\r\n" : "HTTP/1.0 404 Not Found\r\n";
		if (!found) body = "Not found\n";
		resp += "Content-Type: text/plain\r\nContent-Length: " + Str((long long)body.size()) + "\r\nConnection: close\r\n\r\n";
		if (method != "HEAD") resp += body;
		s->conn.sendRaw(resp);
		s->conn.flush();
		s->dead = true;	// HTTP/1.0: one request per connection
		log("http %s %s", method, path);
	}

	// -------------------------------------------------------------- dispatch
	void handleLine(Session *s, const Fields &f)
	{
		if (!s->greeted) {
			if (f.size() >= 1 && f[0] == "LOBBY") {
				s->greeted = true;
				s->challenge = makeChallenge();
				event(s, { "hello", Str(s->ip), Str(s->rport), s->challenge });
			} else {
				s->dead = true;
			}
			return;
		}
		if (f.size() < 3 || f[0] != "R") return;
		const std::string &id = f[1], &cmd = f[2];
		Fields args(f.begin() + 3, f.end());
		if (cmd.compare(0, 3, "gp.") == 0) handleGP(s, id, cmd, args);
		else if (cmd.compare(0, 5, "peer.") == 0) handlePeer(s, id, cmd, args);
		else if (cmd.compare(0, 3, "ps.") == 0) handlePS(s, id, cmd, args);
		else if (cmd == "ping") reply(s, id, { "ok" });
		else reply(s, id, { "err", "unknown command" });
	}

	void dropSession(Session *s)
	{
		if (s->peer) peerLogout(s);
		if (s->gpProfile) {
			int pid = s->gpProfile;
			s->gpProfile = 0;
			broadcastStatus(pid);
		}
		s->conn.flush();
		s->conn.close();
	}

	bool start(const Options &o)
	{
		opt = o;
		SocketsInit();
#if defined(_WIN32)
		_mkdir(opt.dataDir.c_str());	// <direct.h>
#else
		mkdir(opt.dataDir.c_str(), 0755);
#endif
		load();
		listenSock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		if (listenSock == INVALID_SOCKET) return false;
		int one = 1;
		setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
		sockaddr_in sa;
		memset(&sa, 0, sizeof(sa));
		sa.sin_family = AF_INET;
		sa.sin_port = htons(opt.port);
		sa.sin_addr.s_addr = htonl(INADDR_ANY);
		if (!opt.bindAddress.empty()) {
			uint32_t addr;
			if (!ResolveIPv4(opt.bindAddress, addr)) return false;
			sa.sin_addr.s_addr = addr;
		}
		if (bind(listenSock, (sockaddr *)&sa, sizeof(sa)) != 0 || listen(listenSock, 64) != 0) {
			closesocket(listenSock);
			listenSock = INVALID_SOCKET;
			return false;
		}
		bindAddr = sa.sin_addr.s_addr;
		socklen_t len = sizeof(sa);
		getsockname(listenSock, (sockaddr *)&sa, &len);
		port = ntohs(sa.sin_port);
		unsigned long nb = 1;
		ioctlsocket(listenSock, (long)FIONBIO, &nb);
		if (opt.manglerPort >= 0) {
			manglerSock = openUdp(bindAddr, (uint16_t)opt.manglerPort, manglerPort);
			if (manglerSock == INVALID_SOCKET) {
				manglerPort = 0;
				fprintf(stderr, "[lobby] cannot open the UDP mangler port %d; NAT detection will be unavailable\n", opt.manglerPort);
			}
		}
		return true;
	}

	void poll(int timeoutMs)
	{
		if (listenSock == INVALID_SOCKET) { SleepMs(timeoutMs); return; }
		fd_set rd;
		FD_ZERO(&rd);
		FD_SET(listenSock, &rd);
		int maxfd = (int)listenSock;
		for (auto &s : sessions) {
			if (s->conn.isOpen()) {
				FD_SET((SOCKET)s->conn.socket(), &rd);
				maxfd = std::max(maxfd, (int)s->conn.socket());
			}
		}
		auto addUdp = [&](SOCKET u) { if (u != INVALID_SOCKET) { FD_SET(u, &rd); maxfd = std::max(maxfd, (int)u); } };
		addUdp(manglerSock);
		for (auto &rl : relays) for (auto &e : rl->end) addUdp(e.sock);
		timeval tv;
		tv.tv_sec = timeoutMs / 1000;
		tv.tv_usec = (timeoutMs % 1000) * 1000;
		int r = select(maxfd + 1, &rd, nullptr, nullptr, &tv);
		if (r > 0 && FD_ISSET(listenSock, &rd)) {
			for (;;) {
				sockaddr_in ca;
				socklen_t cl = sizeof(ca);
				SOCKET c = accept(listenSock, (sockaddr *)&ca, &cl);
				if (c == INVALID_SOCKET) break;
				auto s = std::make_unique<Session>();
				s->conn.adopt((intptr_t)c);
				s->ip = ca.sin_addr.s_addr;
				s->rport = ntohs(ca.sin_port);
				s->created = NowMs();
				sessions.push_back(std::move(s));
			}
		}
		for (size_t i = 0; i < sessions.size(); ++i) {
			Session *s = sessions[i].get();
			if (s->dead || !s->conn.isOpen()) continue;
			if (r > 0 && FD_ISSET((SOCKET)s->conn.socket(), &rd)) {
				if (!s->conn.readSome()) s->dead = true;
			}
			if (!s->greeted && !s->http) {
				const std::string &in = s->conn.inBuffer();
				if (in.compare(0, 4, "GET ") == 0 || in.compare(0, 5, "HEAD ") == 0) s->http = true;
			}
			if (s->http) { handleHttp(s); continue; }
			std::string line;
			while (!s->dead && s->conn.takeLine(line)) handleLine(s, DecodeLine(line));
			if (!s->greeted && NowMs() - s->created > 30000) s->dead = true;
		}
		if (r > 0) {
			if (manglerSock != INVALID_SOCKET && FD_ISSET(manglerSock, &rd)) manglerRead();
			for (auto &rl : relays)
				for (int e = 0; e < 2; ++e)
					if (rl->end[e].sock != INVALID_SOCKET && FD_ISSET(rl->end[e].sock, &rd)) relayRead(*rl, e);
		}
		if (NowMs() - lastQMCheck >= 1000) {	// time-based widening, idle relays
			lastQMCheck = NowMs();
			if (!qmPool.empty()) qmMatch();
			relayExpire();
		}
		for (auto &s : sessions) s->conn.flush();
		for (size_t i = 0; i < sessions.size();) {
			if (sessions[i]->dead || !sessions[i]->conn.isOpen()) {
				Session *s = sessions[i].get();
				s->dead = true;
				dropSession(s);
				sessions.erase(sessions.begin() + (long)i);
			} else {
				++i;
			}
		}
		save();
	}

	void shutdown()
	{
		for (auto &s : sessions) { s->dead = true; dropSession(s.get()); }
		sessions.clear();
		if (listenSock != INVALID_SOCKET) closesocket(listenSock);
		listenSock = INVALID_SOCKET;
		if (manglerSock != INVALID_SOCKET) closesocket(manglerSock);
		manglerSock = INVALID_SOCKET;
		for (auto &rl : relays) { logRelay(*rl, "closed"); closeRelay(*rl); }
		relays.clear();
		qmPool.clear();
		save();
	}
};

LobbyServer::LobbyServer() : m(new Impl) {}
LobbyServer::~LobbyServer() { m->shutdown(); }
bool LobbyServer::start(const Options &options) { return m->start(options); }
uint16_t LobbyServer::port() const { return m->port; }
uint16_t LobbyServer::manglerPort() const { return m->manglerSock != INVALID_SOCKET ? m->manglerPort : 0; }
void LobbyServer::poll(int timeoutMs) { m->poll(timeoutMs); }
void LobbyServer::run(const std::atomic<bool> &stop)
{
	while (!stop) m->poll(50);
}
void LobbyServer::shutdown() { m->shutdown(); }

} // namespace PortServer

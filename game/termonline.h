/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	termonline.h: the PLAY ONLINE tab of the Play page (ONLINEPLAN.md sections 1, 12): offline
**	until GO ONLINE; then the players and games found through Nostr; hosting and joining with
**	the same setup table as SINGLE PLAYER; requests, join codes, chat, the router questions;
**	and starting the match. Included by termui.cpp after the Play page's definitions (it uses
**	them directly). All network work is in p2pnet.cpp, on its own thread.
*/

// (its headers, p2pnet.h p2pengine.h p2pgame.h p2pcrypto.h pfs.h, are included at the top of termui.cpp)

namespace OnlineUI {

static Online::Snapshot s_snap;
static int s_snapVersion = -1;
static bool s_userIdle = false;	// no key pressed for 3 minutes (termui)
static int s_gameSel = 0, s_playerSel = 0;	// the lobby's two lists: the chosen game, the chosen player (0: you)
static int s_listFocus = 0;					// which list the arrows move in: 0 the games, 1 the players
static enum { TYPE_NONE, TYPE_CHAT, TYPE_CODE } s_typing = TYPE_NONE;
static std::string s_typed;
static bool s_codeWatch = false;
static int s_maxObservers = Online::MAX_OBSERVERS;	// (watchers: not limited)
static bool s_private = false;
static uint8_t s_lastHash[32];		// joined: the setup's map we checked
static int s_lastHashKey = -2;
static uint32_t s_lastHashSeed = 0;
static int s_lastHashSize = 0, s_lastHashPlayers = 0;
static bool s_matchRunning = false;
static Online::Setup s_matchSetup;	// the match being played (its teams: who wins if the host leaves)
static int s_matchSlot = -1;		// our place in it (-1: watching)
static bool s_hostGone = false;		// the host left it: ended here
static bool s_outOfStep = false;	// the games went out of step: ended here
static int s_shownRequest = -1;		// hosting: the request to watch shown in the game
static bool s_reported = false;		// Service Record: our statement about this match is made
static std::vector<int> s_leftAlive;	// the players who left this match while still in it (their slots)
static std::string s_ending;		// why the match ended, shown when back on the Play page
// a player's Service Record card (Enter on a player in the list): over the lobby until BACK
static struct Card { bool open = false; std::string key, name, fingerprint; bool me = false; int top = 0; } s_card;

static bool online() { return s_snap.state != Online::OFFLINE; }
static bool inSetup() { return s_snap.state == Online::HOSTING || s_snap.state == Online::JOINED || s_snap.state == Online::STARTING; }
static bool hosting() { return s_snap.amHost && inSetup(); }
static bool joined() { return !s_snap.amHost && inSetup(); }
static int mySlot() { return s_snap.mySlot; }
static bool hasRequests() { return !s_snap.requests.empty(); }
static int lobbyButtonsRow() { return 3; }	// (rows: 0 tabs, 1 name, 2 the games and the players, 3 the buttons)
static const int LOBBY_LISTS_ROW = 2;

// ---------------------------------------------------------------- the map's hash
static void lightingBytes(MapGen::Bytes &lighting)
{
	if (File *f = TheFileSystem->openFile("Maps\\Map01\\Map01.map", File::READ | File::BINARY)) {
		lighting.resize((size_t)std::max(0, f->size()));
		if (!lighting.empty()) f->read(lighting.data(), (Int)lighting.size());
		f->close();
	}
}

static int setupPlayers(const Online::Setup &s)
{
	int n = 0;
	for (const Online::SetupSlot &sl : s.slots) if (sl.kind != Online::KIND_CLOSED && sl.kind != Online::KIND_OPEN) ++n;
	return std::max(2, n);
}

/// SHA-256 of the map file the setup means: a fixed map from the game's content, or the random
/// map made from its seed and size (the same bytes on every computer).
static bool mapHash(int map, uint32_t seed, int size, int players, uint8_t out[32], MapGen::Bytes *bytes = NULL)
{
	MapGen::Bytes data;
	if (map == RANDOM_MAP) {
		MapGen::Bytes lighting;
		lightingBytes(lighting);
		const MapGen::Map m = MapGen::generateRandom(players, seed, size / (int)MapGen::CELL);
		std::string entry, error;
		data = MapGen::write(m, "maps\\random\\random.map", "Random map", "MAP:Random", lighting, entry, &error);
	} else {
		AsciiString path;
		path.format("maps\\%s\\%s.map", MAPS[map].folder, MAPS[map].folder);
		File *f = TheFileSystem->openFile(path.str(), File::READ | File::BINARY);
		if (!f) return false;
		data.resize((size_t)std::max(0, f->size()));
		if (!data.empty()) f->read(data.data(), (Int)data.size());
		f->close();
	}
	if (data.empty()) return false;
	P2P::Crypto::sha256(data.data(), data.size(), out);
	if (bytes) bytes->swap(data);
	return true;
}

// ---------------------------------------------------------------- the setup <-> the table
static Online::Setup setupFromPlay()
{
	const Play &p = s_play;
	Online::Setup s;
	s.map = p.map == RANDOM_MAP ? Online::RANDOM_MAP : (uint8_t)p.map;
	if (p.map == RANDOM_MAP && !p.randomSeed) s_play.randomSeed = (uint32_t)(GetTickCount() * 2654435761u) | 1;
	s.randomSeed = p.map == RANDOM_MAP ? s_play.randomSeed : 0;
	s.randomSize = (uint16_t)(p.map == RANDOM_MAP ? p.randomSize : 2400);
	s.mapName = MAPS[p.map].name;
	s.cash = (uint8_t)p.cash;
	s.speed = (uint8_t)p.speed;
	s.superweapons = p.limitSuperweapons ? 1 : 0;
	s.maxObservers = (uint8_t)s_maxObservers;
	for (int i = 0; i < MAX_SLOTS; ++i) {
		const Slot &sl = p.slots[i];
		Online::SetupSlot &o = s.slots[i];
		o.army = (uint8_t)sl.army; o.color = (int8_t)sl.color; o.team = (uint8_t)sl.team; o.start = (uint8_t)sl.start;
		if (!slotUsable(i)) { o.kind = Online::KIND_CLOSED; continue; }
		switch (sl.type) {
			case SLOT_YOU: case SLOT_REMOTE: o.kind = Online::KIND_PLAYER; o.name = sl.remoteName; o.key = sl.remoteKey; break;
			case SLOT_OPEN: o.kind = Online::KIND_OPEN; break;
			case SLOT_EASY: o.kind = Online::KIND_EASY; break;
			case SLOT_MEDIUM: o.kind = Online::KIND_MEDIUM; break;
			case SLOT_HARD: o.kind = Online::KIND_HARD; break;
			default: o.kind = Online::KIND_CLOSED; break;
		}
	}
	mapHash(p.map, s.randomSeed, s.randomSize, setupPlayers(s), s.mapHash);
	return s;
}

// joined: our own place's last edit (steady ms). Until the host's answer to it can have come, the
// host's older copies of our place don't undo it (quick edits were lost: each push carried the
// fields an older echo had put back); after that the host's copy counts again (it may refuse a
// colour or start position someone else has).
static long long s_myEditMs = 0;
static long long steadyMs() { return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

/// The table as the online setup says (joined: all of it; hosting: the players who joined).
static void playFromSetup(const Online::Setup &s, int mySlot, bool everything)
{
	Play &p = s_play;
	if (everything) {
		p.map = s.map == Online::RANDOM_MAP ? RANDOM_MAP : std::min<int>(s.map, NUM_MAPS - 2);
		p.randomSeed = s.randomSeed;
		p.randomSize = s.randomSize;
		p.cash = std::min<int>(s.cash, NUM_CASH - 1);
		p.speed = std::min<int>(s.speed, NUM_SPEEDS - 1);
		p.limitSuperweapons = s.superweapons != 0;
		s_maxObservers = s.maxObservers;
	}
	for (int i = 0; i < MAX_SLOTS; ++i) {
		const Online::SetupSlot &o = s.slots[i];
		Slot &sl = p.slots[i];
		const bool me = i == mySlot;
		if (!everything && !(o.kind == Online::KIND_PLAYER && i != 0) && sl.type != SLOT_REMOTE) continue;
		if (!everything && sl.type == SLOT_REMOTE && o.kind != Online::KIND_PLAYER) { sl = Slot(); sl.type = SLOT_OPEN; continue; }
		switch (o.kind) {
			case Online::KIND_PLAYER: sl.type = me ? SLOT_YOU : SLOT_REMOTE; break;
			case Online::KIND_OPEN: sl.type = SLOT_OPEN; break;
			case Online::KIND_EASY: sl.type = SLOT_EASY; break;
			case Online::KIND_MEDIUM: sl.type = SLOT_MEDIUM; break;
			case Online::KIND_HARD: sl.type = SLOT_HARD; break;
			default: sl.type = SLOT_CLOSED; break;
		}
		sl.remoteName = o.name;
		sl.remoteKey = o.key;
		if (me && everything && s_myEditMs && steadyMs() - s_myEditMs < 2000) continue;	// (our edit is on its way)
		sl.army = std::min<int>(o.army, NUM_ARMIES - 1);
		sl.color = std::max(-1, std::min<int>(o.color, NUM_COLORS - 1));
		sl.team = std::min<int>(o.team, 4);
		sl.start = std::min<int>(o.start, MAX_SLOTS);
	}
}

static void pushSetup()
{
	if (hosting() && s_snap.state == Online::HOSTING) Online::updateSetup(setupFromPlay());
}

static void pushMyChoices();
static void afterEdit();

static void pushMyChoices()
{
	if (!joined() || s_snap.observer || s_snap.mySlot < 1) return;
	const Slot &sl = s_play.slots[s_snap.mySlot];
	Online::setMyChoices((uint8_t)sl.army, (int8_t)sl.color, (uint8_t)sl.team, (uint8_t)sl.start);
	s_myEditMs = steadyMs();
}

static void afterEdit()
{
	if (hosting()) pushSetup();
	else if (joined()) pushMyChoices();
}

// ---------------------------------------------------------------- starting the match
static void startMatch(const Online::MatchStart &ms);

/// Once a frame (Play page and the game): the online thread's state.
static void poll()
{
	if (!Online::isOnline()) {
		if (s_snap.state != Online::OFFLINE) { s_snap = Online::Snapshot(); s_snapVersion = -1; }
		return;
	}
	if (s_myEditMs && steadyMs() - s_myEditMs >= 2000) { s_myEditMs = 0; s_snapVersion = -1; }	// (the host's copy of our place counts again)
	Online::Snapshot s = Online::snapshot();
	if (s.version != s_snapVersion) {
		const bool wasSetup = inSetup();
		s_snap = s;
		s_snapVersion = s.version;
		if (inSetup()) {
			if (joined()) {
				playFromSetup(s.setup, s.mySlot, true);
				// our own copy of the map must be the host's (plan 7)
				const int map = s.setup.map == Online::RANDOM_MAP ? RANDOM_MAP : s.setup.map;
				const int players = setupPlayers(s.setup);
				if (map != s_lastHashKey || s.setup.randomSeed != s_lastHashSeed || s.setup.randomSize != s_lastHashSize || players != s_lastHashPlayers) {
					s_lastHashKey = map; s_lastHashSeed = s.setup.randomSeed; s_lastHashSize = s.setup.randomSize; s_lastHashPlayers = players;
					if (!mapHash(map, s.setup.randomSeed, s.setup.randomSize, players, s_lastHash)) memset(s_lastHash, 0, 32);
				}
				static const uint8_t ZERO[32] = {};
				if (memcmp(s.setup.mapHash, ZERO, 32) != 0 && memcmp(s_lastHash, s.setup.mapHash, 32) != 0) {
					if (getenv("PORT_ONLINE_TRACE")) fprintf(stderr, "[online] map check: map %d players %d mine %s host's %s\n", map, players,
						P2P::Crypto::toHex(s_lastHash, 32).c_str(), P2P::Crypto::toHex(s.setup.mapHash, 32).c_str());
					Online::mapMismatch();
				}
			} else if (hosting()) playFromSetup(s.setup, 0, false);
			if (!wasSetup) { s_play.row = 1; s_play.col = 0; s_play.button = 0; }
		} else if (wasSetup && s_play.mode == MODE_ONLINE) {
			s_play.row = 0; s_play.button = 0;
			defaultSlots();
		}
	}
	Online::MatchStart ms;
	if (Online::takeMatchStart(ms)) startMatch(ms);
}

// ---------------------------------------------------------------- going online and offline
static void goOnline()
{
	if (!Online::goOnline(s_play.name)) {
		const std::string why = Online::snapshot().message;
		tell("Online", "Online play could not start" + (why.empty() ? std::string(".") : ": " + why));
		return;
	}
	s_snapVersion = -1;
	s_gameSel = 0; s_playerSel = 0; s_listFocus = 0;
	poll();
}

static void goOffline()
{
	if (s_matchRunning) return;	// (the match ends first)
	Online::goOffline();
	s_snap = Online::Snapshot();
	s_snapVersion = -1;
	s_typing = TYPE_NONE;
}

// ---------------------------------------------------------------- the buttons of the online tab
static std::vector<std::string> buttons()
{
	if (!online()) return {"GO ONLINE", "BACK"};
	if (hosting()) return {"START", "LEAVE"};
	if (joined()) return {"LEAVE"};
	if (s_snap.state == Online::JOINING) return {"CANCEL"};
	return {"HOST GAME", "JOIN GAME", "HOST PRIVATE", "JOIN PRIVATE", "WATCH", "GO OFFLINE", "BACK"};
}

static std::string lowerText(std::string s) { for (char &c : s) c = (char)tolower((unsigned char)c); return s; }

/// The games: open ones first, then full ones, then started ones; each by host name.
static int gameGroup(const Online::GameEntry &g) { return g.inMatch ? 2 : g.players >= g.maxPlayers ? 1 : 0; }
static std::vector<Online::GameEntry> listedGames()
{
	std::vector<Online::GameEntry> v(s_snap.games.begin(), s_snap.games.end());
	std::stable_sort(v.begin(), v.end(), [](const Online::GameEntry &a, const Online::GameEntry &b) {
		const int ga = gameGroup(a), gb = gameGroup(b);
		if (ga != gb) return ga < gb;
		return lowerText(a.hostName) < lowerText(b.hostName);
	});
	return v;
}

/// The players (you too): active ones first, then idle ones; each by name.
struct ListedPlayer { std::string name, key, fingerprint, status; bool idle = false, me = false, newKey = false; int elo = 1000; };
static std::vector<ListedPlayer> listedPlayers()
{
	std::vector<ListedPlayer> v;
	ListedPlayer me;
	me.name = s_play.name; me.key = s_snap.myKey; me.fingerprint = s_snap.myFingerprint; me.idle = s_userIdle; me.me = true;
	me.status = s_userIdle ? "idle" : "online";
	me.elo = s_snap.myElo;
	v.push_back(me);
	for (const Online::PlayerEntry &pe : s_snap.players) {
		ListedPlayer l;
		l.name = pe.name; l.key = pe.key; l.fingerprint = pe.fingerprint; l.status = pe.status; l.idle = pe.status == "idle"; l.newKey = pe.newKey; l.elo = pe.elo;
		v.push_back(l);
	}
	std::stable_sort(v.begin(), v.end(), [](const ListedPlayer &a, const ListedPlayer &b) {
		if (a.idle != b.idle) return !a.idle;
		return lowerText(a.name) < lowerText(b.name);
	});
	return v;
}

static void hostGame(bool priv)
{
	s_private = priv;
	defaultSlots();
	fitSlotsToMap();
	s_play.slots[0].remoteName = s_play.name;
	s_play.slots[0].remoteKey = s_snap.myKey;
	Online::host(setupFromPlay(), priv);
}

static void button(const std::string &name)
{
	const std::vector<Online::GameEntry> games = listedGames();
	const bool haveGame = s_gameSel >= 0 && s_gameSel < (int)games.size();
	if (name == "GO ONLINE") goOnline();
	else if (name == "GO OFFLINE") { goOffline(); s_play.row = 0; }
	else if (name == "HOST GAME") hostGame(false);
	else if (name == "HOST PRIVATE") hostGame(true);
	else if (name == "JOIN GAME" || name == "WATCH") {
		if (!haveGame) { tell("Online", "Choose a game in the list first (up and down)."); return; }
		const Online::GameEntry &g = games[(size_t)s_gameSel];
		if (!g.compatible) { tell("Online", "That game runs another version of the game. Quit the game to update, then try again."); return; }
		if (name == "JOIN GAME" && g.inMatch) { tell("Online", "That match has already started: you can watch it."); return; }
		if (name == "JOIN GAME" && g.maxPlayers > 0 && g.players >= g.maxPlayers) { tell("Online", "That game is full: you can watch it."); return; }
		Online::join(g.id, name == "WATCH");
	} else if (name == "JOIN PRIVATE") { s_typing = TYPE_CODE; s_typed.clear(); s_codeWatch = false; }
	else if (name == "LEAVE" || name == "CANCEL") { Online::leave(); s_play.row = 0; }
	else if (name == "START") {
		// the random armies are picked here (the main thread knows the armies); the host checks the rest
		Online::Setup resolved = setupFromPlay();
		for (int i = 0; i < MAX_SLOTS; ++i)
			if (resolved.slots[i].army == 0) resolved.slots[i].army = (uint8_t)(1 + (GetTickCount() / 7 + i * 13) % (NUM_ARMIES - 1));
		Online::start(resolved);
	} else if (name == "BACK") { savePlayPrefs(); go(HOME); }	// (online stays online: only GO OFFLINE goes offline)
}

// ---------------------------------------------------------------- keys
/// Keys for the online tab; true if handled.
static bool key(int key)
{
	Play &p = s_play;
	// a Service Record card: the history scrolls; Enter (BACK) or Esc closes it
	if (s_card.open) {
		const int n = (int)Online::serviceRecord(s_card.key).history.size();
		if (key == KEY_UP) s_card.top = std::max(0, s_card.top - 1);
		else if (key == KEY_DOWN) s_card.top = std::min(std::max(0, n - 1), s_card.top + 1);
		else if (key == KEY_PAGEUP) s_card.top = std::max(0, s_card.top - 10);
		else if (key == KEY_PAGEDOWN) s_card.top = std::min(std::max(0, n - 1), s_card.top + 10);
		else if (key == KEY_ENTER || key == KEY_ESC || key == ' ') { click(); s_card.open = false; }
		return true;
	}
	// typing a chat line or a join code
	if (s_typing != TYPE_NONE) {
		if (key == KEY_ESC) { s_typing = TYPE_NONE; return true; }
		if (key == KEY_ENTER) {
			if (s_typing == TYPE_CHAT) Online::chat(s_typed);
			else Online::joinCode(s_typed, s_codeWatch);
			s_typing = TYPE_NONE;
			return true;
		}
		if (key == KEY_TAB && s_typing == TYPE_CODE) { s_codeWatch = !s_codeWatch; return true; }
		if (key == KEY_BACKSPACE || key == KEY_DELETE) { if (!s_typed.empty()) s_typed.pop_back(); return true; }
		const size_t max = s_typing == TYPE_CHAT ? 120 : 40;
		if (key >= 32 && key < 127 && s_typed.size() < max) s_typed += (char)key;
		return true;
	}
	// the router questions (plan 14.3)
	if (s_snap.askPortMapping || s_snap.askPermanentMapping) {
		if (key == 'y' || key == 'Y' || key == 'n' || key == 'N') {
			const bool yes = key == 'y' || key == 'Y';
			if (s_snap.askPermanentMapping) Online::answerPermanentMapping(yes); else Online::answerPortMapping(yes);
			s_snap.askPortMapping = s_snap.askPermanentMapping = false;
		}
		return true;
	}
	// requests to join (hosting): A accepts, D declines the first one; B blocks
	if (hosting() && !s_snap.requests.empty()) {
		if (key == 'a' || key == 'A') { Online::accept(s_snap.requests[0].id); return true; }
		if (key == 'd' || key == 'D') { Online::decline(s_snap.requests[0].id); return true; }
	}
	if (inSetup() && (key == 't' || key == 'T') && !(p.row >= 1 && p.row <= MAX_SLOTS && p.col == 0 && p.slots[p.row - 1].type == SLOT_YOU)) {
		s_typing = TYPE_CHAT; s_typed.clear(); return true;
	}
	if (inSetup()) return false;	// (the setup: the table, termui)
	// the lobby: rows 0 tabs, 1 name, 2 the games and the players (online), 3 the buttons
	const std::vector<std::string> bs = buttons();
	const int nb = (int)bs.size();
	const std::vector<Online::GameEntry> games = listedGames();
	const std::vector<ListedPlayer> players = listedPlayers();
	const int ngames = (int)games.size(), nplayers = (int)players.size();	// (the players: you too)
	if (key == KEY_ESC) { button("BACK"); return true; }
	if (p.row == LOBBY_LISTS_ROW && online()) {
		int &sel = s_listFocus == 0 ? s_gameSel : s_playerSel;
		const int n = s_listFocus == 0 ? ngames : nplayers;
		if (key == KEY_LEFT || key == KEY_RIGHT || key == KEY_TAB || key == KEY_BACKTAB) { s_listFocus = 1 - s_listFocus; return true; }
		if (key == KEY_UP) { if (sel <= 0) p.row = 1; else --sel; return true; }
		if (key == KEY_DOWN) { if (sel >= n - 1) { p.row = lobbyButtonsRow(); p.button = 0; } else ++sel; return true; }
		if (key == KEY_PAGEUP || key == KEY_PAGEDOWN) { sel = std::max(0, std::min(n - 1, sel + (key == KEY_PAGEUP ? -8 : 8))); return true; }
		if (key == KEY_ENTER && s_listFocus == 0 && ngames) { p.row = lobbyButtonsRow(); p.button = 1; return true; }	// (Enter on a game: the JOIN GAME button)
		if (key == KEY_ENTER && s_listFocus == 1 && sel < nplayers) {	// (Enter on a player: their Service Record)
			const ListedPlayer &pe = players[(size_t)sel];
			s_card = Card();
			s_card.open = true; s_card.key = pe.key; s_card.name = pe.name; s_card.fingerprint = pe.fingerprint; s_card.me = pe.me;
			click();
			return true;
		}
		if ((key == 'b' || key == 'B') && (s_listFocus == 0 ? sel < ngames : sel < nplayers && !players[(size_t)sel].me)) {	// (block: a game's host, or a player)
			std::string k, who, fp;
			if (s_listFocus == 0) { const Online::GameEntry &g = games[(size_t)sel]; k = g.hostKey; who = g.hostName; fp = g.hostFingerprint; }
			else { const ListedPlayer &pe = players[(size_t)sel]; k = pe.key; who = pe.name; fp = pe.fingerprint; }
			FILE *f = fopen((Platform::DataRoot() + "/online/blocked.txt").c_str(), "a");
			if (f) { fprintf(f, "%s %s\n", k.c_str(), who.c_str()); fclose(f); }
			tell("Blocked", who + " (" + fp + ") is blocked from the next time you go online.");
			return true;
		}
		return true;
	}
	if (key == KEY_UP) { p.row = std::max(0, p.row - 1); if (p.row == LOBBY_LISTS_ROW && !online()) p.row = 1; return true; }
	if (key == KEY_DOWN) { p.row = std::min(lobbyButtonsRow(), p.row + 1); if (p.row == LOBBY_LISTS_ROW && !online()) p.row = lobbyButtonsRow(); return true; }
	if (p.row == 0) return false;	// (the tabs: termui)
	if (p.row == lobbyButtonsRow()) {
		if (key == KEY_LEFT || key == KEY_BACKTAB) cycle(p.button, nb, -1);
		else if (key == KEY_RIGHT || key == KEY_TAB) cycle(p.button, nb, 1);
		else if (key == KEY_ENTER || key == ' ') { click(); button(bs[(size_t)std::min(p.button, nb - 1)]); }
		return true;
	}
	if (p.row == 1) {
		if (key == KEY_ENTER) { Online::setName(p.name); savePlayPrefs(); p.row = lobbyButtonsRow(); return true; }
		typeName(key);
		return true;
	}
	return true;
}

// ---------------------------------------------------------------- drawing
static std::string stateText()
{
	switch (s_snap.state) {
		case Online::OFFLINE: return "You are offline.";
		case Online::CONNECTING: return "Online · connecting to the relays...";
		case Online::FAILED: return s_snap.message;
		default: break;
	}
	char t[160];
	snprintf(t, sizeof(t), "Online · connected to %d of %d relays", s_snap.relaysConnected, s_snap.relaysTotal);
	std::string s = t;
	if (!s_snap.relaysDown.empty()) {	// (the ones not answering: tried again now and then)
		s += " · not answering:";
		for (const std::string &r : s_snap.relaysDown) s += " " + r;
	}
	if (s_snap.clockSkewMinutes) { snprintf(t, sizeof(t), " · your computer's clock is wrong by about %d minutes", std::abs(s_snap.clockSkewMinutes)); s += t; }
	return s;
}

/// The frame's address label: your public address while online (a STUN server tells it when
/// you go online; nothing is asked while offline).
static std::string ipText()
{
	if (!Online::isOnline()) return "IP: offline";
	const std::string ip = Online::publicIp();
	return "IP: " + (ip.empty() ? std::string("finding...") : ip);
}

/// A list in a box: its lines (text on the left; on the right, aligned to the box's edge), the
/// chosen one (sel), scrolled to keep it in sight; ▲ ▼ on the right edge when there is more
/// above or below.
static const uint8_t GOLD = 220, RED = 196;
struct ListLine { std::string left; uint8_t leftColor; std::string right; uint8_t rightColor; std::string mid = std::string(); uint8_t midColor = 0; };
/// The right-hand text's width in a list line: the fingerprint's first half when the box is narrow.
static int listRightWidth(int inner, const std::string &right, const std::string &mid)
{
	if (right.empty()) return 0;
	const int midW = mid.empty() ? 0 : utf8Length(mid) + 2;
	return inner < utf8Length(right) + midW + 10 ? std::min(9, utf8Length(right)) : utf8Length(right);
}
static void listBox(int x, int y, int w, int h, const std::vector<ListLine> &lines, int sel, bool focused, const std::string &empty)
{
	box(x, y, w, h, focused ? G3 : FRAMEC, BG);
	const int rows = std::max(1, h - 2), inner = w - 4;
	if (lines.empty()) { text(x + 2, y + 1, empty, DIM, BG, NORMAL, inner); return; }
	int top = std::max(0, std::min(sel - rows / 2, (int)lines.size() - rows));
	for (int k = 0; k < rows && top + k < (int)lines.size(); ++k) {
		const ListLine &l = lines[(size_t)(top + k)];
		const bool chosen = top + k == sel;
		if (chosen && focused) put(x + 1, y + 1 + k, U'▸', G1, BG);
		const int rw = listRightWidth(inner, l.right, l.mid);
		const std::string right = l.right.substr(0, (size_t)rw);	// (narrow: the fingerprint's first half)
		const int mw = utf8Length(l.mid), mx = inner - rw - (rw ? 2 : 0) - mw;	// (the middle column: just left of the right one)
		const int lw = std::max(0, (l.mid.empty() ? (right.empty() ? inner : inner - rw) : mx) - 1);
		text(x + 2, y + 1 + k, l.left, chosen && focused ? G1 : l.leftColor, BG, NORMAL, lw);
		if (!l.mid.empty() && mx > 0) text(x + 2 + mx, y + 1 + k, l.mid, l.midColor, BG, NORMAL, mw);
		if (!right.empty()) text(x + 2 + inner - rw, y + 1 + k, right, l.rightColor, BG, NORMAL, rw);
	}
	if (top > 0) put(x + w - 2, y, U'▲', G2, BG);
	if (top + rows < (int)lines.size()) put(x + w - 2, y + h - 1, U'▼', G2, BG);
}

/// The lobby (offline or online, not in a game): rows 1 name, 2 the games and the players.
static void drawLobby(int y, int W0, int H0)
{
	Play &p = s_play;
	const bool fName = p.row == 1;
	if (fName) put(4, y, U'▸', G1, BG);
	text(8, y, "YOUR NAME", DIM, BG);
	field(26, y, 26, p.name + (fName && (Term::frame() / 15) % 2 ? "_" : ""), fName, G2);
	if (online()) {	// (your player ID: see the players' list and the requests to join)
		text(8, y + 1, "YOUR FINGERPRINT", DIM, BG);
		text(28, y + 1, s_snap.myFingerprint, TEXT, BG, NORMAL, W0 - 32);
	}
	y += 3;
	text(8, y, stateText(), online() ? TEXT : DIM, BG, NORMAL, W0 - 14);
	if (!s_snap.message.empty() && online() && s_snap.state != Online::FAILED) text(8, y + 1, s_snap.message, DIM, BG, NORMAL, W0 - 14);
	if (!online()) {
		if (!s_ending.empty()) text(8, y + 1, s_ending, AMBER, BG, NORMAL, W0 - 14);
		return;
	}
	y += 3;
	// the games (left) and the players (right), each in a box that scrolls
	const bool lists = p.row == LOBBY_LISTS_ROW;
	const int boxH = std::max(3, H0 - 7 - (y + 1));
	const int gw = std::max(40, std::min((W0 - 12) * 3 / 5, W0 - 12 - 60)), pwx = 8 + gw + 2, pw = W0 - 6 - pwx;
	const std::vector<Online::GameEntry> games = listedGames();
	const std::vector<ListedPlayer> players = listedPlayers();
	const int nplayers = (int)players.size();
	s_gameSel = std::max(0, std::min(s_gameSel, (int)games.size() - 1));
	s_playerSel = std::max(0, std::min(s_playerSel, nplayers - 1));
	text(8, y, "GAMES", lists && s_listFocus == 0 ? G1 : DIM, BG);
	text(15, y, std::to_string(games.size()), G1, BG);
	text(pwx, y, "PLAYERS ONLINE", lists && s_listFocus == 1 ? G1 : DIM, BG);
	text(pwx + 15, y, std::to_string(nplayers), G1, BG);	// (everyone seen online, you included)
	{	// "ELO" over the score column (as listBox places it)
		const int inner = pw + 1 - 4, rw = listRightWidth(inner, "0000 0000 0000 0000", "0000"), mx = inner - rw - 2 - 4;
		if (mx > 18) text(pwx + 1 + mx + 1, y, "ELO", lists && s_listFocus == 1 ? G1 : DIM, BG);
	}
	std::vector<ListLine> gl, pl;
	const int64_t now = (int64_t)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	for (const Online::GameEntry &g : games) {
		// open (green, can be joined), full (gold), started (red, with how long it has gone on)
		const int group = gameGroup(g);
		char t[200], r[48];
		snprintf(t, sizeof(t), "%-20s %-14s %d/%d%s", g.hostName.c_str(), g.mapName.c_str(), g.players, g.maxPlayers, g.compatible ? "" : "  other version");
		if (group == 2) {
			const long long secs = std::max<long long>(0, now - g.startedAt);
			if (secs >= 3600) snprintf(r, sizeof(r), "started %lld:%02lld:%02lld", secs / 3600, (secs / 60) % 60, secs % 60);
			else snprintf(r, sizeof(r), "started %02lld:%02lld", secs / 60, secs % 60);
		} else snprintf(r, sizeof(r), "%s", group == 1 ? "full" : "open");
		const uint8_t c = group == 0 ? G2 : group == 1 ? GOLD : RED;
		gl.push_back({t, c, r, c});
	}
	for (const ListedPlayer &pe : players) {	// active: the name green, the score white, the fingerprint gold; idle: all grey
		char elo[16];
		snprintf(elo, sizeof(elo), "%4d", pe.elo);
		pl.push_back({(pe.idle ? "(idle) " : "") + pe.name + (pe.me ? " (Me)" : "") + (pe.newKey ? "  NEW KEY" : ""), pe.idle ? DIM : G2, pe.fingerprint, pe.idle ? DIM : GOLD, elo, pe.idle ? DIM : TEXT});
	}
	listBox(6, y + 1, gw + 1, boxH, gl, s_gameSel, lists && s_listFocus == 0, "No games yet. Host one, or wait for someone to.");
	listBox(pwx - 1, y + 1, pw + 1, boxH, pl, s_playerSel, lists && s_listFocus == 1, "");
	// the chosen one in full, under the boxes
	if (lists && s_listFocus == 0 && s_gameSel < (int)games.size()) {
		const Online::GameEntry &g = games[(size_t)s_gameSel];
		text(8, H0 - 6, "Host " + g.hostName + " · " + g.hostFingerprint + (g.observers ? " · watching " + std::to_string(g.observers) : ""), DIM, BG, NORMAL, W0 - 14);
	} else if (lists && s_listFocus == 1 && s_playerSel < nplayers) {
		const ListedPlayer &pe = players[(size_t)s_playerSel];
		text(8, H0 - 6, pe.name + (pe.me ? " (Me)" : "") + " · " + pe.fingerprint + " · " + pe.status, DIM, BG, NORMAL, W0 - 14);
	}
}

/// The Service Record card of the player chosen in the list (true: drawn, with its keys).
static bool drawCard(int W0, int H0)
{
	if (!s_card.open) return false;
	if (!online()) { s_card.open = false; return false; }
	const ServiceRecord::Record r = Online::serviceRecord(s_card.key);
	const int w = std::min(W0 - 10, 92), h = std::max(14, std::min(H0 - 6, 34));	// (inside the screen's frame)
	const int x = (W0 - w) / 2, y = (H0 - h) / 2;
	fill(x, y, w, h, U' ', TEXT, BAR);
	put(x, y, U'┌', G1, BAR); put(x + 1, y, U'─', G1, BAR);
	put(x + w - 1, y, U'┐', G1, BAR); put(x + w - 2, y, U'─', G1, BAR);
	put(x, y + h - 1, U'└', G1, BAR); put(x + 1, y + h - 1, U'─', G1, BAR);
	put(x + w - 1, y + h - 1, U'┘', G1, BAR); put(x + w - 2, y + h - 1, U'─', G1, BAR);
	text(x + 3, y + 1, "SERVICE RECORD", G1, BAR);
	// who, the score, the counts (closer together on a small screen)
	const bool tight = h < 22;
	const int in = w - 6;
	int ry = y + (tight ? 2 : 3);
	const int nw = text(x + 3, ry, s_card.name + (s_card.me ? " (Me)" : ""), G2, BAR, NORMAL, in);
	text(x + 3 + nw + 2, ry, s_card.fingerprint, GOLD, BAR, NORMAL, std::max(0, in - nw - 2));
	ry += tight ? 1 : 2;
	text(x + 3, ry, "ELO", DIM, BAR);
	text(x + 8, ry, std::to_string(ServiceRecord::shown(r.elo)), G1, BAR);
	++ry;
	const std::pair<const char *, int> counts[] = {{"WINS", r.wins}, {"LOSSES", r.losses}, {"SURRENDERS", r.surrenders}, {"DISCONNECTS", r.disconnects}};
	int cx = x + 3;
	for (auto &c : counts) {
		const int cw = utf8Length(c.first) + 1 + (int)std::to_string(c.second).size();
		if (cx > x + 3 && cx + cw > x + 3 + in) { cx = x + 3; ++ry; }	// (narrow: on two lines)
		cx += text(cx, ry, c.first, DIM, BAR) + 1;
		cx += text(cx, ry, std::to_string(c.second), TEXT, BAR) + 4;
	}
	ry += tight ? 1 : 2;
	// the history: one line per game, newest first, in a box that scrolls
	const int n = (int)r.history.size();
	text(x + 3, ry, "HISTORY", DIM, BAR);
	text(x + 11, ry, std::to_string(n) + (n == 1 ? " game" : " games"), TEXT, BAR);
	const int bx = x + 2, by = ry + 1, bw = w - 4, bh = std::max(3, y + h - 3 - by);
	box(bx, by, bw, bh, FRAMEC, BAR);
	const int rows = std::max(1, bh - 2);
	s_card.top = std::max(0, std::min(s_card.top, n - rows));
	if (!n) text(bx + 2, by + 1, "No rated matches yet: every player starts at 1000.", DIM, BAR, NORMAL, bw - 4);
	for (int k = 0; k < rows && s_card.top + k < n; ++k) {
		const ServiceRecord::Game &gm = r.history[(size_t)(s_card.top + k)];
		const bool narrow = bw - 4 < 82;	// (a small screen: a shorter line)
		char when[32] = "";
		const time_t t = (time_t)gm.time;
		if (const struct tm *lt = localtime(&t)) strftime(when, sizeof(when), narrow ? "%m-%d %H:%M" : "%Y-%m-%d %H:%M", lt);
		const int before = ServiceRecord::shown(gm.before), after = ServiceRecord::shown(gm.after);
		const std::string result = std::string(ServiceRecord::outcomeWord(gm.outcome)) + (gm.disputed ? (narrow ? "*" : " (disputed)") : "");
		char line[160];
		if (narrow) snprintf(line, sizeof(line), "%s %-11s %dp %d→%d %+d", when, result.c_str(), gm.players, before, after, after - before);
		else snprintf(line, sizeof(line), "%-16s   %-17s  %d players   ELO %4d → %4d  (%+d)", when, result.c_str(), gm.players, before, after, after - before);
		const uint8_t c = gm.outcome == ServiceRecord::OUT_WIN ? G2 : gm.outcome == ServiceRecord::OUT_NONE ? DIM : gm.outcome == ServiceRecord::OUT_DISCONNECT ? RED : AMBER;
		text(bx + 2, by + 1 + k, line, c, BAR, NORMAL, bw - 4);
	}
	if (s_card.top > 0) put(bx + bw - 2, by, U'▲', G2, BAR);
	if (s_card.top + rows < n) put(bx + bw - 2, by + bh - 1, U'▼', G2, BAR);
	centerIn(x, w, y + h - 2, "[ BACK ]", G1, BAR);
	keyBar({{"↑↓", "scroll"}, {"PGUP PGDN", "page"}, {"ENTER", "back"}});
	return true;
}

/// A request to join or watch, as the host sees it: NAME [FINGERPRINT] wants to ... (NEW KEY: a
/// name seen before with another key: maybe someone else using that name)
static std::string requestText(const Online::Request &r)
{
	return r.name + " [" + r.fingerprint + "]" + (r.newKey ? " (NEW KEY)" : "") + " wants to " + (r.watch ? "watch the game" : "join") + ":  A accept  D decline";
}

/// Hosting or joined: the join code (in the frame's top edge); above the buttons, a request to
/// join, else the last chat line or the latest message (the row between the settings and the
/// buttons: the settings and the map end above it)
static void drawSetupExtras(int W0, int H0)
{
	const int y = H0 - 5;
	if (hosting() && s_snap.privateGame && !s_snap.joinCode.empty()) {
		const std::string t = " JOIN CODE: " + s_snap.joinCode + " ";
		text((W0 - utf8Length(t)) / 2, 2, t, G1, BG);
	}
	if (hosting() && !s_snap.requests.empty()) {
		const Online::Request &r = s_snap.requests[0];
		std::string t = requestText(r);
		if (s_snap.requests.size() > 1) t += "  (+" + std::to_string(s_snap.requests.size() - 1) + ")";
		text(8, y, t, r.newKey ? AMBER : G1, BG, NORMAL, W0 - 12);
		return;
	}
	const std::vector<std::string> &chat = s_snap.chat;
	if (!chat.empty()) text(8, y, chat.back(), TEXT, BG, NORMAL, W0 - 12);
	else if (!s_snap.message.empty()) text(8, y, s_snap.message, DIM, BG, NORMAL, W0 - 12);
}

/// The input line (chat, join code) and the router questions, over the key bar.
static bool drawInput(int W0, int H0)
{
	if (s_snap.askPortMapping || s_snap.askPermanentMapping) {
		const std::string q = s_snap.askPermanentMapping ?
			"Your router can only open the port permanently. It will be closed when you stop hosting. Y/N" :
			"Open a port on your router while you host? Anyone on the internet could then reach this game's port; only accepted players get in. Y/N";
		fill(0, H0 - 1, W0, 1, U' ', TEXT, BAR);
		text(1, H0 - 1, q, G1, BAR, NORMAL, W0 - 2);
		return true;
	}
	if (s_typing == TYPE_NONE) return false;
	fill(0, H0 - 1, W0, 1, U' ', TEXT, BAR);
	const std::string label = s_typing == TYPE_CHAT ? "SAY: " : (s_codeWatch ? "JOIN CODE (to watch, TAB: to play): " : "JOIN CODE (to play, TAB: to watch): ");
	text(1, H0 - 1, label + s_typed + ((Term::frame() / 15) % 2 ? "_" : " "), G1, BAR, NORMAL, W0 - 2);
	return true;
}

// ---------------------------------------------------------------- the match
static void startMatch(const Online::MatchStart &ms)
{
	if (!ms.observer && (ms.localSlot < 0 || ms.localSlot >= MAX_SLOTS)) { Online::matchEnded(); return; }
	const Online::Setup &s = ms.setup;
	const int map = s.map == Online::RANDOM_MAP ? RANDOM_MAP : s.map;
	const int players = setupPlayers(s);
	AsciiString path;
	MapGen::Bytes bytes;
	uint8_t h[32];
	if (!mapHash(map, s.randomSeed, s.randomSize, players, h, &bytes) || memcmp(h, s.mapHash, 32) != 0) {
		Online::mapMismatch();
		tell("Online", "Your copy of the map differs from the host's: the match can't start.");
		return;
	}
	if (map == RANDOM_MAP) {
		// the random map, made from the host's seed: into the player's maps folder (as single player)
		AsciiString folder;
		folder.format("Online%u", (unsigned)(s.randomSeed % 10));
		AsciiString dir = TheMapCache->getUserMapDir();
		dir.concat("\\"); dir.concat(folder);
		CreateDirectory(TheMapCache->getUserMapDir().str(), NULL);
		CreateDirectory(dir.str(), NULL);
		path = dir; path.concat("\\"); path.concat(folder); path.concat(".map");
		File *f = TheLocalFileSystem->openFile(path.str(), File::WRITE | File::CREATE | File::TRUNCATE | File::BINARY);
		const bool ok = f && f->write(bytes.data(), (Int)bytes.size()) == (Int)bytes.size();
		if (f) f->close();
		if (!ok) { Online::mapMismatch(); tell("Online", "The map could not be written."); return; }
	} else path.format("maps\\%s\\%s.map", MAPS[map].folder, MAPS[map].folder);
	path.toLower();
	TheMapCache->updateCache();
	const MapMetaData *md = TheMapCache->findMap(path);
	if (!md) { Online::mapMismatch(); tell("Online", "The map is missing."); return; }
	if (TheGameLogic->isInGame()) TheGameLogic->clearGameData(FALSE);
	// the game's setup, built the same way on every computer
	if (!TheP2PGame) TheP2PGame = NEW SkirmishGameInfo;
	else if (TheP2PGame->isInGame()) TheP2PGame->endGame();
	GameInfo *gi = TheP2PGame;
	gi->init();
	gi->clearSlotList();
	gi->reset();
	gi->enterGame();	// (else the engine finds no local slot)
	// every player's "address" is a placeholder (the engine wants one; real addresses never go
	// into the game's setup, so they are never in a replay either)
	auto fakeIp = [](int slot) { return (UnsignedInt)(0x0A000001 + slot); };
	for (int i = 0; i < MAX_SLOTS; ++i) {
		const Online::SetupSlot &o = s.slots[i];
		GameSlot gs;
		if (o.kind == Online::KIND_CLOSED || o.kind == Online::KIND_OPEN) gs.setState(::SLOT_CLOSED);
		else {
			if (o.kind == Online::KIND_PLAYER) {
				UnicodeString name;
				name.translate(AsciiString(o.name.c_str()));
				gs.setState(::SLOT_PLAYER, name, fakeIp(i));
				gs.setName(name);
				gs.setPort(8088);
			} else gs.setState(o.kind == Online::KIND_EASY ? ::SLOT_EASY_AI : o.kind == Online::KIND_HARD ? ::SLOT_BRUTAL_AI : ::SLOT_MED_AI);
			gs.setColor(o.color);
			gs.setPlayerTemplate(templateFor(ARMIES[std::max(1, std::min<int>(o.army, NUM_ARMIES - 1))]));
			gs.setStartPos(o.start > 0 ? o.start - 1 : -1);
			gs.setTeamNumber(o.team > 0 ? o.team - 1 : -1);
		}
		gi->setSlot(i, gs);
	}
	gi->setLocalIP(ms.observer ? 0x0A0000FF : fakeIp(ms.localSlot));
	gi->setSeed((Int)ms.seed);
	Money cash;
	cash.deposit(CASH[std::min<int>(s.cash, NUM_CASH - 1)], FALSE);
	gi->setStartingCash(cash);
	gi->setSuperweaponRestriction(s.superweapons ? 1 : 0);
	static const Int ECONOMY[NUM_SPEEDS] = {1, 3, 9, 36, 72};
	gi->setEconomyFactor(ECONOMY[std::min<int>(s.speed, NUM_SPEEDS - 1)]);
	gi->setMap(path);
	gi->setMapCRC(md->m_CRC);
	gi->setMapSize(md->m_filesize);
	TheWritableGlobalData->m_mapName = path;
	if (ms.observer) {
		// watching (plan 9): the replay player, fed the host's delayed command stream
		if (TheNetwork) { delete TheNetwork; TheNetwork = NULL; }
		int elapsed = 0;	// (a late watcher: the match started this long ago, by its game card)
		for (const Online::GameEntry &g : s_snap.games)
			if (g.inMatch && g.startedAt > 0 && g.hostKey == s.slots[0].key) {
				const int64_t now = (int64_t)std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
				elapsed = (int)std::max<int64_t>(0, std::min<int64_t>(180, now - g.startedAt));
			}
		s_matchSlot = -1;	// (watchers make no statement)
		s_reported = true;
		P2PEngine::beginObserve(elapsed);
		if (!TheRecorder->startLive(GameInfoToAsciiString(gi), (Int)ms.seed)) {
			P2PEngine::end();
			Online::matchEnded();
			tell("Online", "The match's setup could not be read.");
			return;
		}
		s_matchRunning = true;
		s_ending.clear();
		go(WATCH);
		return;
	}
	s_matchSetup = s;
	s_matchSlot = ms.localSlot;
	s_hostGone = false;
	s_outOfStep = false;
	s_shownRequest = -1;
	s_reported = false;
	s_leftAlive.clear();
	// the engine's lockstep network, on the online module instead of its old packet layer
	if (TheNetwork) { delete TheNetwork; TheNetwork = NULL; }
	TheNetwork = NetworkInterface::createNetwork();
	TheNetwork->init();
	TheNetwork->setLocalAddress(ms.observer ? 0x0A0000FF : fakeIp(ms.localSlot), 8088);
	TheNetwork->parseUserList(gi);
	P2PEngine::begin(ms.localSlot);
	gi->startGame(0);
	InitGameLogicRandom(gi->getSeed());
	GameMessage *msg = TheMessageStream->appendMessage(GameMessage::MSG_NEW_GAME);
	msg->appendIntegerArgument(GAME_LAN);
	msg->appendIntegerArgument(DIFFICULTY_NORMAL);
	msg->appendIntegerArgument(0);
	msg->appendIntegerArgument(LOGICFRAMES_PER_SECOND);
	s_matchRunning = true;
	s_ending.clear();
	go(GAME);
}

// ---------------------------------------------------------------- Service Record (servicerecord.h)
static Player *slotPlayer(int slot)
{
	if (!ThePlayerList || slot < 0 || slot >= MAX_SLOTS) return NULL;
	AsciiString name;
	name.format("player%d", slot);
	return ThePlayerList->findPlayerWithNameKey(TheNameKeyGenerator->nameToKey(name));
}

/// That player is still in the match (not beaten yet).
static bool slotAlive(int slot)
{
	Player *p = slotPlayer(slot);
	return p && TheVictoryConditions && !TheVictoryConditions->hasSinglePlayerBeenDefeated(p);
}

/// How the match ended for us, signed and sent (once). Leaving before the end: a disconnect.
static void reportResult()
{
	if (s_reported || s_matchSlot < 0 || P2PEngine::observing()) return;
	bool started, ended, victory, neutral, surrendered;
	Game::endInfo(started, ended, victory, neutral, surrendered);
	if (!started) return;
	s_reported = true;
	using namespace ServiceRecord;
	Status st;
	if (!ended) st = ST_DISCONNECT;
	else if (neutral) st = ST_VOID;
	else if (surrendered) st = ST_SURRENDER;
	else if (s_hostGone) {
		// the host left: their team loses; the others win if nobody else is still against them,
		// else the match just stopped
		const int myTeam = s_matchSetup.slots[s_matchSlot].team, hostTeam = s_matchSetup.slots[0].team;
		st = victory ? ST_WIN : ST_LOSS;
		if (victory)
			for (int i = 1; i < MAX_SLOTS; ++i) {
				const Online::SetupSlot &o = s_matchSetup.slots[i];
				if (i == s_matchSlot || o.kind == Online::KIND_OPEN || o.kind == Online::KIND_CLOSED) continue;
				const bool ally = myTeam != 0 && o.team == myTeam, hostSide = hostTeam != 0 && o.team == hostTeam;
				if (!ally && !hostSide && slotAlive(i)) { st = ST_ENDED; break; }
			}
	} else st = victory ? ST_WIN : ST_LOSS;
	Online::reportResult(st, s_leftAlive);
}

/// Every frame during an online match: the host's frame for the observers; players who left;
/// the host leaving; requests to watch; the end.
static void matchFrame()
{
	if (!s_matchRunning) return;
	const bool watching = P2PEngine::observing();
	const bool host = s_matchSlot == 0;
	if (watching) P2PEngine::observeFeed();
	else if (TheGameLogic && TheGameLogic->isInGame()) Online::matchFrame(TheGameLogic->getFrame());
	if (const char *d = getenv("PORT_TEST_DESYNC")) {	// (tests: this computer's game goes out of step at that frame)
		static UnsignedInt done = 0;
		if (TheGameLogic && TheGameLogic->getFrame() == (UnsignedInt)atoi(d) && done != TheGameLogic->getFrame()) { done = TheGameLogic->getFrame(); GameLogicRandomValue(0, 1); }
	}
	// players who left: they lose (the host has the engine destroy their side, on every computer
	// on the same frame); the others are told who
	int slot;
	std::string who;
	while (Online::takeDeparture(slot, who)) {
		if (watching || s_hostGone) continue;
		if (slotAlive(slot) && std::find(s_leftAlive.begin(), s_leftAlive.end(), slot) == s_leftAlive.end()) s_leftAlive.push_back(slot);	// (before their side goes)
		if (host && TheNetwork) TheNetwork->selfDestructPlayer(slot);
		Game::playerLeft(who);
	}
	const std::string problem = Online::matchProblem();
	if (getenv("PORT_ONLINE_TRACE")) {	// (the tests: what the match sees)
		static std::string lastProblem; static bool lastLeft = false;
		if (problem != lastProblem || (bool)P2PEngine::routerLeft() != lastLeft) {
			lastProblem = problem; lastLeft = P2PEngine::routerLeft();
			fprintf(stderr, "[online] match frame %u: problem '%s' router left %d host %d watching %d\n", TheGameLogic ? TheGameLogic->getFrame() : 0u, problem.c_str(), (int)lastLeft, (int)host, (int)watching);
		}
	}
	// the host left: with no host the match can't go on (it passes everyone's orders). Ended
	// here: the host's team loses, every other player wins.
	if (!host && !watching && !s_hostGone && (P2PEngine::routerLeft() || problem == "host left")) {
		if (slotAlive(0) && std::find(s_leftAlive.begin(), s_leftAlive.end(), 0) == s_leftAlive.end()) s_leftAlive.push_back(0);
		s_hostGone = true;
		P2PEngine::end();
		if (TheNetwork) { delete TheNetwork; TheNetwork = NULL; }
		if (TheGameLogic && TheGameLogic->isInGame()) TheGameLogic->setGamePaused(TRUE);
		const int hostTeam = s_matchSetup.slots[0].team, myTeam = s_matchSlot >= 0 && s_matchSlot < MAX_SLOTS ? s_matchSetup.slots[s_matchSlot].team : 0;
		const bool won = hostTeam == 0 || myTeam != hostTeam;
		Game::endNow(won, "The host " + s_matchSetup.slots[0].name + " left the game.");
		s_ending = "The match ended: the host left the game.";
		return;
	}
	// the games went out of step (each computer's CRC of its game differs: a bug): it can't go on,
	// and nobody wins; said, not left frozen
	if (!watching && !s_outOfStep && !s_hostGone && TheNetwork && TheNetwork->sawCRCMismatch()) {
		s_outOfStep = true;
		Game::endNeutral("The players' games went out of step (they differ): the match can't go on.");
		s_ending = "The match ended: the players' games went out of step.";
		return;
	}
	if (!problem.empty() && s_ending.empty() && !s_hostGone) {
		s_ending = "The match ended: " + problem + ".";
		if (watching) tell("Online", s_ending + " Press ESC to stop watching.");
		else Game::note(s_ending, AMBER);
	}
	if (!watching) { bool started, ended, victory, neutral, surrendered; Game::endInfo(started, ended, victory, neutral, surrendered); if (ended) reportResult(); }
	// hosting: requests to watch, at the top of the map (A accepts, D declines); a request to join
	// a match already being played is declined
	if (host && !watching && Term::frame() % 10 == 0) {
		const Online::Snapshot sn = Online::snapshot();
		const Online::Request *shown = NULL;
		for (const Online::Request &r : sn.requests) {
			if (!r.watch) { Online::decline(r.id); continue; }
			if (!shown) shown = &r;
		}
		if (shown) { s_shownRequest = shown->id; Game::setRequest(requestText(*shown)); }
		else { s_shownRequest = -1; Game::setRequest(""); }
	}
	if (host && s_shownRequest >= 0) {
		const int answer = Game::takeRequestAnswer();
		if (answer) {
			if (answer > 0) Online::accept(s_shownRequest); else Online::decline(s_shownRequest);
			s_shownRequest = -1;
			Game::setRequest("");
		}
	}
}

/// The match is over (the game screen was left): the engine's network goes, back to the lobby.
static void matchOver()
{
	if (!s_matchRunning) return;
	reportResult();	// (left before the end: a disconnect; nothing if it never started)
	s_matchRunning = false;
	P2PEngine::end();
	if (TheNetwork) { delete TheNetwork; TheNetwork = NULL; }
	Online::matchEnded();
	s_play.mode = MODE_ONLINE;
}

} // namespace OnlineUI

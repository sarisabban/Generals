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
static bool s_appear = true;
static int s_gameSel = 0;
static enum { TYPE_NONE, TYPE_CHAT, TYPE_CODE } s_typing = TYPE_NONE;
static std::string s_typed;
static bool s_codeWatch = false;
static int s_maxObservers = 2;		// hosting: the observer places (0..4)
static bool s_private = false;
static uint8_t s_lastHash[32];		// joined: the setup's map we checked
static int s_lastHashKey = -2;
static uint32_t s_lastHashSeed = 0;
static int s_lastHashSize = 0, s_lastHashPlayers = 0;
static bool s_matchRunning = false;
static std::string s_ending;		// why the match ended, shown when back on the Play page

// the one-time note before the first GO ONLINE (plan 12): user/online/noted
static bool noteShown()
{
	return Platform::FileExists((Platform::DataRoot() + "/online/noted").c_str());
}
static void setNoteShown()
{
	Platform::CreateDirectory((Platform::DataRoot() + "/online").c_str());
	FILE *f = fopen((Platform::DataRoot() + "/online/noted").c_str(), "w");
	if (f) { fputs("The note about going online was shown.\n", f); fclose(f); }
}

static bool online() { return s_snap.state != Online::OFFLINE; }
static bool inSetup() { return s_snap.state == Online::HOSTING || s_snap.state == Online::JOINED || s_snap.state == Online::STARTING; }
static bool hosting() { return s_snap.amHost && inSetup(); }
static bool joined() { return !s_snap.amHost && inSetup(); }
static int mySlot() { return s_snap.mySlot; }
static bool hasRequests() { return !s_snap.requests.empty(); }
static int lobbyButtonsRow() { return 4; }	// (rows: 0 tabs, 1 name, 2 appear online, 3 the games, 4 the buttons)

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
	if (!noteShown()) {
		tell("Going online",
			"Going online connects to public Nostr relays (servers run by volunteers). Their operators see "
			"your IP address, when you are online, and who you send join requests to, and they can keep "
			"that history. When you connect to a game, a STUN server may see your IP address. Players and "
			"observers you accept see your IP address. Your name and online status are public unless "
			"APPEAR ONLINE is No. Press GO ONLINE again to go online.");
		setNoteShown();
		return;
	}
	if (!Online::goOnline(s_play.name, s_appear)) {
		const std::string why = Online::snapshot().message;
		tell("Online", "Online play could not start" + (why.empty() ? std::string(".") : ": " + why));
		return;
	}
	s_snapVersion = -1;
	s_gameSel = 0;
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
	return {"GO OFFLINE", "HOST GAME", "HOST PRIVATE", "JOIN", "WATCH", "JOIN CODE", "BACK"};
}

static std::vector<Online::GameEntry> listedGames()
{
	std::vector<Online::GameEntry> v;
	for (const Online::GameEntry &g : s_snap.games) v.push_back(g);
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
	else if (name == "JOIN" || name == "WATCH") {
		if (!haveGame) { tell("Online", "Choose a game in the list first (up and down)."); return; }
		const Online::GameEntry &g = games[(size_t)s_gameSel];
		if (!g.compatible) { tell("Online", "That game runs another version of the game. Quit the game to update, then try again."); return; }
		if (name == "JOIN" && g.inMatch) { tell("Online", "That match has already started: you can watch it."); return; }
		Online::join(g.id, name == "WATCH");
	} else if (name == "JOIN CODE") { s_typing = TYPE_CODE; s_typed.clear(); s_codeWatch = false; }
	else if (name == "LEAVE" || name == "CANCEL") { Online::leave(); s_play.row = 0; }
	else if (name == "START") {
		// the random armies are picked here (the main thread knows the armies); the host checks the rest
		Online::Setup resolved = setupFromPlay();
		for (int i = 0; i < MAX_SLOTS; ++i)
			if (resolved.slots[i].army == 0) resolved.slots[i].army = (uint8_t)(1 + (GetTickCount() / 7 + i * 13) % (NUM_ARMIES - 1));
		Online::start(resolved);
	} else if (name == "BACK") { goOffline(); savePlayPrefs(); go(HOME); }
}

// ---------------------------------------------------------------- keys
/// Keys for the online tab; true if handled.
static bool key(int key)
{
	Play &p = s_play;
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
	// the lobby: rows 0 tabs, 1 name, 2 appear online, 3 the games, 4 the buttons
	const std::vector<std::string> bs = buttons();
	const int nb = (int)bs.size();
	const int ngames = (int)listedGames().size();
	if (key == KEY_ESC) { if (online()) { goOffline(); p.row = 0; } else button("BACK"); return true; }
	if (p.row == 3 && (key == KEY_UP || key == KEY_DOWN)) {
		if (key == KEY_UP && s_gameSel <= 0) { p.row = 2; return true; }
		if (key == KEY_DOWN && s_gameSel >= ngames - 1) { p.row = 4; p.button = 0; return true; }
		s_gameSel += key == KEY_UP ? -1 : 1;
		return true;
	}
	if (key == KEY_UP) { p.row = std::max(0, p.row - 1); if (p.row == 3 && !ngames) p.row = 2; return true; }
	if (key == KEY_DOWN) { p.row = std::min(4, p.row + 1); if (p.row == 3 && !ngames) p.row = 4; return true; }
	if (p.row == 0) return false;	// (the tabs: termui)
	if (p.row == 4) {
		if (key == KEY_LEFT || key == KEY_BACKTAB) cycle(p.button, nb, -1);
		else if (key == KEY_RIGHT || key == KEY_TAB) cycle(p.button, nb, 1);
		else if (key == KEY_ENTER || key == ' ') { click(); button(bs[(size_t)std::min(p.button, nb - 1)]); }
		return true;
	}
	if (p.row == 1) {
		if (key == KEY_ENTER) { Online::setName(p.name); savePlayPrefs(); p.row = 4; return true; }
		typeName(key);
		return true;
	}
	if (p.row == 2 && (key == KEY_LEFT || key == KEY_RIGHT || key == KEY_ENTER || key == ' ')) { s_appear = !s_appear; Online::setAppearOnline(s_appear); return true; }
	if (p.row == 3 && key == KEY_ENTER) { p.row = 4; p.button = 3; return true; }	// (Enter on a game: the JOIN button)
	if (p.row == 3 && (key == 'b' || key == 'B') && s_gameSel < ngames) {
		const Online::GameEntry &g = listedGames()[(size_t)s_gameSel];
		FILE *f = fopen((Platform::DataRoot() + "/online/blocked.txt").c_str(), "a");
		if (f) { fprintf(f, "%s %s\n", g.hostKey.c_str(), g.hostName.c_str()); fclose(f); }
		tell("Blocked", g.hostName + " (" + g.hostFingerprint + ") is blocked from the next time you go online.");
		return true;
	}
	return true;
}

// ---------------------------------------------------------------- drawing
static std::string stateText()
{
	switch (s_snap.state) {
		case Online::OFFLINE: return "You are offline. Nothing is sent until you press GO ONLINE.";
		case Online::CONNECTING: return "Connecting to the relays...";
		case Online::FAILED: return s_snap.message;
		default: break;
	}
	char t[160];
	snprintf(t, sizeof(t), "Online · %d of %d relays", s_snap.relaysConnected, s_snap.relaysTotal);
	std::string s = t;
	if (s_snap.clockSkewMinutes) { snprintf(t, sizeof(t), " · your computer's clock is wrong by about %d minutes", std::abs(s_snap.clockSkewMinutes)); s += t; }
	return s;
}

/// The lobby (offline or online, not in a game): rows 1 name, 2 appear online, 3 games.
static void drawLobby(int y, int W0, int H0)
{
	Play &p = s_play;
	const bool fName = p.row == 1, fAppear = p.row == 2;
	if (fName) put(4, y, U'▸', G1, BG);
	text(8, y, "YOUR NAME", DIM, BG);
	field(26, y, 26, p.name + (fName && (Term::frame() / 15) % 2 ? "_" : ""), fName, G2);
	if (online()) text(54, y, s_snap.myFingerprint, DIM, BG, NORMAL, W0 - 58);
	y += 1;
	if (fAppear) put(4, y, U'▸', G1, BG);
	text(8, y, "APPEAR ONLINE", DIM, BG);
	field(26, y, 26, s_appear ? "Yes" : "No", fAppear);
	y += 2;
	text(8, y, stateText(), online() ? TEXT : DIM, BG, NORMAL, W0 - 14);
	if (!s_snap.message.empty() && online() && s_snap.state != Online::FAILED) text(8, y + 1, s_snap.message, DIM, BG, NORMAL, W0 - 14);
	if (!online()) {
		if (!s_ending.empty()) text(8, y + 1, s_ending, AMBER, BG, NORMAL, W0 - 14);
		return;
	}
	y += 3;
	// the games (left) and the players (right)
	const int listH = std::max(3, H0 - 6 - y);
	const int gw = std::max(40, (W0 - 12) * 3 / 5), pwx = 8 + gw + 2, pw = W0 - 6 - pwx;
	text(8, y, "GAMES", p.row == 3 ? G1 : DIM, BG);
	text(pwx, y, "PLAYERS ONLINE", DIM, BG);
	text(pwx + 15, y, std::to_string(s_snap.players.size() + 1), G1, BG);	// (everyone seen online, you included)
	++y;
	const std::vector<Online::GameEntry> games = listedGames();
	if (s_gameSel >= (int)games.size()) s_gameSel = std::max(0, (int)games.size() - 1);
	const int top = std::max(0, s_gameSel - listH + 2);
	if (games.empty()) text(8, y, "No games yet. Host one, or wait for someone to.", DIM, BG);
	for (int k = 0; k < listH - 1 && top + k < (int)games.size(); ++k) {
		const Online::GameEntry &g = games[(size_t)(top + k)];
		const bool sel = top + k == s_gameSel;
		char t[200];
		snprintf(t, sizeof(t), "%-16s %-14s %d/%d %s%s", g.hostName.c_str(), g.mapName.c_str(), g.players, g.maxPlayers,
			g.inMatch ? "in match" : "setting up", g.compatible ? "" : "  other version");
		if (sel && p.row == 3) put(6, y + k, U'▸', G1, BG);
		text(8, y + k, t, !g.compatible ? DIM : sel ? (p.row == 3 ? G1 : TEXT) : TEXT, BG, NORMAL, gw);
	}
	int py = y;
	for (const Online::PlayerEntry &pe : s_snap.players) {
		if (py >= y + listH - 1) break;
		std::string t = pe.name + " " + pe.fingerprint.substr(0, 9) + " · " + pe.status;
		text(pwx, py++, t, pe.newKey ? AMBER : TEXT, BG, NORMAL, pw);
		if (pe.newKey) text(pwx + std::min(pw - 8, utf8Length(t) + 1), py - 1, "NEW KEY", AMBER, BG);
	}
	if (s_snap.players.empty()) text(pwx, py, "Nobody else yet.", DIM, BG, NORMAL, pw);
	if (p.row == 3 && s_gameSel < (int)games.size()) {
		const Online::GameEntry &g = games[(size_t)s_gameSel];
		text(8, H0 - 6, "Host " + g.hostName + " · " + g.hostFingerprint + (g.observers ? " · watching " + std::to_string(g.observers) : ""), DIM, BG, NORMAL, W0 - 14);
	}
}

/// Hosting or joined: above the buttons, the join code, the requests, the chat.
static void drawSetupExtras(int W0, int H0)
{
	int y = H0 - 6;
	if (hosting() && s_snap.privateGame && !s_snap.joinCode.empty()) {
		text(8, 2, "JOIN CODE " + s_snap.joinCode, G1, BG, NORMAL, W0 - 12);
	}
	if (hosting() && !s_snap.requests.empty()) {
		const Online::Request &r = s_snap.requests[0];
		std::string t = r.name + " " + r.fingerprint + (r.known ? " (KNOWN)" : r.newKey ? " (NEW KEY)" : "") +
			(r.watch ? " wants to watch" : " wants to join") + ":  A accept  D decline";
		if (s_snap.requests.size() > 1) t += "  (+" + std::to_string(s_snap.requests.size() - 1) + ")";
		text(8, y, t, r.newKey ? AMBER : G1, BG, NORMAL, W0 - 12);
		--y;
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
		P2PEngine::beginObserve();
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

/// Every frame during an online match: the host's frame for the observers; the end.
static void matchFrame()
{
	if (!s_matchRunning) return;
	if (P2PEngine::observing()) P2PEngine::observeFeed();
	else if (TheGameLogic && TheGameLogic->isInGame()) Online::matchFrame(TheGameLogic->getFrame());
	const std::string problem = Online::matchProblem();
	if (!problem.empty() && s_ending.empty()) {
		s_ending = "The match ended: " + problem + ".";
		if (P2PEngine::observing()) tell("Online", s_ending + " Press ESC to stop watching.");
		else Game::note(s_ending, AMBER);
	}
}

/// The match is over (the game screen was left): the engine's network goes, back to the lobby.
static void matchOver()
{
	if (!s_matchRunning) return;
	s_matchRunning = false;
	P2PEngine::end();
	if (TheNetwork) { delete TheNetwork; TheNetwork = NULL; }
	Online::matchEnded();
	s_play.mode = MODE_ONLINE;
}

} // namespace OnlineUI

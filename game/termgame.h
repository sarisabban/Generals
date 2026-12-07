// termgame.h: the game itself, as you play it (included by termui.cpp only: it shares the
// menus' drawing helpers and palette).
//
// Laid out like the original: the map uses the whole width, the control bar is at the bottom
// (radar on the left, the selection and its command grid in the middle, money, power and rank
// on the right). Played with the keyboard: a cursor on the map, Space selects, Enter gives
// the natural order at the cursor, letters are the command grid.
//
// Orders go to the engine as the same messages the original's mouse interface sends
// (TheMessageStream); the engine's logic, AI and rules play the game.

// (the engine headers it needs are included at the top of termui.cpp)

namespace Game {

// the control bar: tall (names in full, prices) on tall enough screens
static bool g_replayView = false;	// drawing a replay's map (the whole screen, nothing hidden, no cursor)
static int barRows() { return g_replayView ? 0 : 9; }
static bool tallBar() { return false; }
static int cellLines() { return 1; }	// lines of a grid cell
static const char GRID_KEYS[] = "qwertasdfgzxcvb";	// the command grid, 3 rows of 5, as on the keyboard
static void key(int k);	// (the keys: below)

enum Mode { MODE_NONE, MODE_PLACE, MODE_TARGET, MODE_BOX, MODE_POWER };

static struct State {
	bool active = false, started = false, ended = false, leaving = false;
	unsigned startFrame = 0;
	// the view
	Real cx = 0, cy = 0, upc = 6;	// world point in the middle of the map area, world units per column
	Real curX = 0, curY = 0;			// the cursor (world)
	std::vector<uint8_t> terrain;
	int gridW = 0, gridH = 0, border = 0;
	Region3D extent;
	// selection and commands
	std::vector<ObjectID> sel;
	std::vector<ObjectID> groups[10];
	bool assigning = false;		// '=' pressed: the next digit saves a group
	Mode mode = MODE_NONE;
	const CommandButton *pending = NULL;	// the command waiting for a place on the map
	Real boxX = 0, boxY = 0;
	bool menu = false;			// the Esc menu
	int menuSel = 0;
	// messages at the top of the map
	struct Note { std::string text; unsigned until; uint8_t color; };
	std::vector<Note> notes;
	// for "unit ready" and "under attack"
	std::map<ObjectID, Real> health;
	std::map<ObjectID, int> queues;
	unsigned lastAttackNote = 0;
	unsigned lastAttack = 0;		// (frame) the alert light
	std::map<ObjectID, std::string> training;	// what each factory is making (for "... is ready")
	std::set<ObjectID> building;	// buildings of ours still being built
	std::map<int, bool> powerReady;	// the general's powers: ready last time we looked
	unsigned spacePress = 0; int spaceCount = 0;	// Space pressed once, twice, three times
	unsigned symPress = 0; int symCount = 0; int symKey = 0;	// a unit type's symbol, the same
	std::map<std::string, char32_t> symbols;	// each kind of unit of yours seen so far: its mark (fixedSymbol)
	std::map<std::string, char32_t> others;	// other players' kinds of unit: their mark on the map
	std::vector<ObjectID> visited;	// Tab: the units of this kind already gone through
	Real attackX = 0, attackY = 0;	// where (N goes there)
	unsigned lastSpace = 0;		// a second Space soon after: everything in view
	bool powers = false;		// the general's powers panel (*)
	const SpecialPowerTemplate *pendingPower = NULL;
	ObjectID powerFrom = INVALID_ID;	// a building's power being aimed (else the general's)
	int listPage = 0;			// the list of buildings (nothing selected): which 15
	int cmdPage = 0;			// the commands of the selection: the first 15, or the rest (16-18: [ ])
	int powerPage = 0;			// the powers panel: page 1 or 2 ([ ])
	ObjectID steerFrom = INVALID_ID;	// a beam or gunship being steered (arrows): its source
	SpecialPowerType steerType = SPECIAL_INVALID;
	unsigned steerUntil = 0;			// (game frame)
	Real steerX = 0, steerY = 0;		// the place last sent
	int powerFocus = -1;		// the powers panel: the power chosen (its letter), Enter takes or uses it
	Real placeAngle = 0;		// a building being placed: its turn (R turns it a quarter)
	std::map<ObjectID, int> supplyMax;	// each supply pile: the most boxes seen in it (how full it is now)
	// the end
	bool victory = false;
	unsigned endFrame = 0;
	int endChoice = 0;			// 0 save the replay, 1 continue
	bool naming = false;		// typing the replay's name
	std::string replayName, saveAs;
	// online
	std::string endWhy;				// why it ended (who left), under VICTORY / DEFEAT
	bool neutral = false;			// ended with no winner (the games went out of step): MATCH ENDED
	bool surrendered = false;		// Surrender was chosen (Service Record: a surrender, not a loss)
	std::vector<std::string> left;	// the players who left the match (they lost)
	std::string request;			// hosting: a request to watch, shown at the top until answered
	int requestAnswer = 0;			// A: 1 (accept), D: -1 (decline); taken by termonline.h
} g;

static bool powerRefused(const Object *src, const SpecialPowerTemplate *sp, const Coord3D &pos, const Object *target, UnsignedInt options);
enum { PSEUDO_WAYPOINT = 1, PSEUDO_FIREHERE = 2 };
static int g_pseudo = 0;	// a unit command waiting for a place

static Player *me() { return ThePlayerList ? ThePlayerList->getLocalPlayer() : NULL; }

// the game's only sounds: under attack, a building done, a unit ready (content_soundeffects.ini)
static void alertSound(const char *name)
{
	if (!TheAudio) return;
	AudioEventRTS e((AsciiString(name)));
	const AudioHandle h = TheAudio->addAudioEvent(&e);
	if (getenv("PORT_TRACE_AUDIO")) fprintf(stderr, "[audio] %s -> %d\n", name, (int)h);	// (tests)
}

static void note(const std::string &text, uint8_t color = TEXT)
{
	g.notes.push_back({text, Term::frame() + 30 * 5, color});
	if (getenv("PORT_TRACE_NOTES")) fprintf(stderr, "[note] %s\n", text.c_str());	// (tests)
	if (g.notes.size() > 3) g.notes.erase(g.notes.begin());
}

static std::string upgradeName(const UpgradeTemplate *u)
{
	if (!u) return "?";
	const std::string s = fetch(u->getDisplayNameLabel().str(), "");
	return s.empty() ? std::string(u->getUpgradeName().str()) : s;
}

static std::string objName(const ThingTemplate *t)
{
	if (!t) return "?";
	std::string s = toUtf8(t->getDisplayName());
	if (s.empty()) s = t->getName().str();
	if (t->isKindOf(KINDOF_COMMANDCENTER)) for (char &c : s) c = (char)toupper((unsigned char)c);	// the headquarters stand out
	if (t->isKindOf(KINDOF_FS_FAKE)) s += " (fake)";	// (a decoy: the enemy sees the real name)
	return s;
}

// ------------------------------------------------------------------------------------------------
// the view
// ------------------------------------------------------------------------------------------------
static int mapRows() { return std::max(3, height() - 1 - barRows() - 1); }	// rows 1..mapRows()
// the lists of your buildings (left) and units (right) beside the map, on wide enough screens
static const int LIST_W = 24;
static bool sideLists() { return width() >= 100; }
static int mapL() { return 0; }				// the map's columns: mapL() .. mapR()-1 (the lists are drawn over it)
static int mapR() { return width(); }

static void buildGameTerrain();

static void toScreen(Real wx, Real wy, int &sx, int &sy)
{
	const int cols = mapR() - mapL(), rows = mapRows();
	sx = mapL() + (int)floorf((wx - g.cx) / g.upc + cols / 2.0f);
	sy = 1 + (int)floorf((g.cy - wy) / (g.upc * 2) + rows / 2.0f);
}
static void toWorld(int sx, int sy, Real &wx, Real &wy)
{
	const int cols = mapR() - mapL(), rows = mapRows();
	wx = g.cx + (sx - mapL() - cols / 2.0f + 0.5f) * g.upc;
	wy = g.cy - (sy - 1 - rows / 2.0f + 0.5f) * g.upc * 2;
}

static void clampCursor()
{
	g.curX = std::max(g.extent.lo.x + 1, std::min(g.extent.hi.x - 1, g.curX));
	g.curY = std::max(g.extent.lo.y + 1, std::min(g.extent.hi.y - 1, g.curY));
	// the camera follows the cursor near the edges
	int sx, sy;
	toScreen(g.curX, g.curY, sx, sy);
	sx -= mapL();
	const int cols = mapR() - mapL(), rows = mapRows(), mx = std::max(2, cols / 8), my = std::max(1, rows / 6);
	if (sx < mx) g.cx -= (mx - sx) * g.upc;
	if (sx > cols - 1 - mx) g.cx += (sx - (cols - 1 - mx)) * g.upc;
	if (sy < 1 + my) g.cy += (1 + my - sy) * g.upc * 2;
	if (sy > rows - my) g.cy -= (sy - (rows - my)) * g.upc * 2;
}

static void centerOn(Real x, Real y) { g.cx = g.curX = x; g.cy = g.curY = y; clampCursor(); }

// can the local player see this point / this object?
static CellShroudStatus shroudAt(Real wx, Real wy)
{
	Player *p = me();
	if (!p || !ThePartitionManager) return CELLSHROUD_CLEAR;
	Coord3D c; c.x = wx; c.y = wy; c.z = 0;
	return ThePartitionManager->getShroudStatusForPlayer(p->getPlayerIndex(), &c);
}
static bool isMine(const Object *o) { return o && o->getControllingPlayer() == me(); }
static bool isEnemy(const Object *o)
{
	Player *p = me();
	return o && p && o->getTeam() && p->getRelationship(o->getTeam()) == ENEMIES;
}
static bool visible(const Object *o)
{
	if (isMine(o)) return true;
	const Coord3D *pos = o->getPosition();
	const CellShroudStatus s = shroudAt(pos->x, pos->y);
	if (s == CELLSHROUD_SHROUDED) return false;
	if (s == CELLSHROUD_FOGGED && !o->isKindOf(KINDOF_STRUCTURE)) return false;
	if (o->getStatusBits().test(OBJECT_STATUS_STEALTHED) && !o->getStatusBits().test(OBJECT_STATUS_DETECTED) && isEnemy(o)) return false;
	return true;
}

// ------------------------------------------------------------------------------------------------
// selection
// ------------------------------------------------------------------------------------------------
static std::vector<Object *> selected()
{
	std::vector<Object *> out;
	std::vector<ObjectID> keep;
	for (ObjectID id : g.sel) {
		Object *o = TheGameLogic->findObjectByID(id);
		if (o && !o->isEffectivelyDead() && isMine(o) && !(o->getContainedBy() && !o->getContainedBy()->isKindOf(KINDOF_PARACHUTE))) { out.push_back(o); keep.push_back(id); }	// (one gone inside: no longer selected)
	}
	g.sel = keep;
	return out;
}

// the engine's selection follows ours: sent before every order
static void sendSelection(const std::vector<Object *> &objs)
{
	if (objs.empty() && getenv("PORT_TRACE_SEL")) fprintf(stderr, "[sel] 0\n");	// (tests)
	if (objs.empty()) { TheMessageStream->appendMessage(GameMessage::MSG_DESTROY_SELECTED_GROUP); return; }
	if (getenv("PORT_TRACE_SEL")) { fprintf(stderr, "[sel] %d:", (int)objs.size()); for (Object *o : objs) fprintf(stderr, " %s", o->getTemplate()->getName().str()); fprintf(stderr, "\n"); }	// (tests)
	// at most 100 units a message (online play's limit, ONLINEPLAN 8.3): a new group, then additions
	for (size_t at = 0; at < objs.size(); at += 100) {
		GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_CREATE_SELECTED_GROUP_NO_SOUND);
		m->appendBooleanArgument(at == 0 ? TRUE : FALSE);
		for (size_t k = at; k < objs.size() && k < at + 100; ++k) m->appendObjectIDArgument(objs[k]->getID());
	}
}

// troops inside a building (or a vehicle) are not picked on their own: the building is, and Evacuate lets them out
static bool inside(const Object *o) { return o->getContainedBy() != NULL && !o->getContainedBy()->isKindOf(KINDOF_PARACHUTE); }

static void select(const std::vector<Object *> &all)
{
	std::vector<Object *> objs;
	for (Object *o : all) if (!inside(o)) objs.push_back(o);
	g.cmdPage = 0;
	g.sel.clear();
	for (Object *o : objs) g.sel.push_back(o->getID());
	sendSelection(objs);
	if (!objs.empty()) click();
	g.mode = MODE_NONE;
	g.pending = NULL;
}

// the object at the cursor (the nearest within reach), own ones first
static Object *objectAt(Real wx, Real wy, bool onlyMine = false)
{
	Object *best = NULL;
	Real bestD = 1e30f;
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
		if (o->isEffectivelyDead() || o->isKindOf(KINDOF_PROJECTILE) || !visible(o)) continue;
		if (o->getContainedBy() && !o->getContainedBy()->isKindOf(KINDOF_PARACHUTE)) continue;	// (inside: its building is what is there)
		if (onlyMine && !isMine(o)) continue;
		if (!o->isSelectable() && !o->isKindOf(KINDOF_SUPPLY_SOURCE) && !isEnemy(o)) continue;
		const Coord3D *p = o->getPosition();
		const Real dx = p->x - wx, dy = p->y - wy, d = sqrtf(dx * dx + dy * dy);
		const Real reach = std::max(o->getGeometryInfo().getBoundingCircleRadius(), g.upc * 1.5f);
		if (d > reach) continue;
		const Real score = d - (isMine(o) ? 5 : 0);
		if (score < bestD) { bestD = score; best = o; }
	}
	return best;
}

static std::string armyName(const Player *pl);
static Real healthOf(const Object *o);
static std::string armyName(const Player *pl)
{
	const AsciiString side = pl ? pl->getSide() : AsciiString::TheEmptyString;
	for (const Army &a : ARMIES) if (a.side && *a.side && side == a.side) return a.name;
	return side.str();
}
// what something is: its name, whose, its health ("Battle Tank: Blue (East), enemy, health 80%")
static std::string describe(const Object *o)
{
	std::string s = objName(o->getTemplate());
	Player *pl = o->getControllingPlayer();
	if (o->isKindOf(KINDOF_SUPPLY_SOURCE) && !o->isKindOf(KINDOF_STRUCTURE)) return s + ": supplies (a gatherer brings them to your supply building).";
	if (!pl || pl == ThePlayerList->getNeutralPlayer() || (!isMine(o) && !isEnemy(o))) s += ": nobody's";
	else s += ": " + toUtf8(pl->getPlayerDisplayName()) + " (" + armyName(pl) + ")" + (isEnemy(o) ? ", enemy" : isMine(o) ? ", yours" : ", ally");
	if (o->getBodyModule() && !o->isKindOf(KINDOF_CRATE)) s += ", health " + std::to_string((int)(healthOf(o) * 100 + 0.5f)) + "%";
	if (const ContainModuleInterface *c = o->getContain()) if (c->getContainMax() > 0) s += ", " + std::to_string(c->getContainCount()) + " of " + std::to_string(c->getContainMax()) + " inside";
	return s + ".";
}

static void selectAtCursor()
{
	Object *o = objectAt(g.curX, g.curY, true);
	if (o) select({o});
	else if (Object *other = objectAt(g.curX, g.curY)) note(describe(other), isEnemy(other) ? (uint8_t)203 : TEXT);
	else {	// not something to select: still say what it is (villagers, trees, the train, a bridge, crates...)
		Object *best = NULL;
		Real bestD = 1e30f;
		for (Object *x = TheGameLogic->getFirstObject(); x; x = x->getNextObject()) {
			if (x->isEffectivelyDead() || x->isKindOf(KINDOF_PROJECTILE) || !visible(x) || x->getContainedBy()) continue;
			const std::string n = x->getTemplate()->getName().str();
			if (n == "MapEvents" || n == "NeutronBurst" || n == "StrikeRound") continue;	// (not on the map: nothing to see)
			const Real dx = x->getPosition()->x - g.curX, dy = x->getPosition()->y - g.curY, d = sqrtf(dx * dx + dy * dy);
			if (d > std::max(x->getGeometryInfo().getBoundingCircleRadius(), g.upc * 1.5f)) continue;
			if (d < bestD) { bestD = d; best = x; }
		}
		if (best) note(describe(best), TEXT);
	}
}

static void selectBox()
{
	const Real x0 = std::min(g.boxX, g.curX), x1 = std::max(g.boxX, g.curX), y0 = std::min(g.boxY, g.curY), y1 = std::max(g.boxY, g.curY);
	std::vector<Object *> objs;
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
		if (!isMine(o) || o->isEffectivelyDead() || !o->isMassSelectable()) continue;
		const Coord3D *p = o->getPosition();
		if (p->x >= x0 && p->x <= x1 && p->y >= y0 && p->y <= y1) objs.push_back(o);
	}
	g.mode = MODE_NONE;
	if (objs.empty()) { note("No units of yours there.", DIM); return; }
	select(objs);
}

static void selectSameType()
{
	std::vector<Object *> cur = selected();
	if (cur.empty()) return;
	const ThingTemplate *t = cur[0]->getTemplate();
	std::vector<Object *> objs;
	const int L = mapL(), R = mapR(), rows = mapRows();
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
		if (!isMine(o) || o->isEffectivelyDead() || !o->getTemplate()->isEquivalentTo(t)) continue;
		int sx, sy;
		toScreen(o->getPosition()->x, o->getPosition()->y, sx, sy);
		if (sx >= L && sx < R && sy >= 1 && sy <= rows) objs.push_back(o);
	}
	if (!objs.empty() && (objs.size() == 1 || objs[0]->isMassSelectable())) select(objs);
}

// Tab: the next own unit or building (the camera goes there)
static void cycleOwn(int d)
{
	std::vector<Object *> mine;
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject())
		if (isMine(o) && !o->isEffectivelyDead() && o->isSelectable()) mine.push_back(o);
	if (mine.empty()) return;
	std::sort(mine.begin(), mine.end(), [](Object *a, Object *b) { return a->getID() < b->getID(); });
	int i = -1;
	if (!g.sel.empty()) for (size_t k = 0; k < mine.size(); ++k) if (mine[k]->getID() == g.sel[0]) i = (int)k;
	i = ((i + d) % (int)mine.size() + (int)mine.size()) % (int)mine.size();
	select({mine[i]});
	centerOn(mine[i]->getPosition()->x, mine[i]->getPosition()->y);
}

// ------------------------------------------------------------------------------------------------
// orders
// ------------------------------------------------------------------------------------------------
static Coord3D cursorPos()
{
	Coord3D c;
	c.x = g.curX; c.y = g.curY;
	c.z = TheTerrainLogic ? TheTerrainLogic->getGroundHeight(c.x, c.y) : 0;
	return c;
}

static Object *firstOf(const std::vector<Object *> &objs, KindOfType k)
{
	for (Object *o : objs) if (o->isKindOf(k)) return o;
	return NULL;
}

// a kind of building units come out of (a factory: barracks, war factory, airfield...)
static bool templateExits(const ThingTemplate *t)
{
	if (!t) return false;
	const ModuleInfo &mi = t->getBehaviorModuleInfo();
	for (Int i = 0; i < mi.getCount(); ++i) if (strstr(mi.getNthName(i).str(), "ProductionExitUpdate")) return true;	// (Default..., Queue..., SupplyCenter...)
	return false;
}

static bool hasModule(const Object *o, const char *name)
{
	const NameKeyType k = NAMEKEY(name);
	for (BehaviorModule **m = o->getBehaviorModules(); m && *m; ++m) if ((*m)->getModuleNameKey() == k) return true;
	return false;
}

// can a rally point be set there? The game refuses (silently) a place nobody could walk to from the building
static bool rallyReachable(const Object *b, const Coord3D &pos)
{
	if (!TheAI || !TheLocomotorStore) return true;
	LocomotorSet ls;
	ls.addLocomotor(TheLocomotorStore->findLocomotorTemplate(NAMEKEY("BasicHumanLocomotor")));
	return TheAI->pathfinder()->clientSafeQuickDoesPathExist(ls, b->getPosition(), &pos);
}

// Enter: what a right click would do at the cursor
static void smartOrder()
{
	std::vector<Object *> objs = selected();
	if (objs.empty()) { selectAtCursor(); return; }
	Object *target = objectAt(g.curX, g.curY);
	const Coord3D pos = cursorPos();
	Object *lead = objs[0];
	// a building of ours: its rally point
	if (objs.size() == 1 && lead->isKindOf(KINDOF_STRUCTURE)) {
		if (lead->getProductionUpdateInterface() || lead->isKindOf(KINDOF_FS_FACTORY)) {
			if (!rallyReachable(lead, pos)) { note("No way to get there from it: choose an open place.", AMBER); return; }
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_SET_RALLY_POINT);
			m->appendObjectIDArgument(lead->getID());
			m->appendLocationArgument(pos);
			note("Rally point set.", G2);
		}
		return;
	}
	sendSelection(objs);
	if (target && target != lead) {
		// a car bomber turns a vehicle (a car, or one of yours) into a car bomb
		if (target->isKindOf(KINDOF_VEHICLE) && !target->isKindOf(KINDOF_AIRCRAFT) && !isEnemy(target)) {
			WeaponSetFlags cb; cb.set(WEAPONSET_CARBOMB);
			const WeaponTemplateSet *set = target->getTemplate()->findWeaponTemplateSet(cb);
			std::vector<Object *> bombers;
			if (set && set->testWeaponSetFlag(WEAPONSET_CARBOMB) && !target->getStatusBits().test(OBJECT_STATUS_IS_CARBOMB))
				for (Object *o : objs) if (hasModule(o, "ConvertToCarBombCrateCollide")) bombers.push_back(o);
			if (!bombers.empty()) {
				sendSelection(bombers);
				GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_ENTER);
				m->appendObjectIDArgument(INVALID_ID);
				m->appendObjectIDArgument(target->getID());
				note("Making a car bomb of " + describe(target), G2);
				return;
			}
		}
		// a hijacker takes an enemy vehicle
		if (isEnemy(target) && target->isKindOf(KINDOF_VEHICLE) && !target->isKindOf(KINDOF_AIRCRAFT)) {
			std::vector<Object *> hijackers;
			for (Object *o : objs) if (hasModule(o, "ConvertToHijackedVehicleCrateCollide")) hijackers.push_back(o);
			if (!hijackers.empty()) {
				sendSelection(hijackers);
				GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_ENTER);
				m->appendObjectIDArgument(INVALID_ID);
				m->appendObjectIDArgument(target->getID());
				note("Hijacking " + describe(target), G2);
				return;
			}
		}
		if (!isMine(target) && (target->getTemplate()->getName() == "ConvoyTruck" || target->getTemplate()->getName() == "TrainCar" || target->getTemplate()->getName() == "Locomotive") && firstOf(objs, KINDOF_CAN_ATTACK) && !firstOf(objs, KINDOF_INFANTRY)) {	// the convoy, the train: vehicles attack it (infantry get on the train)
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_FORCE_ATTACK_OBJECT);
			m->appendObjectIDArgument(target->getID());
			note("Attacking the " + objName(target->getTemplate()) + ".", 203);
			return;
		}
		if (!isMine(target) && target->getTemplate()->getName() == "CivilianBridge" && firstOf(objs, KINDOF_CAN_ATTACK)) {	// a bridge: knock it down
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_FORCE_ATTACK_OBJECT);
			m->appendObjectIDArgument(target->getID());
			note("Attacking the bridge.", 203);
			return;
		}
		if (isEnemy(target) && !target->isKindOf(KINDOF_UNATTACKABLE)) {
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_ATTACK_OBJECT);
			m->appendObjectIDArgument(target->getID());
			note("Attacking " + describe(target), 203);
			return;
		}
		Object *harvester = firstOf(objs, KINDOF_HARVESTER);
		if (harvester && (target->isKindOf(KINDOF_SUPPLY_SOURCE) || (isMine(target) && target->isKindOf(KINDOF_FS_SUPPLY_CENTER)))) {
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DOCK);
			m->appendObjectIDArgument(target->getID());
			note("Gathering supplies.", G2);
			return;
		}
		Object *dozer = firstOf(objs, KINDOF_DOZER);
		if (dozer && isMine(target) && target->isKindOf(KINDOF_STRUCTURE)) {
			if (target->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION)) {
				GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_RESUME_CONSTRUCTION);
				m->appendObjectIDArgument(target->getID());
				note("Building.", G2);
				return;
			}
			BodyModuleInterface *b = target->getBodyModule();
			if (b && b->getHealth() < b->getMaxHealth()) {
				GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_REPAIR);
				m->appendObjectIDArgument(target->getID());
				note("Repairing.", G2);
				return;
			}
		}
		// a pilot gets into a vehicle of ours (it gains the pilot's rank)
		if (isMine(target) && target->isKindOf(KINDOF_VEHICLE) && !target->isKindOf(KINDOF_AIRCRAFT)) {
			std::vector<Object *> pilots;
			for (Object *o : objs) if (hasModule(o, "VeterancyCrateCollide")) pilots.push_back(o);
			if (!pilots.empty()) {
				sendSelection(pilots);
				GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_ENTER);
				m->appendObjectIDArgument(INVALID_ID);
				m->appendObjectIDArgument(target->getID());
				note("The pilot gets into the " + objName(target->getTemplate()) + " (it gains his rank).", G2);
				return;
			}
		}
		const bool neutral = target->getControllingPlayer() == ThePlayerList->getNeutralPlayer() || (!isMine(target) && !isEnemy(target));
		if ((isMine(target) || neutral) && target->getContain() && !lead->isKindOf(KINDOF_STRUCTURE) && !target->isKindOf(KINDOF_SUPPLY_SOURCE)) {
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_ENTER);
			m->appendObjectIDArgument(INVALID_ID);
			m->appendObjectIDArgument(target->getID());
			note("Entering.", G2);
			return;
		}
	}
	GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_MOVETO);
	m->appendLocationArgument(pos);
}

// the command set of the selection (the first selected object's)
static const CommandSet *commandSet(Object *&owner)
{
	std::vector<Object *> objs = selected();
	owner = objs.empty() ? NULL : objs[0];
	if (!owner || !TheControlBar) return NULL;
	if (owner->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION)) return NULL;
	return TheControlBar->findCommandSet(owner->getCommandSetString());
}

static std::string buttonLabel(const CommandButton *b)
{
	std::string s = fetch(b->getTextLabel().str(), "");
	if (s.empty() && b->getThingTemplate()) s = objName(b->getThingTemplate());
	if (s.empty()) s = b->getName().str();
	return s;
}

// can the command be given now? (false: shown dim)
struct Power { const SpecialPowerTemplate *sp = NULL; ScienceType science = SCIENCE_INVALID; int rank = 1; std::string name, desc; bool empty = false; };

static std::vector<Power> powersOf(Player *p)
{
	std::vector<Power> out;
	if (!p || !p->getPlayerTemplate() || !TheSpecialPowerStore || !TheScienceStore) return out;
	const AsciiString side = p->getPlayerTemplate()->getSide();
	const char *army = side == "West" ? "West" : side == "East" ? "East" : side == "Resistance" ? "Resistance" : NULL;
	if (!army) return out;
	// the army's powers in order (content_strings.txt POWERLIST:<army>): five each at ranks 1, 3 and 5
	AsciiString n;
	n.format("POWERLIST:%s", army);
	std::string list = fetch(n.str(), "");
	size_t at = 0;
	for (int i = 0; at < list.size() && i < 30; ++i) {	// (two pages of 15)
		size_t comma = list.find(',', at);
		if (comma == std::string::npos) comma = list.size();
		const std::string key = list.substr(at, comma - at);
		at = comma + 1;
		Power pw;
		if (key == "-") { pw.empty = true; pw.rank = (i % 15) < 5 ? 1 : (i % 15) < 10 ? 3 : 5; out.push_back(pw); continue; }	// (an empty place)
		n.format("SuperPower_%sP%d", army, i + 1);
		pw.sp = TheSpecialPowerStore->findSpecialPowerTemplate(n);
		if (pw.sp && pw.sp->getSpecialPowerType() == SPECIAL_CASH_BOUNTY) pw.sp = NULL;	// (always on once taken)
		n.format("SCIENCE_%s%s", army, key.c_str());
		pw.science = TheScienceStore->getScienceFromInternalName(n);
		pw.rank = (i % 15) < 5 ? 1 : (i % 15) < 10 ? 3 : 5;
		n.format("SCIENCE:%sP%d", army, i + 1);
		pw.name = fetch(n.str(), key.c_str());
		n.concat("Desc");
		pw.desc = fetch(n.str(), "");
		out.push_back(pw);
	}
	return out;
}

// the command center that uses a power, and how ready it is (0..1; < 0: none)
static Object *powerSource(const Power &pw, Real &ready)
{
	ready = -1;
	if (!pw.sp) return NULL;
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
		if (!isMine(o) || o->isEffectivelyDead() || o->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION)) continue;
		SpecialPowerModuleInterface *m = o->getSpecialPowerModule(pw.sp);
		if (!m) continue;
		ready = m->getPercentReady();
		return o;
	}
	return NULL;
}

// what is missing to build or train this: buildings, a general's power, money
static std::string needsText(const ThingTemplate *t, Object *owner, bool brief)
{
	Player *p = me();
	if (!t || !p) return "";
	std::string out;
	for (Int i = 0; i < t->getPrereqCount(); ++i) {
		const ProductionPrerequisite *pre = t->getNthPrereq(i);
		if (pre->isSatisfied(p)) continue;
		std::string units = toUtf8(pre->getRequiresList(p));
		if (!units.empty()) out += (out.empty() ? "" : " and ") + std::string(brief ? "" : "a ") + units;
		for (ScienceType sc : pre->getSciencePrereqs()) {
			if (p->hasScience(sc)) continue;
			for (const Power &pw : powersOf(p))
				if (pw.science == sc) out += (out.empty() ? "" : " and ") + std::string(brief ? "power " : "the general's power ") + pw.name +
					(brief ? "" : " (rank " + std::to_string(pw.rank) + ", taken with *)");
		}
	}
	if (!out.empty()) return (brief ? "needs " : objName(t) + " needs ") + out + (brief ? "" : ".");
	const Int cost = t->calcCostToBuild(p);
	if (p->getMoney()->countMoney() < (UnsignedInt)cost)
		return brief ? "needs $" + std::to_string(cost) : objName(t) + " costs $" + std::to_string(cost) + "; you have $" + std::to_string(p->getMoney()->countMoney()) + ".";
	return "";
}

// an upgrade's state for this building (or for the player): 2 done, 1 being researched, 0 not yet
static int upgradeState(const UpgradeTemplate *u, Object *owner)
{
	Player *p = me();
	if (!u || !p) return 0;
	if (u->getUpgradeType() == UPGRADE_TYPE_OBJECT) {	// a building's own (Concrete Walls...): on that building only
		if (!owner) return 0;
		if (owner->hasUpgrade(u)) return 2;
		ProductionUpdateInterface *pu = owner->getProductionUpdateInterface();
		return pu && pu->isUpgradeInQueue(u) ? 1 : 0;
	}
	return p->hasUpgradeComplete(u) ? 2 : p->hasUpgradeInProduction(u) ? 1 : 0;
}

static bool available(const CommandButton *b, Object *owner, std::string *why = NULL)
{
	Player *p = me();
	if (!b || !owner || !p) return false;
	switch (b->getCommandType()) {
		case GUI_COMMAND_UNIT_BUILD:
		case GUI_COMMAND_DOZER_CONSTRUCT: {
			const ThingTemplate *t = b->getThingTemplate();
			if (!t) return false;
			if (b->getCommandType() == GUI_COMMAND_UNIT_BUILD) {
				const CanMakeType c = TheBuildAssistant->canMakeUnit(owner, t);
				if (c == CANMAKE_OK) return true;
				if (why) *why = (c == CANMAKE_NO_MONEY || c == CANMAKE_NO_PREREQ) ? needsText(t, owner, false) :
					c == CANMAKE_QUEUE_FULL ? "The queue is full (9 at most)." : c == CANMAKE_MAXED_OUT_FOR_PLAYER ? "You have as many as are allowed." : "Not now.";
				return false;
			}
			if (!p->canBuild(t)) { if (why) *why = needsText(t, owner, false); if (why && why->empty()) *why = "You have as many as are allowed."; return false; }
			if (p->getMoney()->countMoney() < (UnsignedInt)t->calcCostToBuild(p)) { if (why) *why = needsText(t, owner, false); return false; }
			return true;
		}
		case GUI_COMMAND_PLAYER_UPGRADE:
		case GUI_COMMAND_OBJECT_UPGRADE: {
			const UpgradeTemplate *u = b->getUpgradeTemplate();
			if (!u) return false;
			const int st = upgradeState(u, owner);
			if (st == 2) { if (why) *why = upgradeName(u) + " is done: it works by itself, nothing to use."; return false; }
			if (st == 0 && u->getUpgradeType() == UPGRADE_TYPE_OBJECT) {	// add-ons: one at a time
				static const char *const GROUPS[][3] = {{"Upgrade_WestBattleDrone", "Upgrade_WestScoutDrone", ""}, {"Upgrade_EastGatlingAddon", "Upgrade_EastBunkerAddon", "Upgrade_EastSpeakerAddon"},
					{"Upgrade_EastHelixGatlingAddon", "Upgrade_EastHelixBunkerAddon", "Upgrade_EastHelixSpeakerAddon"}};
				const std::string me(u->getUpgradeName().str());
				for (auto &grp : GROUPS) {
					bool in = false;
					for (const char *n : grp) if (me == n) in = true;
					if (!in) continue;
					for (const char *n : grp) {
						if (!*n || me == n) continue;
						const UpgradeTemplate *o = TheUpgradeCenter->findUpgrade(n);
						if (o && upgradeState(o, owner)) { if (why) *why = "It has the " + upgradeName(o) + " (one at a time)."; return false; }
					}
				}
				// any other choice that rules it out (the game would not research it: ConflictsWith)
				if (!owner->affectedByUpgrade(u)) { if (why) *why = "It can't have " + upgradeName(u) + " (another choice it has rules it out)."; return false; }
			}
			if (st == 1) { if (why) *why = upgradeName(u) + " is being researched (the blue bar)."; return false; }
			static const char *const NEEDS[][2] = {{"Upgrade_EastSatellite2", "Upgrade_EastSatellite1"}, {"Upgrade_ResistanceAnthraxGamma", "Upgrade_ResistanceAnthraxBeta"}};	// (the second level after the first)
			for (auto &nd : NEEDS)
				if (u->getUpgradeName() == nd[0]) {
					const UpgradeTemplate *first = TheUpgradeCenter->findUpgrade(nd[1]);
					if (first && !p->hasUpgradeComplete(first)) { if (why) *why = "Research " + upgradeName(first) + " first."; return false; }
				}
			if (!TheUpgradeCenter->canAffordUpgrade(p, u)) { if (why) *why = "Not enough money."; return false; }
			return true;
		}
		case GUI_COMMAND_EVACUATE: {
			const ContainModuleInterface *c = owner->getContain();
			int riders = c ? (int)c->getContainCount() : 0;
			if (const ContainedItemsList *items = c ? c->getContainedItemsList() : NULL) {	// (an add-on riding on top is not someone who can get out)
				riders = 0;
				for (const Object *r : *items) if (r && !r->isKindOf(KINDOF_PORTABLE_STRUCTURE)) ++riders;
			}
			if (riders == 0) { if (why) *why = "Nobody is inside. Put infantry in: select them, cursor on it, Enter."; return false; }
			return true;
		}
		case GUI_COMMAND_SPECIAL_POWER: {
			SpecialPowerModuleInterface *m = b->getSpecialPowerTemplate() ? owner->getSpecialPowerModule(b->getSpecialPowerTemplate()) : NULL;
			if (!m) return false;
			static const char *const GATED[][2] = {{"SpecialAbility_SatReveal", "Upgrade_EastSatellite1"}, {"SpecialAbility_SatReveal2", "Upgrade_EastSatellite2"}, {"SpecialAbility_VanScan", "Upgrade_ResistanceRadarScan"}};	// (powers that come with research)
			for (auto &gt : GATED)
				if (b->getSpecialPowerTemplate()->getName() == gt[0]) {
					const UpgradeTemplate *u = TheUpgradeCenter->findUpgrade(gt[1]);
					if (u && !p->hasUpgradeComplete(u)) { if (why) *why = "Needs the research " + upgradeName(u) + "."; return false; }
				}
			if (m->getPercentReady() < 1) { if (why) *why = "Charging: " + std::to_string((int)(m->getPercentReady() * 100)) + "%."; return false; }
			return !owner->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION);
		}
		default: return true;
	}
}

static void giveCommand(const CommandButton *b, Object *owner)
{
	std::string why;
	if (!available(b, owner, &why)) { note(why, AMBER); return; }
	std::vector<Object *> objs = selected();
	const Coord3D pos = cursorPos();
	switch (b->getCommandType()) {
		case GUI_COMMAND_DOZER_CONSTRUCT:
		case GUI_COMMAND_SET_RALLY_POINT:
		case GUI_COMMAND_ATTACK_MOVE:
		case GUI_COMMAND_GUARD:
			g.mode = b->getCommandType() == GUI_COMMAND_DOZER_CONSTRUCT ? MODE_PLACE : MODE_TARGET;
			if (g.mode == MODE_PLACE && b->getThingTemplate()) g.placeAngle = b->getThingTemplate()->getPlacementViewAngle();
			g.pending = b;
			note(g.mode == MODE_PLACE ? (templateExits(b->getThingTemplate()) ? "Where? Cursor, R turns it (the arrow: where units come out), Enter builds, Esc cancels." :
				"Where? Move the cursor, Enter to build, Esc to cancel.") : "Where? Move the cursor, Enter, or Esc to cancel.", G2);
			return;
		case GUI_COMMAND_UNIT_BUILD: {
			ProductionUpdateInterface *pu = owner->getProductionUpdateInterface();
			if (!pu) return;
			// a unit allowed once at a time (a hero): an order sent this frame is not in any queue yet
			static const ThingTemplate *s_limitedSent = NULL;
			static UnsignedInt s_limitedFrame = 0;
			if (b->getThingTemplate()->getMaxSimultaneousOfType() > 0) {
				if (s_limitedSent && s_limitedSent->isEquivalentTo(b->getThingTemplate()) && s_limitedFrame == TheGameLogic->getFrame()) {
					note("You have as many as are allowed.", AMBER);
					return;
				}
				s_limitedSent = b->getThingTemplate(); s_limitedFrame = TheGameLogic->getFrame();
			}
			sendSelection({owner});
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_QUEUE_UNIT_CREATE);
			m->appendIntegerArgument(b->getThingTemplate()->getTemplateID());
			m->appendIntegerArgument(pu->requestUniqueUnitID());
			note("Training " + objName(b->getThingTemplate()) + ".", G2);
			click();
			return;
		}
		case GUI_COMMAND_STOP: sendSelection(objs); TheMessageStream->appendMessage(GameMessage::MSG_DO_STOP); return;
		case GUI_COMMAND_HACK_INTERNET: sendSelection(objs); TheMessageStream->appendMessage(GameMessage::MSG_INTERNET_HACK); note("Hacking: money comes in while it stays (it stops if moved).", G2); return;
		case GUI_COMMAND_SELL: sendSelection(objs); TheMessageStream->appendMessage(GameMessage::MSG_SELL); note("Sold.", G2); return;
		case GUI_COMMAND_TOGGLE_OVERCHARGE: sendSelection(objs); TheMessageStream->appendMessage(GameMessage::MSG_TOGGLE_OVERCHARGE); note("Overcharge.", G2); return;
		case GUI_COMMAND_EVACUATE: sendSelection(objs); TheMessageStream->appendMessage(GameMessage::MSG_EVACUATE); note("Everyone out.", G2); return;
		case GUI_COMMAND_SWITCH_WEAPON: {	// shells, warheads: the one they fire from now on
			sendSelection(objs);
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_SWITCH_WEAPONS);
			m->appendIntegerArgument(b->getWeaponSlot());
			note(buttonLabel(b) + " from now on.", G2);
			return;
		}
		case GUI_COMMAND_DOZER_CONSTRUCT_CANCEL: sendSelection({owner}); TheMessageStream->appendMessage(GameMessage::MSG_DOZER_CANCEL_CONSTRUCT); return;
		case GUICOMMANDMODE_HIJACK_VEHICLE:	// at a vehicle
		case GUICOMMANDMODE_CONVERT_TO_CARBOMB:
			g.mode = MODE_TARGET; g.pending = b;
			note(buttonLabel(b) + ": which vehicle? Move the cursor onto it, Enter, or Esc to cancel.", G2);
			return;
		case GUI_COMMAND_COMBATDROP:	// troops down ropes: into a building (to take it or clear it out) or onto a place
			g.mode = MODE_TARGET; g.pending = b;
			note(buttonLabel(b) + ": onto a house (they go in and hold it) or a place. Move the cursor, Enter, or Esc to cancel.", G2);
			return;
		case GUI_COMMAND_FIRE_WEAPON:	// at a place or at something
			g.mode = MODE_TARGET; g.pending = b;
			note(b->getOptions() & NEED_TARGET_POS ? "Where? Move the cursor, Enter, or Esc to cancel." : "At what? Move the cursor onto it, Enter, or Esc to cancel.", G2);
			return;
		case GUI_COMMAND_SPECIAL_POWER:	// a power of a building or unit: at a place (superweapon, clear mines) or at something (capture, steal)
			if (!b->getSpecialPowerTemplate()) return;
			if (!(b->getOptions() & (NEED_TARGET_POS | NEED_TARGET_ENEMY_OBJECT | NEED_TARGET_NEUTRAL_OBJECT | NEED_TARGET_ALLY_OBJECT))) {	// (no target: Detonate)
				sendSelection(objs);
				GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_SPECIAL_POWER);
				m->appendIntegerArgument(b->getSpecialPowerTemplate()->getID());
				m->appendIntegerArgument(b->getOptions());
				m->appendObjectIDArgument((b->getOptions() & OK_FOR_MULTI_SELECT) && objs.size() > 1 ? INVALID_ID : owner->getID());	// (all those selected: Blow up, Detonate)
				note(buttonLabel(b) + "!", G2);
				return;
			}
			if (!(b->getOptions() & NEED_TARGET_POS)) {
				g.mode = MODE_TARGET; g.pending = b;
				note(buttonLabel(b) + ": at what? Move the cursor onto it, Enter, or Esc to cancel.", G2);
				return;
			}
			g.mode = MODE_POWER; g.pendingPower = b->getSpecialPowerTemplate(); g.powerFrom = owner->getID(); g.powers = false;
			note(objName(owner->getTemplate()) + ": where? Move the cursor, Enter, or Esc to cancel.", G2);
			return;
		case GUI_COMMAND_PLAYER_UPGRADE:
		case GUI_COMMAND_OBJECT_UPGRADE: {
			const UpgradeTemplate *u = b->getUpgradeTemplate();
			if (!u) return;
			sendSelection({owner});
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_QUEUE_UPGRADE);
			m->appendObjectIDArgument(owner->getID());
			m->appendIntegerArgument(u->getUpgradeNameKey());
			note("Researching " + buttonLabel(b) + ".", G2);
			click();
			return;
		}
		default: note("That command is not available yet.", DIM); (void)pos; return;
	}
}

// the place for a pending command, chosen with Enter
static void placeHere()
{
	const CommandButton *b = g.pending;
	std::vector<Object *> objs = selected();
	if (!b && g_pseudo && !objs.empty()) {	// a unit command at a place
		const Coord3D pos = cursorPos();
		sendSelection(objs);
		GameMessage *m = TheMessageStream->appendMessage(g_pseudo == PSEUDO_WAYPOINT ? GameMessage::MSG_ADD_WAYPOINT : GameMessage::MSG_DO_FORCE_ATTACK_GROUND);
		m->appendLocationArgument(pos);
		note(g_pseudo == PSEUDO_WAYPOINT ? "Waypoint added (G again for another)." : "Firing there.", G2);
		g_pseudo = 0;
		g.mode = MODE_NONE;
		return;
	}
	if (!b || objs.empty()) { g.mode = MODE_NONE; return; }
	const Coord3D pos = cursorPos();
	switch (b->getCommandType()) {
		case GUI_COMMAND_DOZER_CONSTRUCT: {
			const ThingTemplate *t = b->getThingTemplate();
			Object *dozer = firstOf(objs, KINDOF_DOZER);
			if (!t || !dozer) break;
			const Real angle = g.placeAngle;
			const LegalBuildCode lbc = TheBuildAssistant->isLocationLegalToBuild(&pos, t, angle,
				BuildAssistant::USE_QUICK_PATHFIND | BuildAssistant::TERRAIN_RESTRICTIONS | BuildAssistant::CLEAR_PATH |
				BuildAssistant::NO_OBJECT_OVERLAP | BuildAssistant::SHROUD_REVEALED | BuildAssistant::IGNORE_STEALTHED |
				BuildAssistant::FAIL_STEALTHED_WITHOUT_FEEDBACK, dozer, NULL);
			if (lbc != LBC_OK) {
				note(lbc == LBC_SHROUD ? "You can't see that place yet." : lbc == LBC_TOO_CLOSE_TO_SUPPLIES ? "Too close to the supplies." :
					lbc == LBC_OBJECTS_IN_THE_WAY ? "Something is in the way." : "You can't build there.", AMBER);
				return;	// stay in placing mode
			}
			sendSelection({dozer});
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DOZER_CONSTRUCT);
			m->appendIntegerArgument(t->getTemplateID());
			m->appendLocationArgument(pos);
			m->appendRealArgument(angle);
			note("Building " + objName(t) + ".", G2);
			click();
			break;
		}
		case GUI_COMMAND_SET_RALLY_POINT: {
			if (!rallyReachable(objs[0], pos)) { note("No way to get there from it: choose an open place.", AMBER); return; }	// (stay: Esc cancels)
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_SET_RALLY_POINT);
			m->appendObjectIDArgument(objs[0]->getID());
			m->appendLocationArgument(pos);
			note("Rally point set.", G2);
			break;
		}
		case GUI_COMMAND_ATTACK_MOVE: {
			sendSelection(objs);
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_ATTACKMOVETO);
			m->appendLocationArgument(pos);
			note("Attack move.", G2);
			break;
		}
		case GUICOMMANDMODE_HIJACK_VEHICLE:
		case GUICOMMANDMODE_CONVERT_TO_CARBOMB: {	// (as the engine does it: enter the vehicle)
			Object *t = objectAt(g.curX, g.curY);
			if (!t || !t->isKindOf(KINDOF_VEHICLE) || t->isKindOf(KINDOF_AIRCRAFT)) { note("Choose a vehicle.", AMBER); return; }
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_ENTER);
			m->appendObjectIDArgument(INVALID_ID);
			m->appendObjectIDArgument(t->getID());
			note(buttonLabel(b) + ": " + objName(t->getTemplate()) + ".", G2);
			break;
		}
		case GUI_COMMAND_SPECIAL_POWER: {	// at something
			Object *t = objectAt(g.curX, g.curY);
			if (!t || t == objs[0]) { note("Nothing there: move the cursor onto it.", AMBER); return; }
			const bool enemy = isEnemy(t), neutral = !enemy && !isMine(t);
			if (!((enemy && (b->getOptions() & NEED_TARGET_ENEMY_OBJECT)) || (neutral && (b->getOptions() & NEED_TARGET_NEUTRAL_OBJECT)))) {
				note("Not on that: choose " + std::string(b->getOptions() & NEED_TARGET_NEUTRAL_OBJECT ? "an enemy or neutral building." : "an enemy."), AMBER);
				return;
			}
			if (powerRefused(objs[0], b->getSpecialPowerTemplate(), pos, t, b->getOptions())) return;
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_SPECIAL_POWER_AT_OBJECT);
			m->appendIntegerArgument(b->getSpecialPowerTemplate()->getID());
			m->appendObjectIDArgument(t->getID());
			m->appendIntegerArgument(b->getOptions());
			m->appendObjectIDArgument(objs[0]->getID());
			note(buttonLabel(b) + ": " + objName(t->getTemplate()) + ".", G2);
			break;
		}
		case GUI_COMMAND_FIRE_WEAPON: {
			sendSelection(objs);
			if (!(b->getOptions() & NEED_TARGET_POS)) {	// at something
				Object *t = objectAt(g.curX, g.curY);
				if (!t || !isEnemy(t)) { note("Choose an enemy: move the cursor onto it.", AMBER); return; }
				GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_WEAPON_AT_OBJECT);
				m->appendIntegerArgument(b->getWeaponSlot());
				m->appendObjectIDArgument(t->getID());
				m->appendIntegerArgument(b->getMaxShotsToFire() > 0 ? b->getMaxShotsToFire() : 1);
				note(buttonLabel(b) + ": " + objName(t->getTemplate()) + ".", G2);
				break;
			}
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_WEAPON_AT_LOCATION);
			m->appendIntegerArgument(b->getWeaponSlot());
			m->appendLocationArgument(pos);
			m->appendIntegerArgument(b->getMaxShotsToFire() > 0 ? b->getMaxShotsToFire() : 1);
			note(buttonLabel(b) + ".", G2);
			break;
		}
		case GUI_COMMAND_COMBATDROP: {
			sendSelection(objs);
			Object *t = objectAt(g.curX, g.curY);
			if (t && t->isKindOf(KINDOF_STRUCTURE) && !isMine(t)) {
				GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_COMBATDROP_AT_OBJECT);
				m->appendObjectIDArgument(t->getID());
				note(buttonLabel(b) + ": into " + objName(t->getTemplate()) + ".", G2);
			} else {
				GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_COMBATDROP_AT_LOCATION);
				m->appendLocationArgument(pos);
				note(buttonLabel(b) + ".", G2);
			}
			break;
		}
		case GUI_COMMAND_GUARD: {
			sendSelection(objs);
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_GUARD_POSITION);
			m->appendLocationArgument(pos);
			m->appendIntegerArgument(GUARDMODE_NORMAL);
			note("Guarding.", G2);
			break;
		}
		default: break;
	}
	g.mode = MODE_NONE;
	g.pending = NULL;
}

static void cancelLastProduction()
{
	std::vector<Object *> objs = selected();
	if (objs.size() != 1) return;
	ProductionUpdateInterface *pu = objs[0]->getProductionUpdateInterface();
	if (!pu || pu->getProductionCount() == 0) return;
	const ProductionEntry *last = NULL;
	for (const ProductionEntry *e = pu->firstProduction(); e; e = pu->nextProduction(e)) last = e;
	if (!last || last->getProductionType() != PRODUCTION_UNIT || !last->getProductionObject()) return;
	sendSelection(objs);
	GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_CANCEL_UNIT_CREATE);
	m->appendIntegerArgument(last->getProductionID());
	note("Cancelled " + objName(last->getProductionObject()) + ".", DIM);
}

// ------------------------------------------------------------------------------------------------
// the game's life: start, the end, leaving
// ------------------------------------------------------------------------------------------------
static void endGame(bool victory);

/// Online: a player left the match (they lose; the host has the engine destroy their side).
static void playerLeft(const std::string &name)
{
	g.left.push_back(name);
	note(name + " left the game: they lose.", AMBER);
}

/// Online: the match can't go on (the host left): over now, won or lost, and why.
static void endNow(bool victory, const std::string &why)
{
	if (g.ended) return;
	g.endWhy = why;
	endGame(victory);
}

/// Online: the match can't go on and nobody won (the computers' games went out of step).
static void endNeutral(const std::string &why)
{
	if (g.ended) return;
	g.endWhy = why;
	g.neutral = true;
	endGame(false);
}

/// Online (Service Record): how the match stands for us.
static void endInfo(bool &started, bool &ended, bool &victory, bool &neutral, bool &surrendered)
{
	started = g.started; ended = g.ended; victory = g.victory; neutral = g.neutral; surrendered = g.surrendered;
}

/// Online, hosting: a request to watch, shown at the top of the map until answered (empty: none).
static void setRequest(const std::string &text) { g.request = text; }
/// The answer to it (A: 1, D: -1, else 0), once.
static int takeRequestAnswer() { const int a = g.requestAnswer; g.requestAnswer = 0; return a; }

static void begin()
{
	g = State();
	g.active = true;
	g.startFrame = Term::frame();
}

static void leave()
{
	g.leaving = true;
	g.menu = false;
	if (TheGameLogic->isGamePaused()) TheGameLogic->setGamePaused(FALSE);
	if (TheGameLogic->isInGame()) TheMessageStream->appendMessage(GameMessage::MSG_CLEAR_GAME_DATA);
}

static void surrender()
{
	g.menu = false;
	g.surrendered = true;
	GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_SELF_DESTRUCT);
	m->appendBooleanArgument(FALSE);
}



// once a frame: watches the game (start, events, the end)
// tests only: PORT_TEST_GIVE="Name:count,..." puts those units by your headquarters at the start;
// PORT_TEST_RANK=n gives that rank (and its points); PORT_TEST_MONEY=n adds money
static void testGive()
{
	static bool done = false;
	if (done || TheGameLogic->getFrame() < 3) return;
	done = true;
	Player *p = me();
	Object *hq = NULL;
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) if (o->getControllingPlayer() == p && o->isKindOf(KINDOF_COMMANDCENTER)) hq = o;
	if (!p || !hq) return;
	if (const char *r = getenv("PORT_TEST_RANK")) p->setRankLevel(atoi(r));
	if (const char *m = getenv("PORT_TEST_MONEY")) p->getMoney()->deposit((UnsignedInt)atoi(m), FALSE);
	if (const char *scs = getenv("PORT_TEST_SCIENCES")) {	// (general's powers, taken at once)
		std::istringstream ss(scs);
		std::string n;
		while (std::getline(ss, n, ',')) {
			const ScienceType st = TheScienceStore->getScienceFromInternalName(AsciiString(n.c_str()));
			if (st != SCIENCE_INVALID) p->grantScience(st); else fprintf(stderr, "[test] no science %s\n", n.c_str());
		}
	}
	if (const char *ups = getenv("PORT_TEST_UPGRADES")) {	// (player upgrades, done at once)
		std::istringstream us(ups);
		std::string u;
		while (std::getline(us, u, ','))
			if (const UpgradeTemplate *t = TheUpgradeCenter->findUpgrade(AsciiString(u.c_str()))) p->addUpgrade(t, UPGRADE_STATUS_COMPLETE);
			else fprintf(stderr, "[test] no upgrade %s\n", u.c_str());
	}
	Player *enemy = NULL;	// (PORT_TEST_ENEMY: the same, for the first enemy, a little further out)
	for (Int i = 0; i < ThePlayerList->getPlayerCount(); ++i) {
		Player *o = ThePlayerList->getNthPlayer(i);
		if (o && o != p && o->getPlayerTemplate() && o->getRelationship(p->getDefaultTeam()) == ENEMIES && o->isPlayerActive()) { enemy = o; break; }
	}
	for (int pass = 0; pass < 2; ++pass) {
	const char *give = getenv(pass ? "PORT_TEST_ENEMY" : "PORT_TEST_GIVE");
	if (!give || (pass && !enemy)) continue;
	Player *owner = pass ? enemy : p;
	std::istringstream in(give);
	std::string item;
	int k = pass ? 12 : 0;
	while (std::getline(in, item, ',')) {
		const size_t c = item.find(':');
		const std::string name = item.substr(0, c);
		const int n = c == std::string::npos ? 1 : atoi(item.substr(c + 1).c_str());
		const ThingTemplate *t = TheThingFactory->findTemplate(AsciiString(name.c_str()));
		if (!t) { fprintf(stderr, "[test] no %s\n", name.c_str()); continue; }
		for (int i = 0; i < n; ++i, ++k) {
			Object *o = TheThingFactory->newObject(t, owner->getDefaultTeam());
			Coord3D pos = *hq->getPosition();
			pos.x += 90 + (k % 6) * 25 + (pass ? 60 : 0); pos.y += -60 + (k / 6) * 25;
			if (pass && getenv("PORT_TEST_ENEMY_DX")) pos.x += atoi(getenv("PORT_TEST_ENEMY_DX"));	// (tests: the enemy further out)
			pos.z = TheTerrainLogic->getGroundHeight(pos.x, pos.y);
			o->setPosition(&pos);
			if (const char *v = getenv("PORT_TEST_VET")) if (!pass && o->getExperienceTracker()) o->getExperienceTracker()->setVeterancyLevel((VeterancyLevel)atoi(v));
			if (!pass && getenv("PORT_TEST_READY"))	// (its powers ready at once: superweapons)
				for (BehaviorModule **bm = o->getBehaviorModules(); bm && *bm; ++bm)
					if (SpecialPowerModuleInterface *sp = (*bm)->getSpecialPower()) sp->setReadyFrame(TheGameLogic->getFrame());
		}
	}
	}
}

static void update()
{
	const bool running = TheGameLogic->isInGame() && !TheGameLogic->isLoadingMap();
	if (running && g.steerFrom != INVALID_ID) {	// a beam or gunship follows the cursor
		Object *src = TheGameLogic->findObjectByID(g.steerFrom);
		if (!src || TheGameLogic->getFrame() > g.steerUntil) g.steerFrom = INVALID_ID;
		else if (g.curX != g.steerX || g.curY != g.steerY) {
			g.steerX = g.curX; g.steerY = g.curY;
			const Coord3D pos = cursorPos();
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_SPECIAL_POWER_OVERRIDE_DESTINATION);
			m->appendLocationArgument(pos);
			m->appendIntegerArgument(g.steerType);
			m->appendObjectIDArgument(src->getID());
		}
	}
	static bool menuShown = false;
	if (running && getenv("PORT_TEST_MENU") && TheGameLogic->getFrame() >= 90 && !menuShown) {
		menuShown = true;	// (tests: "Name,Name": the menus of your first ones of those kinds)
		const std::string spec = std::string(",") + getenv("PORT_TEST_MENU") + ",";
		std::set<std::string> shown;
		for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
			const std::string n = o->getTemplate()->getName().str();
			if (!isMine(o) || shown.count(n) || spec.find("," + n + ",") == std::string::npos) continue;
			shown.insert(n);
			const CommandSet *cs = TheControlBar->findCommandSet(o->getCommandSetString());
			fprintf(stderr, "[test] menu %s (%s):", n.c_str(), o->getCommandSetString().str());
			for (Int i = 0; cs && i < MAX_COMMANDS_PER_SET; ++i) if (const CommandButton *cb = cs->getCommandButton(i)) fprintf(stderr, " %d=%s", i + 1, cb->getName().str() + 8);
			fprintf(stderr, "\n");
		}
	}
	if (running && getenv("PORT_TEST_ORDER")) {	// (tests: "frame:Mine>Target;...": your Mine units given Enter on the closest Target)
		std::string spec = getenv("PORT_TEST_ORDER");
		for (size_t a = 0; a < spec.size();) {
			size_t b = spec.find(';', a); if (b == std::string::npos) b = spec.size();
			const std::string one = spec.substr(a, b - a); a = b + 1;
			const size_t c = one.find(':'), d = one.find('>');
			static std::set<std::string> done;
			if (c == std::string::npos || d == std::string::npos || (UnsignedInt)atoi(one.c_str()) > TheGameLogic->getFrame() || done.count(one)) continue;
			done.insert(one);
			std::string src = one.substr(c + 1, d - c - 1), keys; const std::string dst = one.substr(d + 1);
			if (src.find('#') != std::string::npos) { keys = src.substr(src.find('#') + 1); src = src.substr(0, src.find('#')); }	// ("Unit#keys>Target": those command keys, then Enter on the target)
			std::vector<Object *> mine; Object *t = NULL; Real best = 1e30f;
			for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
				if (o->isEffectivelyDead()) continue;
				if (isMine(o) && src == o->getTemplate()->getName().str()) mine.push_back(o);
			}
			for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject())
				if (!o->isEffectivelyDead() && dst == o->getTemplate()->getName().str() && !mine.empty()) {
					const Real dd = (o->getPosition()->x - mine[0]->getPosition()->x) * (o->getPosition()->x - mine[0]->getPosition()->x) + (o->getPosition()->y - mine[0]->getPosition()->y) * (o->getPosition()->y - mine[0]->getPosition()->y);
					if (dd < best) { best = dd; t = o; }
				}
			fprintf(stderr, "[test] order %s (%d) > %s (%s)\n", src.c_str(), (int)mine.size(), dst.c_str(), t ? "found" : "none");
			if (mine.empty() || !t) continue;
			select(mine); centerOn(t->getPosition()->x, t->getPosition()->y);
			if (keys.empty()) smartOrder();
			else { for (char ch : keys) key(ch); centerOn(t->getPosition()->x, t->getPosition()->y); key(KEY_ENTER); }
		}
	}
	if (running && getenv("PORT_REVEAL") && TheGameLogic->getFrame() == 2 && ThePlayerList->getLocalPlayer())	// (tests: no fog of war)
		ThePartitionManager->revealMapForPlayerPermanently(ThePlayerList->getLocalPlayer()->getPlayerIndex());
	if (running && getenv("PORT_TEST_KILL") && TheGameLogic->getFrame() == 150)	// (tests: these of yours are destroyed at 5 s)
		for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject())
			if (isMine(o) && strstr(getenv("PORT_TEST_KILL"), o->getTemplate()->getName().str())) o->kill();
	static bool aiAllDone = false;
	static bool oclDone = false;	// (tests: PORT_TEST_OCL=name: that creation list at the map's middle, at 3 s)
	if (running && getenv("PORT_TEST_OCL") && TheGameLogic->getFrame() >= 90 && !oclDone) {
		oclDone = true;
		Coord3D c; c.set((g.extent.lo.x + g.extent.hi.x) / 2, (g.extent.lo.y + g.extent.hi.y) / 2, 0);
		c.z = TheTerrainLogic->getGroundHeight(c.x, c.y);
		Object *src = NULL;
		for (Object *o = TheGameLogic->getFirstObject(); o && !src; o = o->getNextObject()) if (o->getTemplate()->getName() == "MapEvents") src = o;
		const ObjectCreationList *ocl = TheObjectCreationListStore->findObjectCreationList(getenv("PORT_TEST_OCL"));
		fprintf(stderr, "[test] ocl %s %s\n", getenv("PORT_TEST_OCL"), ocl && src ? "made" : "missing");
		const Coord3D edge = TheTerrainLogic->findClosestEdgePoint(&c);
		if (ocl && src) ObjectCreationList::create(ocl, src, &edge, &c, 0.0f);
	}
	if (running && getenv("PORT_TEST_AI_ALL") && TheGameLogic->getFrame() >= 5 && !aiAllDone && (aiAllDone = true))	// (tests: every computer player has every power it can take)
		for (Int i = 0; i < ThePlayerList->getPlayerCount(); ++i) {
			Player *pl = ThePlayerList->getNthPlayer(i);
			if (!pl || pl == me() || pl->getPlayerType() != PLAYER_COMPUTER) continue;
			pl->setRankLevel(5);
			for (int round = 0; round < 6; ++round) {
				ScienceVec can, maybe;
				TheScienceStore->getPurchasableSciences(pl, can, maybe);
				for (ScienceType st : can) pl->grantScience(st);
				for (ScienceType st : maybe) pl->grantScience(st);
			}
		}
	if (running && (getenv("PORT_TEST_GIVE") || getenv("PORT_TEST_ENEMY") || getenv("PORT_TEST_RANK") || getenv("PORT_TEST_MONEY") || getenv("PORT_TEST_UPGRADES") || getenv("PORT_TEST_SCIENCES"))) testGive();
	if (running && !g.started) {
		g.started = true;
		if (getenv("PORT_TRACE_SCRIPTS")) TheWritableGlobalData->m_debugAI = (AIDebugOptions)1;	// (the AI explains what it does)
		buildGameTerrain();
		// the camera on our base
		Player *p = me();
		Real x = (g.extent.lo.x + g.extent.hi.x) / 2, y = (g.extent.lo.y + g.extent.hi.y) / 2;
		for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject())
			if (o->getControllingPlayer() == p && o->isKindOf(KINDOF_COMMANDCENTER)) { x = o->getPosition()->x; y = o->getPosition()->y; select({o}); break; }
		g.upc = 5;
		centerOn(x, y);
		note("The battle begins.", G1);
	}
	if (!running) return;
	static const int traceEvery = getenv("PORT_TRACE_EVERY") ? std::max(1, atoi(getenv("PORT_TRACE_EVERY"))) : 30;	// (seconds)
	if (getenv("PORT_TRACE") && TheGameLogic->getFrame() % (LOGICFRAMES_PER_SECOND * traceEvery) == 0) {	// for tests: what each player has
		for (Int i = 0; i < ThePlayerList->getPlayerCount(); ++i) {
			Player *pl = ThePlayerList->getNthPlayer(i);
			if (!pl || !pl->getPlayerTemplate() || pl == ThePlayerList->getNeutralPlayer()) continue;
			std::map<std::string, int> count;
			for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject())
				if (o->getControllingPlayer() == pl && !o->isEffectivelyDead() && !o->isKindOf(KINDOF_PROJECTILE)) ++count[o->getTemplate()->getName().str()];
			std::string list;
			for (auto &c : count) list += " " + c.first + "x" + std::to_string(c.second);
			fprintf(stderr, "[game] %u s player %d %s $%u xp %d rank %d:%s\n", TheGameLogic->getFrame() / LOGICFRAMES_PER_SECOND, i,
				pl->getPlayerTemplate()->getSide().str(), pl->getMoney()->countMoney(), pl->getSkillPoints(), pl->getRankLevel(), list.c_str());
			if (const char *names = getenv("PORT_TRACE_NAMES"))	// (tests: these objects, where, health)
				for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject())
					if (o->getControllingPlayer() == pl && strstr(names, o->getTemplate()->getName().str()))
						fprintf(stderr, "[game]   %s #%u at %.0f,%.0f health %.0f%s%s%s%s\n", o->getTemplate()->getName().str(), (unsigned)o->getID(), o->getPosition()->x, o->getPosition()->y,
							o->getBodyModule() ? o->getBodyModule()->getHealth() : -1.0f, o->testStatus(OBJECT_STATUS_STEALTHED) ? " STEALTHED" : "", o->isEffectivelyDead() ? " dead" : o->isDisabled() ? " DISABLED" : "",
							o->getContainedBy() ? " in " : "", o->getContainedBy() ? o->getContainedBy()->getTemplate()->getName().str() : "");
			if (i == 1 && getenv("PORT_TRACE_NAMES"))	// (tests: these, whoever has them: nobody's too)
				for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject())
					if ((!o->getControllingPlayer() || o->getControllingPlayer() == ThePlayerList->getNeutralPlayer()) && strstr(getenv("PORT_TRACE_NAMES"), o->getTemplate()->getName().str()))
						fprintf(stderr, "[game]   nobody's %s #%u at %.0f,%.0f\n", o->getTemplate()->getName().str(), (unsigned)o->getID(), o->getPosition()->x, o->getPosition()->y);
			for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject())
				if (o->getControllingPlayer() == pl && (o->isKindOf(KINDOF_HARVESTER) || o->isKindOf(KINDOF_CAN_ATTACK) || (getenv("PORT_TRACE_ALL") && o->isKindOf(KINDOF_AIRCRAFT))) && o->getAI() && !o->isKindOf(KINDOF_STRUCTURE) && (getenv("PORT_TRACE_ALL") || (o->getID() % 7) == 0)) {
					SupplyTruckAIInterface *st = o->getAI()->getSupplyTruckAIInterface();
					fprintf(stderr, "[game]   %s at %.0f,%.0f state %s boxes %d\n", o->getTemplate()->getName().str(), o->getPosition()->x, o->getPosition()->y,
						o->getAI()->getCurrentStateName().str(), st ? st->getNumberBoxes() : -1);
				}
		}
	}
	// events: units ready, attacks
	if (Term::frame() % 10 == 0) {
		Player *p = me();
		std::map<ObjectID, Real> health;
		std::map<ObjectID, int> queues;
		bool attacked = false;
		for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
			if (o->getControllingPlayer() != p || o->isEffectivelyDead()) continue;
			if (BodyModuleInterface *b = o->getBodyModule()) {
				health[o->getID()] = b->getHealth();
				auto it = g.health.find(o->getID());
				if (it != g.health.end() && b->getHealth() < it->second - 0.5f) { attacked = true; g.attackX = o->getPosition()->x; g.attackY = o->getPosition()->y; }
			}
			if (ProductionUpdateInterface *pu = o->getProductionUpdateInterface()) {
				queues[o->getID()] = pu->getProductionCount();
				auto it = g.queues.find(o->getID());
				if (it != g.queues.end() && pu->getProductionCount() < it->second) {
					note(g.training[o->getID()] + " is ready.", G2);
					alertSound("AlertUnitReady");
				}
				const ProductionEntry *e = pu->firstProduction();
				g.training[o->getID()] = e && e->getProductionType() == PRODUCTION_UNIT && e->getProductionObject() ? objName(e->getProductionObject()) :
					e && e->getProductionType() == PRODUCTION_UPGRADE && e->getProductionUpgrade() ? upgradeName(e->getProductionUpgrade()) : std::string("The order");
			}
			// a building finished
			if (o->isKindOf(KINDOF_STRUCTURE)) {
				const bool b = o->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION);
				if (b) g.building.insert(o->getID());
				else if (g.building.erase(o->getID())) { note(objName(o->getTemplate()) + " is built.", G2); alertSound("AlertBuildingDone"); }
			}
		}
		if (attacked) g.lastAttack = Term::frame();
		if (attacked && Term::frame() > g.lastAttackNote + 30 * 15) { note("We are under attack! (N: go there)", AMBER); g.lastAttackNote = Term::frame(); alertSound("AlertUnderAttack"); }
		{	// the map's events: a supply drop in the middle (its flare)
			static std::set<ObjectID> flares;
			for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject())
				if (flares.count(o->getID()) || TheGameLogic->getFrame() <= 30) continue;
				else if (o->getTemplate()->getName() == "EventFlare") { flares.insert(o->getID()); note("A cargo plane is dropping supplies in the middle of the map!", 220); }
				else if (o->getTemplate()->getName() == "CrashFlare") { flares.insert(o->getID()); g.attackX = o->getPosition()->x; g.attackY = o->getPosition()->y; note("A satellite has fallen: its wreckage is worth money (N: go there).", 220); }
				else if (o->getTemplate()->getName() == "ConvoyTruck" && !o->isEffectivelyDead()) {
					flares.insert(o->getID());
					static UnsignedInt lastConvoy = 0;
					if (lastConvoy == 0 || TheGameLogic->getFrame() > lastConvoy + 300) { lastConvoy = TheGameLogic->getFrame(); note("A supply convoy is driving to the middle: let it unload, or destroy it for its load (Enter on it).", 220); }
				}
		}
		// the general's powers that became ready again
		{
			std::vector<Power> list = powersOf(p);
			for (size_t i = 0; i < list.size(); ++i) {
				if (!list[i].sp || !p->hasScience(list[i].science)) continue;
				Real ready;
				powerSource(list[i], ready);
				const bool now = ready >= 1;
				auto it = g.powerReady.find((int)i);
				if (it != g.powerReady.end() && !it->second && now) note(list[i].name + " is ready again: * then " + (i >= 15 ? std::string("[ ] (page 2) then ") : std::string()) + std::string(1, (char)toupper(GRID_KEYS[i % 15])) + ".", G1);
				g.powerReady[(int)i] = now;
			}
		}
		g.health.swap(health);
		g.queues.swap(queues);
	}
	if (!g.ended && TheVictoryConditions) {
		if (TheVictoryConditions->isLocalAlliedVictory()) endGame(true);
		else if (TheVictoryConditions->isLocalAlliedDefeat()) endGame(false);
	}
}

/// The game is over (won or lost): the end panel. (Online, when players left: who, under the title.)
static void endGame(bool victory)
{
	if (g.ended) return;
	g.ended = true; g.victory = victory;
	if (g.endWhy.empty() && !g.left.empty() && victory) {	// (who left: why we won; not why we lost)
		for (size_t i = 0; i < g.left.size(); ++i) g.endWhy += (i ? (i + 1 == g.left.size() ? " and " : ", ") : "") + g.left[i];
		g.endWhy += " left the game.";
	}
	g.menu = false; g.mode = MODE_NONE; g.endFrame = Term::frame(); g.endChoice = 0; g.naming = false;
	// the replay's name to suggest: the map and the time
	std::string map = "Battle";
	if (TheMapCache) {
		AsciiString m = TheGlobalData->m_mapName;
		m.toLower();
		if (const MapMetaData *md = TheMapCache->findMap(m)) {
			map = toUtf8(md->m_displayName);
			const size_t k = map.rfind(" (");
			if (k != std::string::npos) map.resize(k);
		}
	}
	time_t now = time(NULL);
	char t[32];
	strftime(t, sizeof(t), " %Y-%m-%d %H%M", localtime(&now));
	g.replayName = map + t + (g.victory ? " won" : " lost");
}

static uint8_t healthColor(Real f) { return f > 0.6f ? 40 : f > 0.3f ? 214 : 196; }

static Real healthOf(const Object *o)
{
	BodyModuleInterface *b = o->getBodyModule();
	return b && b->getMaxHealth() > 0 ? b->getHealth() / b->getMaxHealth() : 1;
}

// ------------------------------------------------------------------------------------------------
// the general's powers: three per army (content_specialpower.ini), at ranks 1, 3 and 5
// ------------------------------------------------------------------------------------------------
static void actPower(int i);
// a power's letter in the panel: chooses it (its details are shown); again (or Enter): take or use it
static void usePower(int i)
{
	std::vector<Power> list = powersOf(me());
	if (i < 0 || i >= (int)list.size() || list[(size_t)i].empty) return;
	if (g.powerFocus == i) { actPower(i); return; }
	g.powerFocus = i;
}

static void actPower(int i)
{
	Player *p = me();
	std::vector<Power> list = powersOf(p);
	if (i < 0 || i >= (int)list.size()) return;
	const Power &pw = list[i];
	if (!p->hasScience(pw.science)) {
		if (!p->isCapableOfPurchasingScience(pw.science)) {
			note(p->getRankLevel() < pw.rank ? "Needs rank " + std::to_string(pw.rank) + "." : "No points left: win a rank for more.", AMBER);
			return;
		}
		GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_PURCHASE_SCIENCE);
		m->appendIntegerArgument(pw.science);
		const std::string k(1, (char)toupper(GRID_KEYS[i % 15]));
		note(pw.sp ? pw.name + " is yours. To use it: Enter (or " + k + ") again, then move the cursor to the place and press Enter." : pw.name + " is yours: " + pw.desc, G1);
		click();
		return;
	}
	if (!pw.sp) { note(pw.name + " is yours: " + pw.desc, G1); return; }	// a lasting one: nothing to use
	Real ready;
	if (!powerSource(pw, ready)) { note("Needs your command center.", AMBER); return; }
	if (ready < 1) { note(pw.name + " is not ready yet.", AMBER); return; }
	g.mode = MODE_POWER;
	g.pendingPower = pw.sp;
	g.powers = false;
	note(pw.name + ": where? Move the cursor, Enter, or Esc to cancel.", G2);
}

// would the game do this power there (at that thing)? If not, why, said; the aim stays (Esc cancels)
static bool powerRefused(const Object *src, const SpecialPowerTemplate *sp, const Coord3D &pos, const Object *target, UnsignedInt options)
{
	if (!src || !sp || !TheActionManager) return false;
	const Bool ok = target ? TheActionManager->canDoSpecialPowerAtObject(src, target, CMD_FROM_PLAYER, sp, options, TRUE)
		: TheActionManager->canDoSpecialPowerAtLocation(src, &pos, CMD_FROM_PLAYER, sp, NULL, options, TRUE);
	if (ok) return false;
	if (shroudAt(target ? target->getPosition()->x : pos.x, target ? target->getPosition()->y : pos.y) == CELLSHROUD_SHROUDED)
		note("You haven't seen that place yet: this needs sight there (scout it first; fog is fine).", AMBER);
	else note(target ? "It can't be used on that." : "It can't be used there.", AMBER);
	return true;
}

static void firePower()
{
	Player *p = me();
	if (Object *from = g.powerFrom ? TheGameLogic->findObjectByID(g.powerFrom) : NULL) {	// a building's or unit's own power
		const Coord3D pos = cursorPos();
		if (!from->isKindOf(KINDOF_STRUCTURE) && !(g.pendingPower && g.pendingPower->getSpecialPowerType() == SPECIAL_RADAR_VAN_SCAN)) {	// a unit's (clear mines): near it (a scan: anywhere)
			const Real dx = pos.x - from->getPosition()->x, dy = pos.y - from->getPosition()->y;
			if (dx * dx + dy * dy > 250.0f * 250.0f) { note("Too far: choose a place near the " + objName(from->getTemplate()) + ".", AMBER); return; }
		}
		if (powerRefused(from, g.pendingPower, pos, NULL, 0)) return;
		GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_SPECIAL_POWER_AT_LOCATION);
		m->appendIntegerArgument(g.pendingPower->getID());
		m->appendLocationArgument(pos);
		m->appendRealArgument(0);
		m->appendObjectIDArgument(INVALID_ID);
		m->appendIntegerArgument(0);
		m->appendObjectIDArgument(from->getID());
		note(objName(from->getTemplate()) + ": fired!", G1);
		if (hasModule(from, "ParticleUplinkCannonUpdate")) {	// the beam: steer it with the arrows
			g.steerFrom = from->getID(); g.steerType = SPECIAL_PARTICLE_UPLINK_CANNON; g.steerUntil = TheGameLogic->getFrame() + 22 * LOGICFRAMES_PER_SECOND;
			g.steerX = pos.x; g.steerY = pos.y;
			note("Steer the beam: move the cursor (arrows). Esc stops steering.", G2);
		}
		g.mode = MODE_NONE; g.pendingPower = NULL; g.powerFrom = INVALID_ID;
		return;
	}
	for (const Power &pw : powersOf(p)) {
		if (pw.empty || pw.sp != g.pendingPower) continue;
		Real ready;
		Object *src = powerSource(pw, ready);
		if (!src || ready < 1) break;
		const Coord3D pos = cursorPos();
		if (pw.sp->getSpecialPowerType() == SPECIAL_CASH_HACK) {	// at an enemy building
			Object *t = objectAt(g.curX, g.curY);
			if (!t || !isEnemy(t) || !t->isKindOf(KINDOF_CASH_GENERATOR)) { note("Choose an enemy supply building (where its money is kept).", AMBER); return; }
			if (powerRefused(src, pw.sp, pos, t, 0)) return;
			GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_SPECIAL_POWER_AT_OBJECT);
			m->appendIntegerArgument(pw.sp->getID());
			m->appendObjectIDArgument(t->getID());
			m->appendIntegerArgument(0);
			m->appendObjectIDArgument(src->getID());
			note(pw.name + ": " + objName(t->getTemplate()) + ".", G1);
			break;
		}
		if (powerRefused(src, pw.sp, pos, NULL, 0)) return;
		if (src->findSpecialPowerWithOverridableDestination(pw.sp->getSpecialPowerType())) {	// steerable for a while (a gunship)
			g.steerFrom = src->getID(); g.steerType = SPECIAL_SPECTRE_GUNSHIP; g.steerUntil = TheGameLogic->getFrame() + 30 * LOGICFRAMES_PER_SECOND;
			g.steerX = pos.x; g.steerY = pos.y;
		}
		GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_SPECIAL_POWER_AT_LOCATION);
		m->appendIntegerArgument(pw.sp->getID());
		m->appendLocationArgument(pos);
		m->appendRealArgument(0);
		m->appendObjectIDArgument(INVALID_ID);
		m->appendIntegerArgument(0);
		m->appendObjectIDArgument(src->getID());
		note(pw.name + " used. It charges again (GENERAL box, right).", G1);
		break;
	}
	g.mode = MODE_NONE;
	g.pendingPower = NULL;
}

// commands every unit has (on empty slots of its grid): formation, waypoint, fire at the ground, scatter
enum { SLOT_FORMATION = 8, SLOT_WAYPOINT = 9, SLOT_FIREHERE = 13, SLOT_SCATTER = 14, SLOT_CANCELBUILD = 0 };
static const char *unitCommandName(int slot)
{
	switch (slot) {
		case SLOT_FORMATION: return "Formation";
		case SLOT_WAYPOINT: return "Waypoint";
		case SLOT_FIREHERE: return "Fire here";
		case SLOT_SCATTER: return "Scatter";
		default: return NULL;
	}
}

static void unitCommand(int slot)
{
	std::vector<Object *> objs = selected();
	if (objs.empty()) return;
	sendSelection(objs);
	switch (slot) {
		case SLOT_FORMATION: TheMessageStream->appendMessage(GameMessage::MSG_CREATE_FORMATION); note("Formation: they now move together, keeping their places.", G2); return;
		case SLOT_SCATTER: TheMessageStream->appendMessage(GameMessage::MSG_DO_SCATTER); note("Scatter!", G2); return;
		case SLOT_WAYPOINT: g.mode = MODE_TARGET; g.pending = NULL; g_pseudo = PSEUDO_WAYPOINT; note("Waypoint: where to go next (after the current move)? Enter.", G2); return;
		case SLOT_FIREHERE: g.mode = MODE_TARGET; g.pending = NULL; g_pseudo = PSEUDO_FIREHERE; note("Fire at the ground where? Enter.", G2); return;
	}
}

static void cancelBuild(Object *b)
{
	if (!b || !b->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION)) return;
	sendSelection({b});
	TheMessageStream->appendMessage(GameMessage::MSG_DOZER_CANCEL_CONSTRUCT);
	const Int back = (Int)(b->getTemplate()->calcCostToBuild(me()) * (100.0f - b->getConstructionPercent()) / 100.0f);
	note("Cancelled: $" + std::to_string(back) + " back.", G2);
}

// a building's Repair command: the nearest of your builders comes to repair it
static const int REPAIR_SLOT = 12;	// C
static Object *nearestDozer(const Object *to)
{
	Object *best = NULL;
	Real bestD = 1e30f;
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
		if (!isMine(o) || o->isEffectivelyDead() || !o->isKindOf(KINDOF_DOZER)) continue;
		const Real dx = o->getPosition()->x - to->getPosition()->x, dy = o->getPosition()->y - to->getPosition()->y;
		const Real d = dx * dx + dy * dy + (o->getAI() && o->getAI()->isIdle() ? 0 : 1e6f);	// idle ones first
		if (d < bestD) { bestD = d; best = o; }
	}
	return best;
}
static bool canRepair(Object *b) { return b && b->isKindOf(KINDOF_STRUCTURE) && healthOf(b) < 0.999f && nearestDozer(b) && !b->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION); }
static void callRepair(Object *b)
{
	if (!b || healthOf(b) >= 0.999f) { note("It is not damaged.", DIM); return; }
	Object *dozer = nearestDozer(b);
	if (!dozer) { note("You have no builder to repair it.", AMBER); return; }
	sendSelection({dozer});
	GameMessage *m = TheMessageStream->appendMessage(GameMessage::MSG_DO_REPAIR);
	m->appendObjectIDArgument(b->getID());
	sendSelection(selected());	// (the engine's selection back to ours)
	note(objName(dozer->getTemplate()) + " is on the way to repair it.", G2);
}

// all of your units on the screen (Space twice)
static void selectAllInView()
{
	std::vector<Object *> objs;
	const int L = mapL(), R = mapR(), rows = mapRows();
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
		if (!isMine(o) || o->isEffectivelyDead() || !o->isMassSelectable()) continue;
		int sx, sy;
		toScreen(o->getPosition()->x, o->getPosition()->y, sx, sy);
		if (sx >= L && sx < R && sy >= 1 && sy <= rows) objs.push_back(o);
	}
	if (objs.empty()) { note("No units of yours on the screen.", DIM); return; }
	select(objs);
	note(std::to_string(objs.size()) + " units selected.", G2);
}

// all of your units of a kind: on the screen, or everywhere
static void selectKind(const std::string &kind, bool everywhere)
{
	std::vector<Object *> objs;
	const int rows = mapRows();
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
		if (!isMine(o) || o->isEffectivelyDead() || o->isKindOf(KINDOF_STRUCTURE) || inside(o) || objName(o->getTemplate()) != kind) continue;
		int sx, sy;
		toScreen(o->getPosition()->x, o->getPosition()->y, sx, sy);
		if (everywhere || (sx >= 0 && sx < width() && sy >= 1 && sy <= rows)) objs.push_back(o);
	}
	if (objs.empty()) { note("No " + kind + (everywhere ? "." : " on the screen."), DIM); return; }
	select(objs);
	note(std::to_string(objs.size()) + " " + kind + (everywhere ? ": all of them." : " on the screen."), G2);
}

// the unit of a kind closest to a point, not yet gone through with Tab
static Object *closestOfKind(const std::string &kind, Real x, Real y, bool skipVisited)
{
	Object *best = NULL;
	Real bestD = 1e30f;
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
		if (!isMine(o) || o->isEffectivelyDead() || o->isKindOf(KINDOF_STRUCTURE) || inside(o) || objName(o->getTemplate()) != kind) continue;
		if (skipVisited && std::find(g.visited.begin(), g.visited.end(), o->getID()) != g.visited.end()) continue;
		const Real dx = o->getPosition()->x - x, dy = o->getPosition()->y - y, d = dx * dx + dy * dy;
		if (d < bestD) { bestD = d; best = o; }
	}
	return best;
}

// Tab with one building selected: the next closest of your buildings (each once, then again)
static bool nextBuilding(Object *from)
{
	if (std::find(g.visited.begin(), g.visited.end(), from->getID()) == g.visited.end()) g.visited.push_back(from->getID());
	for (int pass = 0; pass < 2; ++pass) {
		Object *best = NULL;
		Real bestD = 1e30f;
		for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
			if (!isMine(o) || o->isEffectivelyDead() || !o->isKindOf(KINDOF_STRUCTURE) || !o->isSelectable() || o == from) continue;
			if (std::find(g.visited.begin(), g.visited.end(), o->getID()) != g.visited.end()) continue;
			const Real dx = o->getPosition()->x - from->getPosition()->x, dy = o->getPosition()->y - from->getPosition()->y, d = dx * dx + dy * dy;
			if (d < bestD) { bestD = d; best = o; }
		}
		if (best) {
			const std::vector<ObjectID> keep = g.visited;
			select({best});
			g.visited = keep;
			centerOn(best->getPosition()->x, best->getPosition()->y);
			return true;
		}
		g.visited.clear();	// all seen: start again
		g.visited.push_back(from->getID());
	}
	note("Your only building.", DIM);
	return true;
}

// Tab with one unit selected: the next closest unit of the same kind (false: not one unit)
static bool nextOfKind()
{
	std::vector<Object *> cur = selected();
	if (cur.size() == 1 && cur[0]->isKindOf(KINDOF_STRUCTURE)) return nextBuilding(cur[0]);
	if (cur.size() != 1 || cur[0]->isKindOf(KINDOF_STRUCTURE)) return false;
	const std::string kind = objName(cur[0]->getTemplate());
	if (std::find(g.visited.begin(), g.visited.end(), cur[0]->getID()) == g.visited.end()) g.visited.push_back(cur[0]->getID());
	Object *next = closestOfKind(kind, cur[0]->getPosition()->x, cur[0]->getPosition()->y, true);
	if (!next) { g.visited.clear(); g.visited.push_back(cur[0]->getID()); next = closestOfKind(kind, cur[0]->getPosition()->x, cur[0]->getPosition()->y, true); }
	if (!next) { note("Your only " + kind + ".", DIM); return true; }
	const std::vector<ObjectID> keep = g.visited;
	select({next});
	g.visited = keep;
	centerOn(next->getPosition()->x, next->getPosition()->y);
	return true;
}

// Space: once what is at the cursor, twice all of that kind on the screen, three times all of that kind
static void spaceKey()
{
	g.spaceCount = (g.spacePress && Term::frame() - g.spacePress < 24) ? g.spaceCount + 1 : 1;
	g.spacePress = Term::frame();
	std::vector<Object *> cur = selected();
	if (g.spaceCount >= 2 && !cur.empty() && !cur[0]->isKindOf(KINDOF_STRUCTURE)) {
		selectKind(objName(cur[0]->getTemplate()), g.spaceCount >= 3);
		return;
	}
	g.spaceCount = 1;
	g.visited.clear();
	selectAtCursor();
}

// a kind's symbol (! @ # ...): once the closest one (Tab: the next), twice all on the screen, three times all
static void symbolKey(const std::string &kind, int k)
{
	g.symCount = (g.symPress && g.symKey == k && Term::frame() - g.symPress < 24) ? g.symCount + 1 : 1;
	g.symPress = Term::frame();
	g.symKey = k;
	if (g.symCount >= 2) { selectKind(kind, g.symCount >= 3); return; }
	g.visited.clear();
	Object *o = closestOfKind(kind, g.curX, g.curY, false);
	if (!o) { note("No " + kind + ".", DIM); return; }
	select({o});
	centerOn(o->getPosition()->x, o->getPosition()->y);
}

// your buildings, by kind (for the list shown when nothing is selected)
static std::vector<Object *> ownBuildings()
{
	std::vector<Object *> out;
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject())
		if (isMine(o) && o->isKindOf(KINDOF_STRUCTURE) && !o->isEffectivelyDead() && o->isSelectable()) out.push_back(o);
	std::sort(out.begin(), out.end(), [](Object *a, Object *b) {
		const bool ha = a->isKindOf(KINDOF_COMMANDCENTER), hb = b->isKindOf(KINDOF_COMMANDCENTER);	// the headquarters first (Q)
		if (ha != hb) return ha;
		const int c = strcmp(a->getTemplate()->getName().str(), b->getTemplate()->getName().str());
		return c != 0 ? c < 0 : a->getID() < b->getID();
	});
	return out;
}

// ------------------------------------------------------------------------------------------------
// keys
// ------------------------------------------------------------------------------------------------
static void key(int k)
{
	if (!g.started) { if (k == KEY_ESC) leave(); return; }
	if (!g.request.empty() && (k == 'a' || k == 'A' || k == 'd' || k == 'D')) {	// (online: someone asks to watch)
		g.requestAnswer = k == 'a' || k == 'A' ? 1 : -1;
		return;
	}
	if (g.ended) {
		if (Term::frame() < g.endFrame + 45) return;	// (keys still pressed for the battle do not choose)
		if (g.naming) {
			std::string &n = g.replayName;
			if (k == KEY_ESC) g.naming = false;
			else if (k == KEY_ENTER) {
				while (!n.empty() && n.back() == ' ') n.pop_back();
				if (n.empty()) return;
				g.saveAs = n;	// copied once the game is over (the recorder finishes the file then)
				leave();
			} else if (k == KEY_BACKSPACE || k == KEY_DELETE) { if (!n.empty()) n.pop_back(); }
			else if (k < 127 && (isalnum(k) || k == ' ' || k == '-' || k == '_') && n.size() < 40) n += (char)k;
			return;
		}
		if (k == KEY_LEFT || k == KEY_RIGHT || k == KEY_TAB || k == KEY_BACKTAB) g.endChoice ^= 1;
		else if (k == KEY_ENTER || k == ' ') { if (g.endChoice == 0) g.naming = true; else leave(); }
		return;
	}
	if (g.menu) {
		if (k == KEY_UP) g.menuSel = (g.menuSel + 2) % 3;
		else if (k == KEY_DOWN || k == KEY_TAB) g.menuSel = (g.menuSel + 1) % 3;
		else if (k == KEY_ESC) { g.menu = false; TheGameLogic->setGamePaused(FALSE); }
		else if (k == KEY_ENTER || k == ' ') {
			TheGameLogic->setGamePaused(FALSE);
			if (g.menuSel == 0) g.menu = false;
			else if (g.menuSel == 1) surrender();
			else leave();
		}
		return;
	}
	const Real step = g.upc, stepY = g.upc * 2;
	switch (k) {
		case KEY_LEFT: g.curX -= step; clampCursor(); return;
		case KEY_RIGHT: g.curX += step; clampCursor(); return;
		case KEY_UP: g.curY += stepY; clampCursor(); return;
		case KEY_DOWN: g.curY -= stepY; clampCursor(); return;
		case 'j': case 'J': g.curX -= step * 8; clampCursor(); return;
		case 'l': case 'L': g.curX += step * 8; clampCursor(); return;
		case 'i': case 'I': g.curY += stepY * 6; clampCursor(); return;
		case 'k': case 'K': g.curY -= stepY * 6; clampCursor(); return;
		case '+': case '=': g.upc = std::max(Real(2), g.upc / 1.5f); clampCursor(); return;
		case '-': g.upc = std::min(Real(80), g.upc * 1.5f); clampCursor(); return;
		case '0': {
			const int cols = mapR() - mapL(), rows = mapRows();
			g.upc = std::max((g.extent.hi.x - g.extent.lo.x) / cols, (g.extent.hi.y - g.extent.lo.y) / (rows * 2));
			g.cx = (g.extent.lo.x + g.extent.hi.x) / 2; g.cy = (g.extent.lo.y + g.extent.hi.y) / 2;
			return;
		}
		case 'h': case 'H': {	// home: the camera on the command center
			for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject())
				if (isMine(o) && o->isKindOf(KINDOF_COMMANDCENTER) && !o->isEffectivelyDead()) { centerOn(o->getPosition()->x, o->getPosition()->y); break; }
			return;
		}
		case 'p': case 'P':
			if (TheNetwork) { note("An online match can't be paused.", DIM); return; }	// (the others play on: lockstep)
			TheGameLogic->setGamePaused(!TheGameLogic->isGamePaused()); return;
		case KEY_TAB: if (!nextOfKind()) cycleOwn(1); return;
		case KEY_BACKTAB: cycleOwn(-1); return;
		case '.': selectSameType(); return;
		case KEY_BACKSPACE: case KEY_DELETE: cancelLastProduction(); return;
		// the map moves, the cursor with it (fn + arrows on a Mac keyboard: page up/down, home, end)
		// the map moves a little, the cursor with it (fn + arrows on a Mac keyboard: page up/down, home, end)
		case KEY_PAGEUP: g.cy += 4 * g.upc; g.curY += 4 * g.upc; clampCursor(); return;
		case KEY_PAGEDOWN: g.cy -= 4 * g.upc; g.curY -= 4 * g.upc; clampCursor(); return;
		case KEY_HOME: g.cx -= 4 * g.upc; g.curX -= 4 * g.upc; clampCursor(); return;
		case KEY_END: g.cx += 4 * g.upc; g.curX += 4 * g.upc; clampCursor(); return;
		case '[': case ']':
			if (g.powers) { if (powersOf(me()).size() > 15) { g.powerPage = 1 - g.powerPage; g.powerFocus = -1; } return; }	// (the powers' second page)
			if (!selected().empty()) {	// the selection's commands: the other page (when it has more than 15)
				Object *owner = NULL;
				const CommandSet *cs = commandSet(owner);
				bool more = false;
				for (int i = 15; cs && i < MAX_COMMANDS_PER_SET; ++i) if (cs->getCommandButton(i)) more = true;
				g.cmdPage = more ? 1 - g.cmdPage : 0;
				return;
			}
			{	// the list of buildings: the previous / next 15
			const int pages = std::max(1, ((int)ownBuildings().size() + 14) / 15);
			g.listPage = ((g.listPage + (k == ']' ? 1 : -1)) % pages + pages) % pages;
			return;
			}
		case '*': g.powers = true; g.powerFocus = -1; return;	// (Esc closes it)
		case 'n': case 'N':	// to where we are being attacked
			if (g.lastAttack) centerOn(g.attackX, g.attackY);
			else note("Nobody has attacked you yet.", DIM);
			return;
		case 'r': case 'R':
			if (g.mode == MODE_PLACE) { g.placeAngle += 1.5707963f; if (g.placeAngle > 6.2831853f) g.placeAngle -= 6.2831853f; return; }
			break;
		case KEY_ESC:
			if (g.steerFrom != INVALID_ID && g.mode == MODE_NONE) { g.steerFrom = INVALID_ID; note("Steering stopped.", DIM); return; }
			if (g.mode != MODE_NONE) { g.mode = MODE_NONE; g.pending = NULL; g.pendingPower = NULL; g_pseudo = 0; note("Cancelled.", DIM); }
			else if (g.powers) g.powers = false;
			else if (!g.sel.empty()) { g.sel.clear(); sendSelection({}); }
			else { g.menu = true; g.menuSel = 0; if (!TheNetwork) TheGameLogic->setGamePaused(TRUE); }
			return;
		case ' ':
			if (g.mode == MODE_BOX) selectBox();
			else if (g.mode == MODE_PLACE || g.mode == MODE_TARGET) placeHere();
			else if (g.mode == MODE_POWER) firePower();
			else spaceKey();
			return;
		case KEY_ENTER:
			if (g.powers && g.mode == MODE_NONE) { if (g.powerFocus >= 0) actPower(g.powerFocus); else note("First choose a power: its letter.", AMBER); return; }
			if (g.mode == MODE_BOX) selectBox();
			else if (g.mode == MODE_PLACE || g.mode == MODE_TARGET) placeHere();
			else if (g.mode == MODE_POWER) firePower();
			else smartOrder();
			return;
		case 'm': case 'M':
			if (g.mode == MODE_BOX) selectBox();
			else { g.mode = MODE_BOX; g.boxX = g.curX; g.boxY = g.curY; note("Box: move the cursor to the other corner, then Space.", G2); }
			return;
		case 'y': case 'Y': g.assigning = true; note("Group: press a digit 1-9 to save the selection.", G2); return;
		default: break;
	}
	if (k > ' ' && k < 127) {	// a kind's symbol: the kind with a unit closest to the cursor (two kinds share one
		std::string kind;		// only when you have taken over another army's units)
		Real best = 1e30f;
		for (auto &sy : g.symbols) {
			if (sy.second != (char32_t)k) continue;
			if (kind.empty()) kind = sy.first;
			if (Object *o = closestOfKind(sy.first, g.curX, g.curY, false)) {
				const Real dx = o->getPosition()->x - g.curX, dy = o->getPosition()->y - g.curY, d = dx * dx + dy * dy;
				if (d < best) { best = d; kind = sy.first; }
			}
		}
		if (!kind.empty()) { symbolKey(kind, k); return; }
	}
	if (k >= '1' && k <= '9') {
		const int n = k - '0';
		if (g.assigning) {
			g.assigning = false;
			g.groups[n] = g.sel;
			note("Group " + std::to_string(n) + " saved.", G2);
			return;
		}
		std::vector<Object *> objs;
		for (ObjectID id : g.groups[n]) if (Object *o = TheGameLogic->findObjectByID(id)) if (isMine(o) && !o->isEffectivelyDead()) objs.push_back(o);
		if (objs.empty()) return;
		const bool again = g.sel == g.groups[n];
		select(objs);
		if (again) centerOn(objs[0]->getPosition()->x, objs[0]->getPosition()->y);	// twice: go there
		return;
	}
	g.assigning = false;
	// the command grid
	if (k < 128) {
		const char *pos = strchr(GRID_KEYS, (char)tolower(k));
		if (!pos || !*pos) return;
		if (g.powers) { usePower((int)(pos - GRID_KEYS) + 15 * g.powerPage); return; }
		if (g.sel.empty() || selected().empty()) {	// nothing selected: the key picks one of your buildings
			std::vector<Object *> list = ownBuildings();
			const size_t i = (size_t)g.listPage * 15 + (size_t)(pos - GRID_KEYS);
			if (i < list.size()) { select({list[i]}); centerOn(list[i]->getPosition()->x, list[i]->getPosition()->y); }
			return;
		}
		Object *owner = NULL;
		const CommandSet *cs = commandSet(owner);
		const int slot = (int)(pos - GRID_KEYS) + 15 * g.cmdPage;
		if (slot >= MAX_COMMANDS_PER_SET) return;	// (the second page has only 3)
		std::vector<Object *> sel = selected();
		if (!sel.empty() && sel[0]->isKindOf(KINDOF_STRUCTURE) && sel[0]->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION)) {
			if (slot == SLOT_CANCELBUILD) cancelBuild(sel[0]);
			return;
		}
		if (slot == REPAIR_SLOT && owner && owner->isKindOf(KINDOF_STRUCTURE) && (!cs || !cs->getCommandButton(slot))) { callRepair(owner); return; }	// (slot: with the page)
		if (owner && !owner->isKindOf(KINDOF_STRUCTURE) && unitCommandName(slot) && (!cs || !cs->getCommandButton(slot))) { unitCommand(slot); return; }
		if (!cs) return;
		const CommandButton *b = cs->getCommandButton(slot);
		if (b) giveCommand(b, owner);
	}
}

// ------------------------------------------------------------------------------------------------
// drawing
// ------------------------------------------------------------------------------------------------
static uint8_t ownerColor(const Object *o)
{
	const Player *p = o->getControllingPlayer();
	if (!p || p == ThePlayerList->getNeutralPlayer()) return 250;
	const Color c = p->getPlayerColor();
	return nearest((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF);
}

static uint8_t darker(uint8_t c)
{
	// a colour of the 6x6x6 cube or a grey, about half as bright
	if (c >= 16 && c < 232) { const int v = c - 16, r = v / 36, gg = (v / 6) % 6, b = v % 6; return rgb6(r / 2, gg / 2, b / 2); }
	if (c >= 232) return (uint8_t)(232 + (c - 232) / 2);
	return c;
}

// words wrapped to lines of at most w characters (at most maxLines; a word too long is cut)
static std::vector<std::string> wrapWords(const std::string &text, int w, int maxLines)
{
	std::vector<std::string> lines;
	std::string cur, word;
	std::istringstream in(text);
	while (in >> word) {
		if ((int)word.size() > w) word = word.substr(0, w);
		if (cur.empty()) cur = word;
		else if ((int)(cur.size() + 1 + word.size()) <= w) cur += " " + word;
		else { lines.push_back(cur); cur = word; }
	}
	if (!cur.empty()) lines.push_back(cur);
	if ((int)lines.size() > maxLines) {	// too many lines: the last one shows what is left, shortened
		std::string rest;
		for (size_t i = maxLines - 1; i < lines.size(); ++i) rest += (rest.empty() ? "" : " ") + lines[i];
		lines.resize(maxLines);
		lines.back() = rest.size() > (size_t)w ? rest.substr(0, w) : rest;
	}
	return lines;
}

// each kind of unit's mark on the map, the same in every game and for every player (the manual lists
// them): the equivalent units of the three armies share one, the most common units have the easiest.
// The typeable ones are also the key that picks your units of that kind; the last four have no key.
static char32_t fixedSymbol(const ThingTemplate *t)
{
	static const std::map<std::string, char32_t> SYM = [] {
		struct Row { char32_t s; const char *west, *east, *resistance; };
		static const Row ROWS[] = {
			{U'!', "WestDozer", "EastDozer", "ResistanceWorker"},
			{U'@', "WestTrooper", "EastConscript", "ResistanceRebel"},
			{U'#', "WestTank", "EastTank", "ResistanceLightTank"},
			{U'%', "WestMissileTrooper", "EastTankHunter", "ResistanceRPG"},
			{U'^', "WestSkyguard", "EastFlakTruck", "ResistanceQuadAA"},
			{U'&', "WestArtillery", "EastRocketArtillery", "ResistanceRocketTruck"},
			{U'(', "WestHeavyTank", "EastHeavyTank", "ResistanceMortar"},
			{U')', "WestTroopCarrier", "EastTroopTruck", "ResistanceBattleBus"},
			{U'_', "WestScout", "EastBurner", "ResistanceTechnical"},
			{U'?', "WestEngineer", "EastEngineer", "ResistanceSaboteur"},
			{U'>', "WestGunship", "EastHelix", "ResistanceBuggy"},
			{U'<', "WestPainter", "EastHacker", "ResistanceLauncher"},
			{U';', "WestMicrowaveTank", "EastFlameTank", "ResistanceToxinTruck"},
			{U':', "WestAegis", "EastGatlingTank", "ResistanceBike"},
			{U'\'', "WestInterceptor", "EastFighter", "ResistanceFanatic"},
			{U'"', "WestMarksman", "EastInfiltrator", "ResistanceSharpshooter"},
			{U'|', "WestBomber", "EastBomber", "ResistanceBombTruck"},
			{U'\\', "WestDisruptor", "EastJammer", "ResistanceHijacker"},
			{U'/', "WestCommando", "EastCommissar", "ResistancePhantom"},
			{U'{', "WestSentry", "EastListeningPost", "ResistanceRadarVan"},
			{U'}', "WestTransportHeli", "EastCrawler", "ResistanceBomber"},
			{U'~', "WestTalon", "EastFireWall", "ResistanceMob"},
			{U',', "WestStratos", "EastHowitzer", NULL},
			{U'`', "WestShadow", "EastInferno", NULL},
			{U'¢', "WestSupplyTruck", "EastSupplyTruck", "ResistanceSiteCrew"},
			{U'£', "WestSupplyHeli", NULL, NULL},
			{U'±', "WestAmbulance", "EastHazmat", NULL},
			{U'°', "WestPilot", "EastPilot", NULL},
		};
		std::map<std::string, char32_t> m;
		for (const Row &r : ROWS) for (const char *n : {r.west, r.east, r.resistance}) if (n) m[n] = r.s;
		return m;
	}();
	if (!t) return 0;
	auto it = SYM.find(t->getName().str());
	return it == SYM.end() ? 0 : it->second;
}

// a unit's mark on the map: its kind's fixed symbol; any other kind (a civilian's, say) a Greek letter,
// no two kinds the same, kept for the whole game
static char32_t unitSymbol(const Object *o)
{
	const std::string kind = objName(o->getTemplate());
	if (const char32_t s = fixedSymbol(o->getTemplate())) {
		if (isMine(o)) g.symbols[kind] = s;	// (the list on the right, and its key)
		return s;
	}
	auto ot = g.others.find(kind);
	if (ot != g.others.end()) return ot->second;
	static const char32_t OTHERS[] = U"αβγδεζηθκλμνξπρστφχψωΓΔΘΛΞΠΣΦΨΩ";
	const size_t i = g.others.size();
	const char32_t c = i < sizeof(OTHERS) / sizeof(OTHERS[0]) - 1 ? OTHERS[i] : U'•';
	g.others[kind] = c;
	return c;
}

// a building's shade of its team's colour: each kind of building a little lighter or darker
static uint8_t buildingShade(const Object *o)
{
	const Player *p = o->getControllingPlayer();
	if (!p || p == ThePlayerList->getNeutralPlayer()) return 245;
	const Color c = p->getPlayerColor();
	unsigned h = 0;
	for (const char *n = o->getTemplate()->getName().str(); *n; ++n) h = h * 31 + (unsigned char)*n;
	static const float SHADE[6] = {1.0f, 0.72f, 1.25f, 0.55f, 0.86f, 1.12f};
	const float f = SHADE[h % 6];
	auto ch = [&](int v) { const float x = v * f + (f > 1 ? (f - 1) * 120 : 0); return std::max(0, std::min(255, (int)x)); };
	return nearest(ch((c >> 16) & 0xFF), ch((c >> 8) & 0xFF), ch(c & 0xFF));
}

// dark or light text, whichever reads on this background
static uint8_t textOn(uint8_t bg)
{
	int r = 0, gg = 0, b = 0;
	if (bg >= 16 && bg < 232) { const int v = bg - 16; r = v / 36 * 51; gg = (v / 6) % 6 * 51; b = v % 6 * 51; }
	else if (bg >= 232) r = gg = b = 8 + (bg - 232) * 10;
	return (r * 3 + gg * 6 + b) / 10 > 120 ? 16 : 231;
}

// the lists beside the map: your buildings (left) and units (right), by kind, with how many
static void drawSideLists()
{
	if (!sideLists()) return;
	const int rows = mapRows(), W = width();
	std::map<std::string, int> blds, units;
	bool hqs[1] = {false};
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
		if (!isMine(o) || o->isEffectivelyDead() || o->isKindOf(KINDOF_PROJECTILE) || !o->isSelectable()) continue;
		const std::string n = objName(o->getTemplate());
		if (o->isKindOf(KINDOF_STRUCTURE)) blds[n]++;
		else {
			units[n]++;
			unitSymbol(o);	// (each kind of yours has its key)
		}
	}
	(void)hqs;
	// text over the map (the map shows behind it)
	auto over = [&](int x, int y, const std::string &t, uint8_t fg, uint8_t attr) {
		for (size_t i = 0; i < t.size() && x + (int)i < W; ++i) {
			const Cell *u = cellAt(x + (int)i, y);
			put(x + (int)i, y, (char32_t)(unsigned char)t[i], fg, u ? u->bg : BG, attr);
		}
	};
	// buildings on the left: name, then the count on the right
	{
		const int n = std::min((int)blds.size(), rows);
		int y = 1 + std::max(0, (rows - n) / 2);
		for (auto it = blds.begin(); it != blds.end() && y <= rows; ++it, ++y) {
			const bool hq = it->first.size() && it->first == upper(it->first);
			std::string name = it->first.substr(0, LIST_W - 5);
			over(1, y, name, G1, hq ? BOLD : NORMAL);
			const std::string c = std::to_string(it->second);
			over(LIST_W - 1 - (int)c.size(), y, c, G1, BOLD);
		}
	}
	// units on the right: symbol, count on the left, then the name
	{
		const int n = std::min((int)units.size(), rows);
		int y = 1 + std::max(0, (rows - n) / 2);
		size_t longest = 0;	// the table ends one column from the right edge (as the buildings start one from the left)
		for (auto &u : units) longest = std::max(longest, std::min(u.first.size(), (size_t)LIST_W - 7));
		const int x0 = W - 1 - 6 - (int)longest;
		for (auto it = units.begin(); it != units.end() && y <= rows; ++it, ++y) {
			if (g.symbols.count(it->first)) { const Cell *u = cellAt(x0, y); put(x0, y, g.symbols[it->first], G1, u ? u->bg : BG, BOLD); }
			const std::string c = std::to_string(it->second);
			over(x0 + 5 - (int)c.size(), y, c, G1, BOLD);
			over(x0 + 6, y, it->first.substr(0, LIST_W - 7), G1, NORMAL);
		}
	}
}

// ------------------------------------------------------------------------------------------------
// the map, drawn like a radar screen: black, thin lines of braille dots (2 x 4 dots per cell)
// ------------------------------------------------------------------------------------------------
static const uint8_t MAPBG = 16;	// black
// the colours: seen now / under the fog of war (seen before)
static const uint8_t C_GRID = 235, C_EDGE = 255;
static const uint8_t C_CONTOUR = 22, C_CONTOUR_FOG = 236;
static const uint8_t C_CLIFF = 94, C_CLIFF_FOG = 237;
static const uint8_t C_BANK = 31, C_BANK_FOG = 18, C_WATER = 24, C_WATER_FOG = 17;
static const uint8_t C_ROAD = 243, C_ROAD_FOG = 238, C_BRIDGE = 252, C_BRIDGE_FOG = 240;
// what is drawn over what (higher wins a cell)
enum { L_GRID = 1, L_CONTOUR, L_FILL, L_BANK, L_ROAD, L_BRIDGE, L_BUILDING, L_EDGE, L_HEADING, L_OVERLAY };

static struct Canvas {
	int W = 0, H = 0;	// cells
	std::vector<uint8_t> bits, col, pri, shroud;	// per cell; shroud: 0 seen, 1 fogged, 2 never seen
	void reset(int w, int h)
	{
		W = w; H = h;
		bits.assign((size_t)w * h, 0); col.assign((size_t)w * h, 0); pri.assign((size_t)w * h, 0); shroud.assign((size_t)w * h, 0);
	}
	// one dot; under the fog (static things): its fog colour, never seen: not drawn
	void dot(int px, int py, uint8_t c, uint8_t p, int fogColor = -1)
	{
		if (px < 0 || py < 0 || px >= W * 2 || py >= H * 4) return;
		const size_t i = (size_t)(py / 4) * W + px / 2;
		if (fogColor >= 0) {
			if (shroud[i] == 2) return;
			if (shroud[i] == 1) c = (uint8_t)fogColor;
		}
		if (p < pri[i]) return;
		if (p > pri[i]) { bits[i] = 0; pri[i] = p; }
		static const uint8_t BIT[2][4] = {{0x01, 0x02, 0x04, 0x40}, {0x08, 0x10, 0x20, 0x80}};
		col[i] = c;
		bits[i] |= BIT[px & 1][py & 3];
	}
} g_cv;

// world -> dots (fractional)
static void toDot(Real wx, Real wy, float &px, float &py)
{
	const int cols = mapR() - mapL(), rows = mapRows();
	px = ((wx - g.cx) / g.upc + cols / 2.0f) * 2;
	py = ((g.cy - wy) / (g.upc * 2) + rows / 2.0f) * 4;
}
static void dotToWorld(int px, int py, Real &wx, Real &wy)
{
	const int cols = mapR() - mapL(), rows = mapRows();
	wx = g.cx + ((px + 0.5f) / 2 - cols / 2.0f) * g.upc;
	wy = g.cy - ((py + 0.5f) / 4 - rows / 2.0f) * g.upc * 2;
}
// a line of dots between two world points; dash: draw 1 dot in every dash (0: all)
static void worldLine(Real ax, Real ay, Real bx, Real by, uint8_t c, uint8_t p, int fogColor = -1, int dash = 0)
{
	float x0, y0, x1, y1;
	toDot(ax, ay, x0, y0);
	toDot(bx, by, x1, y1);
	const float W = g_cv.W * 2.0f, H = g_cv.H * 4.0f;
	if ((x0 < 0 && x1 < 0) || (y0 < 0 && y1 < 0) || (x0 >= W && x1 >= W) || (y0 >= H && y1 >= H)) return;
	const int n = std::min(6000, (int)std::ceil(std::max(std::fabs(x1 - x0), std::fabs(y1 - y0))));
	for (int i = 0; i <= n; ++i) {
		if (dash > 1 && i % dash) continue;
		const float t = n ? (float)i / n : 0;
		g_cv.dot((int)floorf(x0 + (x1 - x0) * t), (int)floorf(y0 + (y1 - y0) * t), c, p, fogColor);
	}
}
static void worldCircle(Real x, Real y, Real r, uint8_t c, uint8_t p, int fogColor = -1, int dash = 0)
{
	const int n = std::max(12, std::min(256, (int)(r / g.upc * 8)));
	for (int a = 0; a < n; ++a) {
		const float a0 = a * 6.2831853f / n, a1 = (a + 1) * 6.2831853f / n;
		if (dash > 1 && a % dash) continue;
		worldLine(x + r * cosf(a0), y + r * sinf(a0), x + r * cosf(a1), y + r * sinf(a1), c, p, fogColor);
	}
}
static void worldRect(Real x0, Real y0, Real x1, Real y1, uint8_t c, uint8_t p, int fogColor = -1, int dash = 0)
{
	worldLine(x0, y0, x1, y0, c, p, fogColor, dash); worldLine(x1, y0, x1, y1, c, p, fogColor, dash);
	worldLine(x1, y1, x0, y1, c, p, fogColor, dash); worldLine(x0, y1, x0, y0, c, p, fogColor, dash);
}
static bool isBraille(char32_t ch) { return ch >= 0x2800 && ch <= 0x28FF; }
// a cell with nothing written in it (empty, or only dots)
static bool freeCell(int x, int y) { const Cell *u = cellAt(x, y); return u && (u->ch == U' ' || isBraille(u->ch)); }

// the map's lines, made once when the game starts: height lines (hills), ridges, water, roads, bridges
static struct MapLines {
	struct Seg { float ax, ay, bx, by; };
	std::vector<Seg> contours;
	std::vector<std::vector<Seg>> water, roads, bridges, rails;	// outlines / lines
	int look = 0, weather = 0;	// the map's look (0 green, 1 desert, 2 snow, 3 city) and weather (0 clear, 1 rain, 2 snow): its "Look_a_b" waypoint
	std::vector<uint8_t> wet, cliff;	// per height-map cell (g.gridW x g.gridH)
} g_lines;

static void buildGameTerrain()
{
	g.terrain.clear();
	g_lines = MapLines();
	WorldHeightMap *map = TheTerrainVisual ? TheTerrainVisual->getLogicHeightMap() : NULL;
	TheTerrainLogic->getExtent(&g.extent);
	if (!map) return;
	g.gridW = map->getXExtent();
	g.gridH = map->getYExtent();
	g.border = map->getBorderSizeInline();
	const int W = g.gridW, H = g.gridH;
	auto wx = [&](float gx) { return (gx - g.border) * MAP_XY_FACTOR; };
	// water and ridge cells
	g_lines.wet.assign((size_t)W * H, 0);
	g_lines.cliff.assign((size_t)W * H, 0);
	for (int y = 0; y < H; ++y)
		for (int x = 0; x < W; ++x) {
			g_lines.cliff[(size_t)y * W + x] = x < W - 1 && y < H - 1 && map->getCliffState(x, y);
			g_lines.wet[(size_t)y * W + x] = TheTerrainLogic->isUnderwater(wx(x + 0.5f), wx(y + 0.5f));
		}
	// height lines: the most common height is the plain; a line every 8 steps above it
	std::vector<int> count(256, 0);
	for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) count[map->getHeight(x, y)]++;
	const int plain = (int)(std::max_element(count.begin(), count.end()) - count.begin());
	for (int level = plain + 5; level < 256; level += 8) {
		const float L = level;
		for (int y = 0; y + 1 < H; ++y)
			for (int x = 0; x + 1 < W; ++x) {
				const float h00 = map->getHeight(x, y), h10 = map->getHeight(x + 1, y), h01 = map->getHeight(x, y + 1), h11 = map->getHeight(x + 1, y + 1);
				const int k = (h00 >= L) | (h10 >= L) << 1 | (h11 >= L) << 2 | (h01 >= L) << 3;
				if (k == 0 || k == 15) continue;
				// where the level crosses each edge (bottom, right, top, left)
				auto at = [&](float a, float b) { return (L - a) / (b - a); };
				const float ex[4] = {x + at(h00, h10), (float)x + 1, x + at(h01, h11), (float)x};
				const float ey[4] = {(float)y, y + at(h10, h11), (float)y + 1, y + at(h00, h01)};
				static const int8_t SEGS[16][4] = {{-1}, {3, 0, -1}, {0, 1, -1}, {3, 1, -1}, {1, 2, -1}, {3, 0, 1, 2}, {0, 2, -1}, {3, 2, -1},
					{2, 3, -1}, {0, 2, -1}, {0, 1, 2, 3}, {1, 2, -1}, {1, 3, -1}, {0, 1, -1}, {3, 0, -1}, {-1}};
				for (int s = 0; s < 4 && SEGS[k][s] >= 0; s += 2) {
					const int a = SEGS[k][s], b = SEGS[k][s + 1];
					g_lines.contours.push_back({wx(ex[a]), wx(ey[a]), wx(ex[b]), wx(ey[b])});
				}
			}
	}
	// the map's areas: water (its banks), roads, bridges
	for (PolygonTrigger *t = PolygonTrigger::getFirstPolygonTrigger(); t; t = t->getNext()) {
		const int n = t->getNumPoints();
		if (n < 2) continue;
		const std::string name = t->getTriggerName().str();
		std::vector<MapLines::Seg> segs;
		const bool closed = t->isWaterArea() || name.rfind("Bridge", 0) == 0;	// (a railway's loop: its first point again at the end)
		for (int i = 0; i + 1 < n + (closed ? 1 : 0); ++i) {
			const ICoord3D *a = t->getPoint(i), *b = t->getPoint((i + 1) % n);
			segs.push_back({(float)a->x, (float)a->y, (float)b->x, (float)b->y});
		}
		if (name.rfind("Rail", 0) == 0) { g_lines.rails.push_back(segs); continue; }
		if (t->isWaterArea()) {	// only the shore: not the sea's seams between its pieces, nor its edges out past the map
			std::vector<MapLines::Seg> shore;
			for (const auto &sg : segs) {
				const float mx = (sg.ax + sg.bx) / 2, my = (sg.ay + sg.by) / 2, dx = sg.bx - sg.ax, dy = sg.by - sg.ay, l = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
				if (mx < g.extent.lo.x || my < g.extent.lo.y || mx > g.extent.hi.x || my > g.extent.hi.y) continue;
				const bool wa = TheTerrainLogic->isUnderwater(mx - dy / l * 15, my + dx / l * 15), wb = TheTerrainLogic->isUnderwater(mx + dy / l * 15, my - dx / l * 15);
				if (wa && wb) continue;
				shore.push_back(sg);
			}
			g_lines.water.push_back(shore);
		}
		else if (name.rfind("Road", 0) == 0) g_lines.roads.push_back(segs);
		else if (name.rfind("Bridge", 0) == 0) g_lines.bridges.push_back(segs);
	}
	for (Waypoint *w = TheTerrainLogic->getFirstWaypoint(); w; w = w->getNext()) {
		int a = 0, b = 0;
		if (w->getName().startsWith("Look_") && sscanf(w->getName().str(), "Look_%d_%d", &a, &b) == 2) { g_lines.look = a; g_lines.weather = b; }
	}
}

static bool gridFlag(const std::vector<uint8_t> &v, Real wx, Real wy)
{
	const int gx = (int)floorf(wx / MAP_XY_FACTOR) + g.border, gy = (int)floorf(wy / MAP_XY_FACTOR) + g.border;
	if (v.empty() || gx < 0 || gy < 0 || gx >= g.gridW || gy >= g.gridH) return false;
	return v[(size_t)gy * g.gridW + gx] != 0;
}

// the ground: grid, height lines, ridges, water, roads, bridges, the map's edge
static void drawGround()
{
	const int L = mapL(), R = mapR(), rows = mapRows(), cols = R - L;
	g_cv.reset(cols, rows);
	for (int sy = 1; sy <= rows; ++sy)
		for (int sx = L; sx < R; ++sx) {
			Real wx, wy;
			toWorld(sx, sy, wx, wy);
			const bool out = wx < g.extent.lo.x || wy < g.extent.lo.y || wx > g.extent.hi.x || wy > g.extent.hi.y;
			const bool reveal = g_replayView || getenv("PORT_REVEAL") != NULL;	// (a replay, and tests: the whole map's ground)
			const CellShroudStatus s = out ? CELLSHROUD_SHROUDED : reveal ? CELLSHROUD_CLEAR : shroudAt(wx, wy);
			g_cv.shroud[(size_t)(sy - 1) * cols + (sx - L)] = s == CELLSHROUD_SHROUDED ? 2 : s == CELLSHROUD_FOGGED ? 1 : 0;
		}
	// a faint grid every 200 (always shown: it gives the distances)
	const Real step = 200;
	for (Real x = ceilf(g.extent.lo.x / step) * step; x <= g.extent.hi.x; x += step) worldLine(x, g.extent.lo.y, x, g.extent.hi.y, C_GRID, L_GRID, -1, 3);
	for (Real y = ceilf(g.extent.lo.y / step) * step; y <= g.extent.hi.y; y += step) worldLine(g.extent.lo.x, y, g.extent.hi.x, y, C_GRID, L_GRID, -1, 3);
	// the map's look: its hills' colour (green land, desert, snow, city)
	static const uint8_t CONTOUR[4] = {C_CONTOUR, 136, 250, 242};
	const uint8_t cc = CONTOUR[std::max(0, std::min(3, g_lines.look))];
	for (const auto &s : g_lines.contours) worldLine(s.ax, s.ay, s.bx, s.by, cc, L_CONTOUR, C_CONTOUR_FOG);
	// ridges hatched, water dotted
	for (int py = 0; py < rows * 4; ++py)
		for (int px = 0; px < cols * 2; ++px) {
			const bool hatch = (px + py) % 3 == 0, ripple = py % 4 == 1 && (px + (py / 4) * 2) % 4 == 0;
			if (!hatch && !ripple) continue;
			Real wx, wy;
			dotToWorld(px, py, wx, wy);
			if (hatch && gridFlag(g_lines.cliff, wx, wy)) g_cv.dot(px, py, C_CLIFF, L_FILL, C_CLIFF_FOG);
			else if (ripple && gridFlag(g_lines.wet, wx, wy)) g_cv.dot(px, py, C_WATER, L_FILL, C_WATER_FOG);
		}
	for (const auto &w : g_lines.water) for (const auto &s : w) worldLine(s.ax, s.ay, s.bx, s.by, C_BANK, L_BANK, C_BANK_FOG);
	for (const auto &r : g_lines.roads) for (const auto &s : r) worldLine(s.ax, s.ay, s.bx, s.by, g_lines.look == 3 ? (uint8_t)248 : C_ROAD, L_ROAD, C_ROAD_FOG, 2);
	for (const auto &r : g_lines.rails) for (const auto &s : r) worldLine(s.ax, s.ay, s.bx, s.by, 174, L_ROAD, C_ROAD_FOG);	// the railway: a solid rust-red line
	for (const auto &b : g_lines.bridges) for (const auto &s : b) worldLine(s.ax, s.ay, s.bx, s.by, C_BRIDGE, L_BRIDGE, C_BRIDGE_FOG);
	// the edge of the map: a thin white line
	worldRect(g.extent.lo.x, g.extent.lo.y, g.extent.hi.x, g.extent.hi.y, C_EDGE, L_EDGE);
}

// the dots onto the screen (cells with words in them are written after)
static void flushCanvas()
{
	const int L = mapL();
	for (int y = 0; y < g_cv.H; ++y)
		for (int x = 0; x < g_cv.W; ++x) {
			const size_t i = (size_t)y * g_cv.W + x;
			put(L + x, 1 + y, g_cv.bits[i] ? (char32_t)(0x2800 + g_cv.bits[i]) : U' ', g_cv.col[i], MAPBG);
		}
}

static bool isOil(const Object *o) { return o->getTemplate()->getName() == "OilDerrick"; }
// how full a supply pile still is (1 full .. 0 used up)
static Real supplyLeft(const Object *o)
{
	static const NameKeyType key = NAMEKEY("SupplyWarehouseDockUpdate");
	for (BehaviorModule **m = o->getBehaviorModules(); m && *m; ++m)
		if ((*m)->getModuleNameKey() == key) {
			const int boxes = static_cast<SupplyWarehouseDockUpdate *>(*m)->getBoxesStored();
			int &most = g.supplyMax[o->getID()];
			most = std::max(most, boxes);
			return most > 0 ? (Real)boxes / most : 0;
		}
	return 1;
}
// gold when full, fading to grey as it is used up
static uint8_t supplyColor(Real f)
{
	return f > 0.8f ? 220 : f > 0.6f ? 178 : f > 0.4f ? 143 : f > 0.2f ? 246 : 242;
}

// where units come out of a building: a gap in that side of its outline, an arrow head in the gap
struct ExitMark { int x, y; char32_t ch; uint8_t color; };
static std::vector<ExitMark> g_exits;
static int exitSide(Real angle)	// 0 east, 1 west, 2 north, 3 south
{
	const Real dx = cosf(angle), dy = sinf(angle);
	return fabsf(dx) > fabsf(dy) ? (dx > 0 ? 0 : 1) : (dy > 0 ? 2 : 3);
}
static void exitArrow(Real x, Real y, Real r, Real r2, Real angle, uint8_t color)
{
	static const char32_t HEAD[4] = {U'>', U'<', U'^', U'v'};
	const int side = exitSide(angle);
	const Real ex = side == 0 ? x + r : side == 1 ? x - r : x, ey = side == 2 ? y + r2 : side == 3 ? y - r2 : y;
	int sx, sy;
	toScreen(ex, ey, sx, sy);
	g_exits.push_back({sx, sy, HEAD[side], color});
}
// a building's outline; exit (-1: none): the side with a gap (where its units come out)
static void buildingOutline(Real x, Real y, Real r, Real r2, uint8_t color, int dash, int exit)
{
	const Real gx = std::min(r * 0.45f, g.upc * 1.6f), gy = std::min(r2 * 0.45f, g.upc * 3.2f);	// (half the gap: about a cell)
	auto side = [&](int s, Real ax, Real ay, Real bx, Real by, bool vertical) {
		if (s != exit) { worldLine(ax, ay, bx, by, color, L_BUILDING, -1, dash); return; }
		if (vertical) { worldLine(ax, ay, ax, y - gy, color, L_BUILDING, -1, dash); worldLine(ax, y + gy, bx, by, color, L_BUILDING, -1, dash); }
		else { worldLine(ax, ay, x - gx, ay, color, L_BUILDING, -1, dash); worldLine(x + gx, ay, bx, by, color, L_BUILDING, -1, dash); }
	};
	side(3, x - r, y - r2, x + r, y - r2, false);
	side(2, x - r, y + r2, x + r, y + r2, false);
	side(1, x - r, y - r2, x - r, y + r2, true);
	side(0, x + r, y - r2, x + r, y + r2, true);
}

// shots: shells and rockets fly as dots; bullets (no shell object) as a dot from the shooter to its
// target just after each shot; a ring where a shell lands
struct Boom { Real x, y; unsigned frame; };
static std::vector<Boom> g_booms;
static std::map<ObjectID, Coord3D> g_shells;	// the shells in the air last time (where they are)
static void drawShots()
{
	std::map<ObjectID, Coord3D> now;
	const UnsignedInt frame = TheGameLogic->getFrame();
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
		if (o->isKindOf(KINDOF_PROJECTILE)) {
			now[o->getID()] = *o->getPosition();
			if (!visible(o)) continue;
			float px, py;
			toDot(o->getPosition()->x, o->getPosition()->y, px, py);
			g_cv.dot((int)floorf(px), (int)floorf(py), 229, L_OVERLAY);
			if (const PhysicsBehavior *ph = o->getPhysics()) {	// a short trail behind it
				const Coord3D *v = ph->getVelocity();
				const Real l = sqrtf(v->x * v->x + v->y * v->y);
				if (l > 0.01f) {
					float qx, qy;
					toDot(o->getPosition()->x - v->x / l * g.upc * 0.8f, o->getPosition()->y - v->y / l * g.upc * 0.8f, qx, qy);
					g_cv.dot((int)floorf(qx), (int)floorf(qy), 179, L_OVERLAY);
				}
			}
			continue;
		}
		if (o->isEffectivelyDead() || !visible(o)) continue;
		const UnsignedInt shot = o->getLastShotFiredFrame();
		if (!shot || frame < shot || frame - shot > 5) continue;
		const Weapon *w = o->getCurrentWeapon();
		if (!w || !w->getTemplate() || w->getTemplate()->getProjectileTemplate()) continue;	// (shells are drawn themselves)
		const AIUpdateInterface *ai = o->getAIUpdateInterface();
		const Object *victim = ai ? ai->getCurrentVictim() : NULL;
		const Coord3D *to = victim ? victim->getPosition() : ai ? ai->getCurrentVictimPos() : NULL;
		if (!to) continue;
		const Real t = (frame - shot + 1) / 6.0f;
		const Coord3D *from = o->getPosition();
		float px, py;
		toDot(from->x + (to->x - from->x) * t, from->y + (to->y - from->y) * t, px, py);
		g_cv.dot((int)floorf(px), (int)floorf(py), 230, L_OVERLAY);
	}
	for (auto &sh : g_shells)	// a shell that is gone has landed
		if (!now.count(sh.first)) {
			const CellShroudStatus st = shroudAt(sh.second.x, sh.second.y);
			if (st == CELLSHROUD_CLEAR) g_booms.push_back({sh.second.x, sh.second.y, Term::frame()});
		}
	g_shells.swap(now);
	for (auto it = g_booms.begin(); it != g_booms.end();) {
		const unsigned age = Term::frame() - it->frame;
		if (age > 12) { it = g_booms.erase(it); continue; }
		worldCircle(it->x, it->y, 3 + age * 2.5f, age < 4 ? 226 : age < 8 ? 208 : 130, L_OVERLAY, -1, age > 6 ? 2 : 0);
		++it;
	}
}

static void drawMap()
{
	g_exits.clear();
	const int L = mapL(), R = mapR(), rows = mapRows();
	drawGround();
	std::vector<ObjectID> sel = g.sel;
	auto onMap = [&](int x, int y) { return x >= L && x < R && y >= 1 && y <= rows; };
	struct Label { const Object *o; int x0, y0, x1, y1; uint8_t color; bool isSel; };
	std::vector<Label> labels;
	std::vector<Object *> units;
	// buildings: their outlines (in the dots); units: a line the way they face, longer when moving
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
		const bool structure = o->isKindOf(KINDOF_STRUCTURE);
		if (o->isEffectivelyDead() && !structure) continue;
		if (!visible(o)) continue;
		if (o->getContainedBy() && !o->getContainedBy()->isKindOf(KINDOF_PARACHUTE)) continue;	// (inside a transport, a building, a tank's add-on slot)
		const Coord3D *pos = o->getPosition();
		const bool isSel = std::find(sel.begin(), sel.end(), o->getID()) != sel.end();
		uint8_t color = structure ? buildingShade(o) : ownerColor(o);
		if (healthOf(o) < 0.35f) color = darker(color);
		if (o->getTemplate()->getName() == "CivilianBridge") {	// a bridge (already drawn): only its health, when hurt
			if (healthOf(o) < 0.999f) {
				int x0, y0, x1, y1;
				toScreen(pos->x - 12, pos->y + 6, x0, y0);
				toScreen(pos->x + 12, pos->y - 6, x1, y1);
				labels.push_back({o, x0, y0, x1, y1, 250, isSel});
			}
			continue;
		}
		if (structure) {
			Real r = o->getGeometryInfo().getMajorRadius();
			Real r2 = o->getGeometryInfo().getMinorRadius() > 0 ? o->getGeometryInfo().getMinorRadius() : r;
			if (fabsf(sinf(o->getOrientation())) > 0.7f) std::swap(r, r2);	// (turned a quarter)
			const bool building = o->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION);
			if (isOil(o)) color = 220;	// oil: money, in gold
			if (o->isKindOf(KINDOF_SUPPLY_SOURCE)) {
				const Real f = supplyLeft(o);
				if (f > 0) worldCircle(pos->x, pos->y, std::max(r, g.upc), supplyColor(f), L_BUILDING);
				else worldCircle(pos->x, pos->y, std::max(r, g.upc), 238, L_BUILDING, -1, 3);	// used up: a faint dotted ring
			}
			else if (o->isEffectivelyDead()) worldRect(pos->x - r, pos->y - r2, pos->x + r, pos->y + r2, 239, L_BUILDING, -1, 3);
			else {
				int exit = -1;
				if (!building && isMine(o) && templateExits(o->getTemplate())) {	// a factory: the side its units come out of
					ExitInterface *ex = o->getObjectExitInterface();
					Coord3D rp;
					if (ex && ex->getNaturalRallyPoint(rp, FALSE)) {
						const Real ang = atan2f(rp.y - pos->y, rp.x - pos->x);
						exit = exitSide(ang);
						exitArrow(pos->x, pos->y, r, r2, ang, isSel ? 255 : color);
					}
				}
				buildingOutline(pos->x, pos->y, r, r2, isSel ? 255 : color, building ? 2 : 0, exit);
				if (building) {	// being built: a line across it, as high as it is done
					const Real f = o->getConstructionPercent() / 100.0f, y = pos->y - r2 + 2 * r2 * f;
					worldLine(pos->x - r, y, pos->x + r, y, color, L_BUILDING);
				}
			}
			int x0, y0, x1, y1;
			toScreen(pos->x - r, pos->y + r2, x0, y0);
			toScreen(pos->x + r, pos->y - r2, x1, y1);
			labels.push_back({o, x0, y0, x1, y1, color, isSel});
			continue;
		}
		units.push_back(o);
		if (o->isKindOf(KINDOF_PROJECTILE) || o->isKindOf(KINDOF_SHRUBBERY) || o->isKindOf(KINDOF_MINE) || o->isKindOf(KINDOF_CRATE) || o->isKindOf(KINDOF_PARACHUTE) ||
			(!o->isSelectable() && !o->isKindOf(KINDOF_AIRCRAFT))) continue;
		const PhysicsBehavior *ph = o->getPhysics();
		const bool moving = ph && ph->getVelocityMagnitude() > 0.2f;
		const Real a = o->getOrientation(), len = g.upc * (moving ? 4.5f : 2.5f);
		int sx, sy;
		toScreen(pos->x, pos->y, sx, sy);
		float px, py;
		toDot(pos->x, pos->y, px, py);
		const int n = (int)(len / g.upc * 2) + 1;
		for (int i = 1; i <= n; ++i) {	// (not in the unit's own cell: its mark is there)
			const Real t = len * i / n;
			float qx, qy;
			toDot(pos->x + t * cosf(a), pos->y + t * sinf(a), qx, qy);
			const int dx = (int)floorf(qx), dy = (int)floorf(qy);
			if (L + dx / 2 == sx && 1 + dy / 4 == sy) continue;
			g_cv.dot(dx, dy, color, L_HEADING);
		}
	}
	// a building being placed: its footprint, green where it may go, red where not
	if (g.mode == MODE_PLACE && g.pending && g.pending->getThingTemplate()) {
		const ThingTemplate *t = g.pending->getThingTemplate();
		std::vector<Object *> objs = selected();
		Object *dozer = firstOf(objs, KINDOF_DOZER);
		const Coord3D pos = cursorPos();
		const LegalBuildCode lbc = dozer ? TheBuildAssistant->isLocationLegalToBuild(&pos, t, g.placeAngle,
			BuildAssistant::TERRAIN_RESTRICTIONS | BuildAssistant::NO_OBJECT_OVERLAP | BuildAssistant::SHROUD_REVEALED | BuildAssistant::IGNORE_STEALTHED,
			dozer, NULL) : LBC_GENERIC_FAILURE;
		Real r = t->getTemplateGeometryInfo().getMajorRadius();
		Real r2 = t->getTemplateGeometryInfo().getMinorRadius() > 0 ? t->getTemplateGeometryInfo().getMinorRadius() : r;
		if (fabsf(sinf(g.placeAngle)) > 0.7f) std::swap(r, r2);	// (turned a quarter)
		if (templateExits(t)) exitArrow(pos.x, pos.y, r, r2, g.placeAngle, lbc == LBC_OK ? G1 : 196);
		float ax, ay, bx, by;
		toDot(pos.x - r, pos.y + r2, ax, ay);
		toDot(pos.x + r, pos.y - r2, bx, by);
		for (int py = (int)ay; py <= (int)by; ++py)
			for (int px = (int)ax; px <= (int)bx; ++px)
				if ((px + py) % 2 == 0 || py == (int)ay || py == (int)by || px == (int)ax || px == (int)bx) g_cv.dot(px, py, lbc == LBC_OK ? G1 : 196, L_OVERLAY);
	}
	// a box being drawn
	if (g.mode == MODE_BOX) worldRect(std::min(g.boxX, g.curX), std::min(g.boxY, g.curY), std::max(g.boxX, g.curX), std::max(g.boxY, g.curY), G1, L_OVERLAY);
	// a power being aimed: its circle
	if (g.mode == MODE_POWER && g.pendingPower) worldCircle(g.curX, g.curY, std::max(g.upc, (Real)g.pendingPower->getRadiusCursorRadius()), 220, L_OVERLAY);
	drawShots();
	flushCanvas();

	// the words and marks over the dots: buildings' names, supplies, units
	for (const Label &b : labels) {
		const Object *o = b.o;
		const bool supply = o->isKindOf(KINDOF_SUPPLY_SOURCE);
		const bool building = o->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION);
		int cx, cy;
		toScreen(o->getPosition()->x, o->getPosition()->y, cx, cy);
		if (supply) {
			const Real f = supplyLeft(o);
			if (f > 0 && onMap(cx, cy)) {
				put(cx, cy, U'$', supplyColor(f), MAPBG, BOLD);
				if (cy + 1 <= rows) text(std::max(L, cx - 2), cy + 1, "Stash", supplyColor(f), MAPBG);
			}
			continue;
		}
		if (o->isEffectivelyDead()) continue;
		if (o->getTemplate()->getName() == "CivilianBridge") {	// (a hurt bridge: only its health)
			const Real hf = healthOf(o);
			const int bx0 = std::max(L, b.x0), bw = std::max(1, std::min(R - 1, b.x1) - bx0 + 1), n = (int)(hf * bw + 0.5f);
			if (b.y0 >= 1 && b.y0 <= rows) for (int i = 0; i < bw; ++i) put(bx0 + i, b.y0, i < n ? U'▀' : U'▔', healthColor(hf), MAPBG);
			continue;
		}
		// its name in the middle, the words wrapped to the building's width
		const int bx0 = std::max(L, b.x0), bx1 = std::min(R - 1, b.x1), by0 = std::max(1, b.y0), by1 = std::min(rows, b.y1);
		const int room = bx1 - bx0 - 1;	// (a column of edge on each side)
		std::string name = objName(o->getTemplate());
		if (building) name += " " + std::to_string((int)o->getConstructionPercent()) + "%";
		if (room >= 3 && by1 >= by0) {
			// whole words only (a word that does not fit is left out, not cut)
			std::vector<std::string> lines;
			{
				std::istringstream ws(name);
				std::string w, cur;
				const size_t maxLines = (size_t)std::max(1, by1 - by0 - 1);
				while (ws >> w) {
					if ((int)w.size() > room) { if (lines.empty() && cur.empty()) cur = w.substr(0, (size_t)room); break; }
					if (cur.empty()) cur = w;
					else if ((int)(cur.size() + 1 + w.size()) <= room) cur += " " + w;
					else { lines.push_back(cur); cur = w; if (lines.size() >= maxLines) { cur.clear(); break; } }
				}
				if (!cur.empty() && lines.size() < maxLines) lines.push_back(cur);
			}
			if (isOil(o)) lines = by1 - by0 - 1 >= 2 ? std::vector<std::string>{"Oil", "$"} : std::vector<std::string>{room >= 5 ? "Oil $" : "$"};	// (money: a $ under its name)
			int ly = by0 + (by1 - by0 + 1 - (int)lines.size()) / 2;	// the middle row(s)
			for (const std::string &ln : lines) {
				const int tx = bx0 + 1 + (room - (int)ln.size()) / 2;
				for (size_t i = 0; i < ln.size(); ++i)
					if (onMap(tx + (int)i, ly)) put(tx + (int)i, ly, (char32_t)(unsigned char)ln[i], b.isSel ? 255 : b.color, MAPBG,
						o->isKindOf(KINDOF_COMMANDCENTER) || b.isSel ? BOLD : NORMAL);	// the headquarters in bold
				++ly;
			}
		} else if (onMap(cx, cy)) put(cx, cy, (char32_t)(unsigned char)(name.empty() ? '?' : toupper(name[0])), b.isSel ? 255 : b.color, MAPBG, BOLD);
		// its health, on the row above it (when damaged or selected)
		const Real hf = healthOf(o);
		if ((hf < 0.999f || b.isSel) && b.y0 - 1 >= 1 && b.y0 - 1 <= rows) {
			const int bw = std::max(1, bx1 - bx0 + 1), n = (int)(hf * bw + 0.5f);
			for (int i = 0; i < bw; ++i) put(bx0 + i, b.y0 - 1, i < n ? U'▀' : U'▔', healthColor(hf), MAPBG);
		}
		if (b.isSel) {	// corners around it
			auto corner = [&](int x, int y, char32_t ch) { if (onMap(x, y)) put(x, y, ch, G1, MAPBG, BOLD); };
			corner(b.x0 - 1, b.y0 - 1, U'┌'); corner(b.x1 + 1, b.y0 - 1, U'┐'); corner(b.x0 - 1, b.y1 + 1, U'└'); corner(b.x1 + 1, b.y1 + 1, U'┘');
		}
	}
	for (const ExitMark &e : g_exits) if (onMap(e.x, e.y) && freeCell(e.x, e.y)) put(e.x, e.y, e.ch, e.color, MAPBG, BOLD);
	for (Object *o : units) {
		const Coord3D *pos = o->getPosition();
		int sx, sy;
		toScreen(pos->x, pos->y, sx, sy);
		if (!onMap(sx, sy)) continue;
		const bool isSel = std::find(sel.begin(), sel.end(), o->getID()) != sel.end();
		uint8_t color = ownerColor(o);
		if (healthOf(o) < 0.35f) color = darker(color);
		if (o->isKindOf(KINDOF_PROJECTILE)) continue;	// (drawn as dots)
		char32_t ch = U'•';
		if (o->isKindOf(KINDOF_PARACHUTE)) ch = U'∩';
		else if (o->isKindOf(KINDOF_DRONE)) ch = U'∘';	// a vehicle's drone
		else if (o->isKindOf(KINDOF_AIRCRAFT) && !o->isSelectable()) ch = U'✈';	// the general's cargo plane
		else if (o->getTemplate()->getName() == "CivilianPerson") { ch = U'o'; color = 250; }	// people walking about
		else if (o->getTemplate()->getName() == "Locomotive" || o->getTemplate()->getName() == "TrainCar") { ch = U'▬'; color = 250; }	// the train
		else if (!o->isSelectable() && !o->isKindOf(KINDOF_MINE) && !o->isKindOf(KINDOF_CRATE) && !o->isKindOf(KINDOF_SHRUBBERY)) continue;	// (charges, flares...: not drawn)
		else if (o->isKindOf(KINDOF_SHRUBBERY)) ch = U'*';
		else if (o->isKindOf(KINDOF_MINE)) ch = U'×';
		else if (o->isKindOf(KINDOF_CRATE)) ch = U'¤';
		else if (o->isSelectable()) ch = unitSymbol(o);	// its kind's mark (the list on the right)
		if (!isMine(o))	// a disguised enemy: shown as what it pretends to be
			if (StealthUpdate *st = o->getStealth())
				if (st->isDisguised() && st->getDisguisedTemplate() && !o->testStatus(OBJECT_STATUS_DETECTED)) {
					if (Player *as = ThePlayerList->getNthPlayer(st->getDisguisedPlayerIndex())) { const Color c = as->getPlayerColor(); color = nearest((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF); }
					if (const char32_t s = fixedSymbol(st->getDisguisedTemplate())) ch = s;
				}
		uint8_t treeColor = 28;	// (trees: green; white in the snow; olive palms)
		if (o->isKindOf(KINDOF_SHRUBBERY)) treeColor = o->getTemplate()->getName() == "TreeSnow" ? 253 : o->getTemplate()->getName() == "TreePalm" ? 142 : 28;
		put(sx, sy, ch, o->isKindOf(KINDOF_SHRUBBERY) ? treeColor : color, isSel ? 238 : MAPBG, BOLD);
		// a unit's health: a small bar in the cell above it (where no word is)
		if (!o->isKindOf(KINDOF_PROJECTILE) && !o->isKindOf(KINDOF_SHRUBBERY) && !o->isKindOf(KINDOF_CRATE) && !o->isKindOf(KINDOF_MINE) && !o->isKindOf(KINDOF_PARACHUTE) &&
			o->getBodyModule() && sy - 1 >= 1 && freeCell(sx, sy - 1)) {
			put(sx, sy - 1, U'▁', healthColor(healthOf(o)), MAPBG, BOLD);
			// its rank next to it: yellow dots, one to three (veteran, elite, heroic)
			const int lvl = (int)o->getVeterancyLevel();
			if (lvl > 0 && sx + 1 < R && freeCell(sx + 1, sy - 1)) put(sx + 1, sy - 1, lvl == 1 ? U'·' : U'‥', 226, MAPBG, BOLD);
			if (lvl >= 3 && sx + 2 < R && freeCell(sx + 2, sy - 1)) put(sx + 2, sy - 1, U'·', 226, MAPBG, BOLD);	// heroic: three dots
		}
	}
	// the cursor
	int cxs, cys;
	toScreen(g.curX, g.curY, cxs, cys);
	if (onMap(cxs, cys) && !g_replayView) {
		const Cell *u = cellAt(cxs, cys);
		const char32_t ch = u && u->ch != U' ' && !isBraille(u->ch) ? u->ch : (g.mode == MODE_TARGET ? U'◎' : U'+');
		put(cxs, cys, ch, MAPBG, (Term::frame() / 8) % 2 ? G1 : 250, BOLD);
	}
	// messages at the top of the map (the map shows behind the words); first, a request to watch
	int ny = 1;
	if (!g.request.empty()) {
		const std::string t = " " + g.request + " ";
		const int tx = L + (R - L - utf8Length(t)) / 2;
		for (int i = 0; i < utf8Length(t); ++i) put(tx + i, ny, (char32_t)(unsigned char)t[i], G1, MAPBG, BOLD);
		++ny;
	}
	for (auto it = g.notes.begin(); it != g.notes.end();) {
		if (it->until < Term::frame()) { it = g.notes.erase(it); continue; }
		const std::string t = " " + it->text + " ";
		const int tx = L + (R - L - utf8Length(t)) / 2;
		for (int i = 0; i < utf8Length(t); ++i) put(tx + i, ny, (char32_t)(unsigned char)t[i], it->color, MAPBG, BOLD);
		++ny;
		++it;
	}
}

static void bar(int x, int y, int w, Real f, uint8_t on, uint8_t off)
{
	const int n = std::max(0, std::min(w, (int)(f * w + 0.5f)));
	for (int i = 0; i < w; ++i) put(x + i, y, i < n ? U'█' : U'░', i < n ? on : off, BAR);
}

// the radar: the whole map small, in fine dots: water, ridges, roads, bridges, the buildings and
// units you can see in their players' colours, supplies in gold, where you are being attacked
// (red, blinking), and the part the map shows (white frame)
static void drawRadar(int x0, int y0, int w, int h)
{
	box(x0, y0, w, h, RULE, BAR);
	text(x0 + 2, y0, " RADAR ", DIM, BAR);
	Player *pl = me();
	if (pl && !pl->hasRadar()) {	// the radar needs a building that gives it (the headquarters, or the army's intelligence building)
		std::vector<std::string> l = wrapWords("No radar: it needs your headquarters (West, East) or a Palace (Resistance).", w - 4, h - 2);
		for (size_t i = 0; i < l.size(); ++i) text(x0 + 2, y0 + 1 + (int)i, l[i], DIM, BAR);
		return;
	}
	const int iw = w - 2, ih = h - 2;
	if (iw < 2 || ih < 2) return;
	static Canvas rc;
	rc.reset(iw, ih);
	const Real ew = std::max(Real(1), g.extent.hi.x - g.extent.lo.x), eh = std::max(Real(1), g.extent.hi.y - g.extent.lo.y);
	// the map keeps its shape: a cell is 2 dots wide and 4 high (square dots)
	const Real scale = std::min((iw * 2 - 1) / ew, (ih * 4 - 1) / eh);
	const int ox = (int)((iw * 2 - ew * scale) / 2), oy = (int)((ih * 4 - eh * scale) / 2);
	auto toR = [&](Real wx, Real wy, int &px, int &py) { px = ox + (int)((wx - g.extent.lo.x) * scale); py = oy + (int)((g.extent.hi.y - wy) * scale); };
	auto line = [&](Real ax, Real ay, Real bx, Real by, uint8_t c, uint8_t pr, int dash) {
		int x0r, y0r, x1r, y1r;
		toR(ax, ay, x0r, y0r); toR(bx, by, x1r, y1r);
		const int n = std::max(std::abs(x1r - x0r), std::abs(y1r - y0r));
		for (int i = 0; i <= n; ++i) {
			if (dash > 1 && i % dash) continue;
			const float t = n ? (float)i / n : 0;
			rc.dot((int)lroundf(x0r + (x1r - x0r) * t), (int)lroundf(y0r + (y1r - y0r) * t), c, pr);
		}
	};
	// the ground: what you have seen (dim where it is fogged now)
	for (int py = oy; py <= oy + (int)(eh * scale); ++py)
		for (int px = ox; px <= ox + (int)(ew * scale); ++px) {
			const Real wx = g.extent.lo.x + (px - ox + 0.5f) / scale, wy = g.extent.hi.y - (py - oy + 0.5f) / scale;
			const CellShroudStatus s = shroudAt(wx, wy);
			if (s == CELLSHROUD_SHROUDED) continue;
			const bool fog = s == CELLSHROUD_FOGGED;
			if (gridFlag(g_lines.wet, wx, wy)) rc.dot(px, py, fog ? C_WATER_FOG : 25, 2);
			else if (gridFlag(g_lines.cliff, wx, wy)) { if ((px + py) % 2 == 0) rc.dot(px, py, fog ? C_CLIFF_FOG : 130, 2); }
			else if ((px % 4 == 0) && (py % 4 == 0)) rc.dot(px, py, fog ? 234 : 237, 1);	// (seen ground: a faint grain)
		}
	for (const auto &r : g_lines.roads) for (const auto &sg : r) line(sg.ax, sg.ay, sg.bx, sg.by, 243, 3, 2);
	for (const auto &b : g_lines.bridges) for (const auto &sg : b) line(sg.ax, sg.ay, sg.bx, sg.by, 252, 3, 0);
	// buildings (filled, at least 2 x 2 dots), supplies, units
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
		if (o->isEffectivelyDead() || o->isKindOf(KINDOF_PROJECTILE) || o->isKindOf(KINDOF_SHRUBBERY) || o->isKindOf(KINDOF_CRATE) || o->isKindOf(KINDOF_MINE) || !visible(o)) continue;
		const Coord3D *pos = o->getPosition();
		int px, py;
		toR(pos->x, pos->y, px, py);
		if (o->isKindOf(KINDOF_STRUCTURE)) {
			const bool supply = o->isKindOf(KINDOF_SUPPLY_SOURCE);
			if (supply && supplyLeft(o) <= 0) continue;
			const uint8_t c = supply ? supplyColor(supplyLeft(o)) : isOil(o) ? 220 : ownerColor(o);
			const int rr = std::max(1, (int)(o->getGeometryInfo().getMajorRadius() * scale));
			for (int dy = -rr; dy < rr; ++dy) for (int dx = -rr; dx < rr; ++dx) rc.dot(px + dx, py + dy, c, supply ? 5 : 6);
		} else rc.dot(px, py, ownerColor(o), 7);
	}
	// where you are being attacked: a blinking red ring for 10 seconds
	if (g.lastAttack && Term::frame() - g.lastAttack < 10 * 30 && (Term::frame() / 10) % 2 == 0) {
		int px, py;
		toR(g.attackX, g.attackY, px, py);
		for (int a = 0; a < 16; ++a) rc.dot(px + (int)lroundf(3 * cosf(a * 0.3927f)), py + (int)lroundf(3 * sinf(a * 0.3927f)), 196, 9);
	}
	// the map's edge
	line(g.extent.lo.x, g.extent.lo.y, g.extent.hi.x, g.extent.lo.y, 240, 3, 2); line(g.extent.hi.x, g.extent.lo.y, g.extent.hi.x, g.extent.hi.y, 240, 3, 2);
	line(g.extent.hi.x, g.extent.hi.y, g.extent.lo.x, g.extent.hi.y, 240, 3, 2); line(g.extent.lo.x, g.extent.hi.y, g.extent.lo.x, g.extent.lo.y, 240, 3, 2);
	for (int y = 0; y < ih; ++y)
		for (int x = 0; x < iw; ++x) {
			const size_t i = (size_t)y * iw + x;
			put(x0 + 1 + x, y0 + 1 + y, rc.bits[i] ? (char32_t)(0x2800 + rc.bits[i]) : U' ', rc.col[i], MAPBG);
		}
}

// a labelled bar: "LABEL ████████░░░░ 80%"
static void labelBar(int x, int y, int w, const char *label, Real f, uint8_t on)
{
	const int lw = utf8Length(label) + 1;
	text(x, y, label, DIM, BAR);
	char pct[8];
	snprintf(pct, sizeof(pct), "%3d%%", (int)(f * 100 + 0.5f));
	const int bw = std::max(4, w - lw - 5);
	bar(x + lw, y, bw, f, on, RULE);
	text(x + lw + bw + 1, y, pct, TEXT, BAR);
}

// one cell of a 5 x 3 grid (commands, buildings, powers): its key, its name (wrapped to two lines on a tall bar)
// and a bottom line (a price, what is missing, a state)
static void gridCell(int i, int gx, int gy, int cw, const std::string &name, const std::string &bottom, uint8_t keyColor, uint8_t nameColor, uint8_t bottomColor, bool active = false,
	const std::string &price = "")
{
	char k[2] = {(char)toupper(GRID_KEYS[i]), 0};
	text(gx, gy, k, active ? BAR : keyColor, active ? G1 : BAR, BOLD);
	if (!tallBar()) {
		// the name (cut if it must) and the price at the right of the cell, so the prices line up in columns
		const int pw = price.empty() ? 0 : utf8Length(price) + 1;
		text(gx + 2, gy, name, nameColor, BAR, NORMAL, std::max(1, cw - 4 - pw));
		if (pw) text(gx + cw - 1 - pw, gy, price, nameColor == DIM ? DIM : TEXT, BAR);
		return;
	}
	std::vector<std::string> lines = wrapWords(name, cw - 3, 2);
	for (size_t l = 0; l < lines.size(); ++l) text(gx + 2, gy + (int)l, lines[l], nameColor, BAR, NORMAL, cw - 3);
	std::vector<std::string> b = wrapWords(bottom, cw - 3, cellLines() - 2);
	for (size_t l = 0; l < b.size(); ++l) text(gx + 2, gy + 2 + (int)l, b[l], bottomColor, BAR, NORMAL, cw - 3);
}

static void drawControlBar()
{
	const int W = width(), y0 = 1 + mapRows(), h = barRows() - 1, tall = tallBar();
	fill(0, y0, W, barRows(), U' ', TEXT, BAR);
	const int rw = std::min(2 * h + 4, W / 4), sideW = std::max(22, std::min(28, W / 4));
	drawRadar(1, y0 + 1, rw, h);
	// right: money, power, experience, rank, alert, time; on a tall bar also the powers taken
	Player *p = me();
	const int rx = W - sideW - 1;
	box(rx, y0 + 1, sideW, h, RULE, BAR);
	{	// whose general: WEST GENERAL, EAST GENERAL, RESISTANCE GENERAL
		const AsciiString side = p && p->getPlayerTemplate() ? p->getPlayerTemplate()->getSide() : AsciiString::TheEmptyString;
		const char *army = side == "West" ? "WEST " : side == "East" ? "EAST " : side == "Resistance" ? "RESISTANCE " : "";
		text(rx + 2, y0 + 1, std::string(" ") + army + "GENERAL ", DIM, BAR);
	}
	if (p) {
		const int ix = rx + 2, iw = sideW - 4;
		char t[96];
		snprintf(t, sizeof(t), "$ %u", p->getMoney()->countMoney());
		text(ix, y0 + 2, t, 220, BAR, BOLD);
		// the alert light: red while we are being attacked
		const bool alert = g.lastAttack && Term::frame() < g.lastAttack + 30 * 8;
		const bool lit = alert && (Term::frame() / 8) % 2 == 0;
		put(ix + iw - 1, y0 + 2, U'●', lit ? 196 : alert ? 88 : 238, BAR, BOLD);
		if (alert) text(ix + iw - 11, y0 + 2, "N ATTACK", 196, BAR, BOLD);
		const Energy *e = p->getEnergy();
		const int prod = e->getProduction(), use = e->getConsumption();
		snprintf(t, sizeof(t), "POWER %d / %d", use, prod);
		text(ix, y0 + 3, t, prod >= use ? DIM : AMBER, BAR);
		bar(ix, y0 + 4, iw, prod > 0 ? std::min(1.0f, (Real)use / prod) : (use > 0 ? 1.0f : 0.0f), prod >= use ? G2 : AMBER, RULE);
		// experience, then the rank as stars: grey, gold as they are won
		const int ranks = TheRankInfoStore ? TheRankInfoStore->getRankLevelCount() : 5;
		if (p->getRankLevel() < ranks && p->getSkillPointsLevelUp() < INT_MAX) snprintf(t, sizeof(t), "XP %d / %d", p->getSkillPoints(), p->getSkillPointsLevelUp());
		else snprintf(t, sizeof(t), "XP %d", p->getSkillPoints());
		text(ix, y0 + 5, t, DIM, BAR);
		for (int i = 0; i < ranks && i < iw; ++i) put(ix + 2 * i, y0 + 6, U'★', i < p->getRankLevel() ? 220 : 240, BAR, BOLD);
		if (p->getSciencePurchasePoints() > 0) {
			snprintf(t, sizeof(t), "%d point%s *", p->getSciencePurchasePoints(), p->getSciencePurchasePoints() == 1 ? "" : "s");
			text(ix + iw - utf8Length(t), y0 + 6, t, G1, BAR, (Term::frame() / 15) % 2 ? BOLD : NORMAL);
		}
		const UnsignedInt sec = TheGameLogic->getFrame() / LOGICFRAMES_PER_SECOND;
		snprintf(t, sizeof(t), "%02u:%02u:%02u", sec / 3600, (sec / 60) % 60, sec % 60);
		text(ix, y0 + 7, t, DIM, BAR);
		if (TheGameLogic->isGamePaused()) text(ix + iw - 6, y0 + 7, "PAUSED", AMBER, BAR);
		// the powers you have taken that are used on the map: ready, or how long until they are
		if (tall) {
			int y = y0 + 9;
			text(ix, y0 + 8, "POWERS (*)", DIM, BAR);
			std::vector<Power> list = powersOf(p);
			int shown = 0;
			for (size_t i = 0; i < list.size() && y <= y0 + h - 1; ++i) {
				if (!list[i].sp || !p->hasScience(list[i].science)) continue;
				Real ready;
				Object *src = powerSource(list[i], ready);
				std::string state = !src ? "no HQ" : ready >= 1 ? "READY" : std::to_string((int)(ready * 100)) + "%";
				text(ix, y, list[i].name, ready >= 1 ? 220 : DIM, BAR, NORMAL, iw - 7);
				text(ix + iw - utf8Length(state), y, state, ready >= 1 ? G1 : DIM, BAR, ready >= 1 ? BOLD : NORMAL);
				++y; ++shown;
			}
			if (!shown) text(ix, y, p->getSciencePurchasePoints() > 0 ? "* to take one" : "none taken", DIM, BAR);
		}
	}
	// middle: the selection and its commands, your buildings, or the general's powers
	const int mx = 1 + rw + 1, mw = rx - 1 - mx, ix = mx + 2, iw = mw - 4;
	box(mx, y0 + 1, mw, h, RULE, BAR);
	const int cw = std::max(6, iw / 5);
	const int gridTop = y0 + 5, lineH = cellLines();	// the 3 rows of the grid
	if (g.powers) {
		text(mx + 2, y0 + 1, " GENERAL'S POWERS ", G1, BAR);
		std::vector<Power> list = powersOf(p);
		char t[160];
		const int pts = p ? p->getSciencePurchasePoints() : 0;
		snprintf(t, sizeof(t), "You have %d point%s to spend; each rank you reach gives one.", pts, pts == 1 ? "" : "s");
		text(ix, y0 + 2, t, TEXT, BAR, NORMAL, iw);
		if (g.powerFocus >= 0 && g.powerFocus < (int)list.size()) {	// the chosen one: what it does, and what Enter will do
			const Power &pw = list[(size_t)g.powerFocus];
			const bool has = p->hasScience(pw.science), buy = !has && p->isCapableOfPurchasingScience(pw.science);
			Real ready = -1;
			if (has && pw.sp) powerSource(pw, ready);
			std::string what = std::string(1, (char)toupper(GRID_KEYS[g.powerFocus % 15])) + "  " + upper(pw.name) + ": " + pw.desc;
			std::string act;
			uint8_t ac = 220;
			if (buy) act = "ENTER: take it (1 point)" + std::string(pw.sp ? "; then Enter again to use it." : "; it is then always on.");
			else if (has && !pw.sp) { act = "Taken: always on, nothing to do."; ac = 34; }
			else if (has && ready >= 1) act = "ENTER: use it, then move the cursor to the place and press Enter.";
			else if (has) { act = ready < 0 ? "Needs your headquarters." : "Charging: " + std::to_string((int)(std::max(Real(0), ready) * 100)) + "%. Use it when it is ready."; ac = DIM; }
			else { act = p->getRankLevel() < pw.rank ? "Not yet: from rank " + std::to_string(pw.rank) + " (you are rank " + std::to_string(p->getRankLevel()) + ")." : "No point left: reach the next rank for one."; ac = DIM; }
			text(ix, y0 + 3, what, TEXT, BAR, NORMAL, iw);
			text(ix, y0 + 4, act, ac, BAR, BOLD, iw);
		} else {
			text(ix, y0 + 3, "Press a power's letter to see what it does; Enter then takes it (gold) or uses it (READY).", DIM, BAR, NORMAL, iw);
			text(ix, y0 + 4, "Grey: not yet (rank or points). Green: taken, always on. Esc: close.", DIM, BAR, NORMAL, iw);
		}
		const int sw = 6, pcw = std::max(6, (iw - sw) / 5);
		for (int row = 0; row < 3; ++row) {
			const int y = gridTop + row * lineH, rank = row == 0 ? 1 : row == 1 ? 3 : 5;
			for (int r = 0; r < rank; ++r) put(ix + r, y, U'★', p && p->getRankLevel() >= rank ? 220 : 240, BAR);
			for (int c = 0; c < 5; ++c) {
				const size_t i = (size_t)g.powerPage * 15 + (size_t)row * 5 + c;
				if (i >= list.size()) break;
				const Power &pw = list[i];
				if (pw.empty) continue;
				const bool has = p->hasScience(pw.science), buy = !has && p->isCapableOfPurchasingScience(pw.science);
				Real ready = -1;
				if (has && pw.sp) powerSource(pw, ready);
				const bool usable = has && pw.sp && ready >= 1;
				uint8_t col = 242;
				std::string bottom;
				if (buy) { col = 220; bottom = "take it: 1 point"; }
				else if (usable) { col = 220; bottom = "READY: use it"; }
				else if (has && !pw.sp) { col = 34; bottom = "taken: always on"; }
				else if (has) bottom = ready < 0 ? "needs your HQ" : "charging " + std::to_string((int)(std::max(Real(0), ready) * 100)) + "%";
				else bottom = p->getRankLevel() < pw.rank ? "from rank " + std::to_string(pw.rank) : "no point left";
				gridCell((int)(i % 15), ix + sw + c * pcw, y, pcw, pw.name, bottom, (buy || usable) ? G1 : DIM, col, col == 242 ? DIM : col, (int)i == g.powerFocus);
			}
		}
		if (list.size() > 15) text(ix + iw - 24, y0 + 1, g.powerPage ? " [ ] page 2 of 2 " : " [ ] page 1 of 2 ", G1, BAR);
		return;
	}
	std::vector<Object *> objs = selected();
	if (objs.empty()) {	// your buildings: a letter selects one
		std::vector<Object *> list = ownBuildings();
		const int pages = std::max(1, ((int)list.size() + 14) / 15);
		if (g.listPage >= pages) g.listPage = 0;
		text(mx + 2, y0 + 1, " YOUR BUILDINGS ", DIM, BAR);
		char t[64];
		snprintf(t, sizeof(t), "%d building%s: a letter selects one%s", (int)list.size(), list.size() == 1 ? "" : "s", pages > 1 ? "  ([ ]: more)" : "");
		text(ix, y0 + 2, t, DIM, BAR, NORMAL, iw);
		for (int i = 0; i < 15; ++i) {
			const size_t n = (size_t)g.listPage * 15 + i;
			if (n >= list.size()) break;
			Object *o = list[n];
			std::string bottom = o->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION) ? "being built " + std::to_string((int)o->getConstructionPercent()) + "%" :
				"health " + std::to_string((int)(healthOf(o) * 100)) + "%";
			gridCell(i, ix + (i % 5) * cw, gridTop + (i / 5) * lineH, cw, objName(o->getTemplate()), bottom, G1, healthOf(o) < 0.35f ? 196 : 220, DIM);
		}
		if (list.empty()) text(ix, gridTop, "Move the cursor with the arrows and press Space on one of yours.", DIM, BAR, NORMAL, iw);
		return;
	}
	text(mx + 2, y0 + 1, " SELECTION ", DIM, BAR);
	Object *lead = objs[0];
	std::string name = objName(lead->getTemplate());
	if (objs.size() > 1) name += "  +" + std::to_string(objs.size() - 1);
	text(ix, y0 + 2, upper(name), ownerColor(lead), BAR, BOLD, iw - 10);
	// a unit's rank: veteran, elite, heroic
	if (!lead->isKindOf(KINDOF_STRUCTURE)) {
		const int lvl = (int)lead->getVeterancyLevel();
		static const char *const RANKS[4] = {"", "VETERAN", "ELITE", "HEROIC"};
		if (lvl > 0) {
			text(ix + iw - 12, y0 + 2, RANKS[lvl], 220, BAR);
			for (int i = 0; i < lvl; ++i) put(ix + iw - 3 + i, y0 + 2, U'▲', 220, BAR, BOLD);
		}
	}
	const Real hf = healthOf(lead);
	labelBar(ix, y0 + 3, std::min(iw, 40), "HEALTH", hf, healthColor(hf));	// (the research bar may sit beside it)
	// an upgrade being researched here: its name and progress beside the health, in blue
	bool researchShown = false;
	if (ProductionUpdateInterface *pu = lead->getProductionUpdateInterface())
		for (const ProductionEntry *e = pu->firstProduction(); e; e = pu->nextProduction(e))
			if (e->getProductionType() == PRODUCTION_UPGRADE && e->getProductionUpgrade()) {
				const int hw = std::min(iw, 40), rx2 = ix + hw + 2, rw2 = iw - hw - 2;
				if (rw2 >= 24) {
					const std::string nm = upgradeName(e->getProductionUpgrade());
					const int nw = std::min(utf8Length(nm), std::max(8, rw2 - 16)), bw = std::max(6, std::min(30, rw2 - nw - 6));
					text(rx2, y0 + 3, nm, 75, BAR, NORMAL, nw);
					bar(rx2 + nw + 1, y0 + 3, bw, e->getPercentComplete() / 100.0f, 33, RULE);
					char pct[8];
					snprintf(pct, sizeof(pct), "%3d%%", (int)e->getPercentComplete());
					text(rx2 + nw + 2 + bw, y0 + 3, pct, TEXT, BAR);
					researchShown = true;
				}
				break;
			}
	// a unit's rank and what it gives; a building being built, or what is being trained
	if (!lead->isKindOf(KINDOF_STRUCTURE)) {
		static const char *const RANKTEXT[4] = {"Rank: none yet (kills raise it: veteran, elite, heroic)", "VETERAN: +20% damage, +20% health",
			"ELITE: +40% damage, +30% health", "HEROIC: +60% damage, +50% health"};
		const int lvl = std::max(0, std::min(3, (int)lead->getVeterancyLevel()));
		text(ix, y0 + 4, RANKTEXT[lvl], lvl ? 220 : DIM, BAR, NORMAL, iw);
	} else if (lead->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION)) {
		labelBar(ix, y0 + 4, std::min(iw, 40), "BUILDING", lead->getConstructionPercent() / 100.0f, G1);
	} else if (ProductionUpdateInterface *pu = lead->getProductionUpdateInterface()) {
		int n = 0;
		const ProductionEntry *first = NULL;
		for (const ProductionEntry *e = pu->firstProduction(); e; e = pu->nextProduction(e), ++n) if (!first) first = e;
		if (first && researchShown && first->getProductionType() == PRODUCTION_UPGRADE) {}	// (shown beside the health)
		else if (first) {
			// (a unit, or an upgrade: only the matching field of the entry is set)
			std::string what = first->getProductionType() == PRODUCTION_UNIT && first->getProductionObject() ? "MAKING " + objName(first->getProductionObject()) :
				first->getProductionType() == PRODUCTION_UPGRADE && first->getProductionUpgrade() ? "RESEARCHING " + upgradeName(first->getProductionUpgrade()) : std::string("MAKING");
			const bool research = first->getProductionType() == PRODUCTION_UPGRADE;
			if (n > 1) what += " (+" + std::to_string(n - 1) + ")";
			const int tw = std::min(iw - 16, utf8Length(what));
			text(ix, y0 + 4, what, DIM, BAR, NORMAL, tw);
			char pct[8];
			snprintf(pct, sizeof(pct), "%3d%%", (int)first->getPercentComplete());
			const int bw = std::max(4, std::min(iw, 52) - tw - 6);
			bar(ix + tw + 1, y0 + 4, bw, first->getPercentComplete() / 100.0f, research ? 33 : G1, RULE);
			text(ix + tw + 2 + bw, y0 + 4, pct, TEXT, BAR);
		} else {
			std::string idle = "Idle";
			if (const ContainModuleInterface *c = lead->getContain())
				if (c->getContainMax() > 0) idle = std::to_string(c->getContainCount()) + " of " + std::to_string(c->getContainMax()) + " inside" +
					(c->getContainCount() ? " (they fire from it; Evacuate lets them out)" : " (infantry: select, cursor on it, Enter)");
			text(ix, y0 + 4, idle, DIM, BAR, NORMAL, iw);
		}
	}
	// a building being built: only Cancel (with what comes back)
	if (lead->isKindOf(KINDOF_STRUCTURE) && lead->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION) && isMine(lead)) {
		const Int back = (Int)(lead->getTemplate()->calcCostToBuild(p) * (100.0f - lead->getConstructionPercent()) / 100.0f);
		gridCell(SLOT_CANCELBUILD, ix, gridTop, std::min(iw, 40), "Cancel: $" + std::to_string(back) + " back", "", G1, 220, DIM);
		return;
	}
	// the command grid: every option, gold when it can be done now, grey (with what is missing) when not
	Object *owner = NULL;
	const CommandSet *cs = commandSet(owner);
	bool morePage = false;	// (more than 15 commands: [ ] shows the others)
	for (int i = 15; cs && i < MAX_COMMANDS_PER_SET; ++i) if (cs->getCommandButton(i)) morePage = true;
	if (!morePage) g.cmdPage = 0;
	else text(ix + iw - 22, y0 + 4, g.cmdPage ? "[ ] back to the first" : "[ ] more commands", G1, BAR);
	for (int i = 0; i < 15; ++i) {
		const int gx = ix + (i % 5) * cw, gy = gridTop + (i / 5) * lineH;
		const int ci = i + 15 * g.cmdPage;
		if (ci >= MAX_COMMANDS_PER_SET) { char k[2] = {(char)toupper(GRID_KEYS[i]), 0}; text(gx, gy, k, RULE, BAR); continue; }
		const CommandButton *b = cs ? cs->getCommandButton(ci) : NULL;
		if (!b && g.cmdPage == 0 && i == REPAIR_SLOT && lead->isKindOf(KINDOF_STRUCTURE) && isMine(lead)) {	// Repair: a builder comes
			const bool ok = canRepair(lead);
			gridCell(i, gx, gy, cw, "Repair", ok ? "a builder comes" : healthOf(lead) >= 0.999f ? "not damaged" : "no builder", ok ? G1 : DIM, ok ? 220 : DIM, DIM);
			continue;
		}
		if (!b && g.cmdPage == 0 && !lead->isKindOf(KINDOF_STRUCTURE) && unitCommandName(i)) {	// commands every unit has
			gridCell(i, gx, gy, cw, unitCommandName(i), "", G1, 220, DIM);
			continue;
		}
		if (!b) { char k[2] = {(char)toupper(GRID_KEYS[i]), 0}; text(gx, gy, k, RULE, BAR); continue; }
		const bool ok = available(b, owner);
		const bool active = g.pending == b && g.mode != MODE_NONE;
		std::string bottom;
		const ThingTemplate *t = b->getThingTemplate();
		std::string price;
		if (t && (b->getCommandType() == GUI_COMMAND_UNIT_BUILD || b->getCommandType() == GUI_COMMAND_DOZER_CONSTRUCT)) {
			price = "$" + std::to_string(t->calcCostToBuild(p));
			bottom = ok ? price : needsText(t, owner, true);
		}
		else if (b->getUpgradeTemplate() && p) {
			const UpgradeTemplate *u = b->getUpgradeTemplate();
			const int st = upgradeState(u, owner);
			bottom = st == 2 ? "done" : st == 1 ? "researching" : "$" + std::to_string(u->calcCostToBuild(p));
			price = st == 2 ? "done" : st == 1 ? "..." : "$" + std::to_string(u->calcCostToBuild(p));
			if (st == 2) { gridCell(i, gx, gy, cw, buttonLabel(b), bottom, 34, 34, 34, false, "✓ done"); continue; }
		} else if (b->getSpecialPowerTemplate()) {
			SpecialPowerModuleInterface *m = owner ? owner->getSpecialPowerModule(b->getSpecialPowerTemplate()) : NULL;
			bottom = !m ? "" : m->getPercentReady() >= 1 ? "READY" : "charging " + std::to_string((int)(m->getPercentReady() * 100)) + "%";
		}
		gridCell(i, gx, gy, cw, buttonLabel(b), bottom, ok ? G1 : DIM, ok ? 220 : DIM, ok ? TEXT : DIM, active, price);
	}
}

static void drawMenu()
{
	const int w = 34, h = 9, x = (width() - w) / 2, y = (height() - h) / 2;
	fill(x, y, w, h, U' ', TEXT, BAR);
	box(x, y, w, h, G3, BAR);
	text(x + 2, y, " GAME PAUSED ", G1, BAR);
	static const char *const ITEMS[] = {"Resume", "Surrender", "Leave the game"};
	for (int i = 0; i < 3; ++i) {
		if (i == g.menuSel) text(x + 4, y + 2 + 2 * i, "[ " + std::string(ITEMS[i]) + " ]", G1, BAR);
		else text(x + 6, y + 2 + 2 * i, ITEMS[i], TEXT, BAR);
	}
}

static void drawEnd()
{
	Player *p = me();
	// the score of every player: a table
	std::vector<Player *> players;
	for (Int i = 0; i < ThePlayerList->getPlayerCount(); ++i) {
		Player *pl = ThePlayerList->getNthPlayer(i);
		if (!pl || pl == ThePlayerList->getNeutralPlayer() || !pl->getPlayerTemplate() || !pl->isPlayableSide() || !pl->getScoreKeeper()) continue;
		if (armyName(pl) == "Observer") continue;
		players.push_back(pl);
	}
	const int w = std::min(width() - 2, 116), h = 13 + (int)players.size(), x = (width() - w) / 2, y = std::max(1, (mapRows() - h) / 2 + 1);
	fill(x, y, w, h, U' ', TEXT, BAR);
	box(x, y, w, h, g.victory ? G1 : AMBER, BAR);
	centerIn(x, w, y + 1, g.neutral ? "M A T C H   E N D E D" : g.victory ? "V I C T O R Y" : "D E F E A T", g.victory ? G1 : AMBER, BAR);
	char t[200];
	const UnsignedInt secs = TheGameLogic->getFrame() / LOGICFRAMES_PER_SECOND;
	snprintf(t, sizeof(t), "Game time %02u:%02u:%02u", secs / 3600, (secs / 60) % 60, secs % 60);
	centerIn(x, w, y + 2, t, DIM, BAR);
	if (!g.endWhy.empty()) centerIn(x, w, y + 3, g.endWhy, g.victory ? G1 : AMBER, BAR);
	// columns: name, army, score, units built/lost/destroyed, buildings built/lost/destroyed, captured, money in/spent
	const int nameW = std::max(8, w - 4 - 92);
	snprintf(t, sizeof(t), "%-*s %-10s %7s  %-17s  %-17s  %8s  %8s %8s", nameW, "PLAYER", "ARMY", "SCORE", "UNITS made/lost/", "BUILDINGS made/", "CAPTURED", "MONEY in", "spent");
	text(x + 2, y + 4, t, DIM, BAR, NORMAL, w - 4);
	snprintf(t, sizeof(t), "%-*s %-10s %7s  %-17s  %-17s  %8s  %8s %8s", nameW, "", "", "", "      killed", "lost/destroyed", "", "", "");
	text(x + 2, y + 5, t, DIM, BAR, NORMAL, w - 4);
	int row = y + 6;
	for (Player *pl : players) {
		ScoreKeeper *sk = pl->getScoreKeeper();
		std::string name = toUtf8(pl->getPlayerDisplayName());
		if ((int)name.size() > nameW) name = name.substr(0, nameW);
		char units[32], blds[32];
		snprintf(units, sizeof(units), "%d / %d / %d", sk->getTotalUnitsBuilt(), sk->getTotalUnitsLost(), sk->getTotalUnitsDestroyed());
		snprintf(blds, sizeof(blds), "%d / %d / %d", sk->getTotalBuildingsBuilt(), sk->getTotalBuildingsLost(), sk->getTotalBuildingsDestroyed());
		snprintf(t, sizeof(t), "%-*s %-10s %7d  %-17s  %-17s  %8d  %8d %8d", nameW, name.c_str(), armyName(pl).c_str(), sk->calculateScore(), units, blds,
			sk->getTotalTechBuildingsCaptured() + sk->getTotalFactionBuildingsCaptured(), sk->getTotalMoneyEarned(), sk->getTotalMoneySpent());
		const bool dead = !pl->isPlayerActive();
		text(x + 2, row++, t, pl == p ? G1 : dead ? DIM : TEXT, BAR, NORMAL, w - 4);
	}
	if (p) {
		snprintf(t, sizeof(t), "Your general: rank %d", p->getRankLevel());
		centerIn(x, w, row + 1, t, DIM, BAR);
	}
	const int by = y + h - 3;
	if (g.naming) {	// the replay's name
		text(x + 3, by - 1, "SAVE THE REPLAY AS", DIM, BAR);
		const std::string n = g.replayName + ((Term::frame() / 15) % 2 ? "_" : " ");
		text(x + 3, by, n, G1, BAR, NORMAL, w - 6);
		return;
	}
	const bool ready = Term::frame() >= g.endFrame + 45;
	static const char *const B[2] = {"SAVE REPLAY", "CONTINUE"};
	int bx = x + (w - (13 + 4 + 10 + 4)) / 2;
	for (int i = 0; i < 2; ++i) {
		const std::string label = B[i];
		if (ready && i == g.endChoice) text(bx, by, "[ " + label + " ]", G1, BAR);
		else text(bx + 2, by, label, ready ? TEXT : DIM, BAR);
		bx += utf8Length(label) + 4 + 3;
	}
}

static void draw()
{
	clear(BG);
	if (!g.started) {
		topBar("", {{clock24(), TEXT}});
		centerText(height() / 2, "Loading the battle...", G1, BG);
		keyBar({{"ESC", "back"}});
		return;
	}
	// the top line: the map and the clock
	std::vector<Item> right;
	if (TheMapCache) {
		AsciiString m = TheGlobalData->m_mapName;
		m.toLower();
		if (const MapMetaData *md = TheMapCache->findMap(m)) {
			std::string n = toUtf8(md->m_displayName);
			const size_t k = n.rfind(" (");	// (without the engine's " (players)")
			if (k != std::string::npos) n.resize(k);
			const int watching = Online::watcherCount();	// (online: how many watch; everyone sees it)
			if (watching >= 0) right.push_back({std::to_string(watching) + " WATCHING", DIM});
			right.push_back({upper(n), DIM});
		}
	}
	// the superweapons' countdowns (everyone's, as the original shows them)
	for (Object *o = TheGameLogic->getFirstObject(); o; o = o->getNextObject()) {
		if (!o->isKindOf(KINDOF_FS_SUPERWEAPON) || o->isEffectivelyDead() || o->getStatusBits().test(OBJECT_STATUS_UNDER_CONSTRUCTION) || !o->getControllingPlayer()) continue;
		for (BehaviorModule **bm = o->getBehaviorModules(); bm && *bm; ++bm) {
			SpecialPowerModuleInterface *sp = (*bm)->getSpecialPower();
			if (!sp || !sp->getSpecialPowerTemplate() || sp->getSpecialPowerTemplate()->getName().startsWith("SuperWeapon_") == FALSE) continue;
			const UnsignedInt now = TheGameLogic->getFrame(), at = sp->getReadyFrame();
			const UnsignedInt secs = at > now ? (at - now) / LOGICFRAMES_PER_SECOND : 0;
			char t[64];
			snprintf(t, sizeof(t), "%s %s", isMine(o) ? "YOURS" : toUtf8(o->getControllingPlayer()->getPlayerDisplayName()).c_str(), secs ? "" : "READY");
			std::string item = t;
			if (secs) { char c[16]; snprintf(c, sizeof(c), "%u:%02u", secs / 60, secs % 60); item += c; }
			right.insert(right.begin(), {"☢ " + item, isMine(o) ? (uint8_t)G1 : (uint8_t)203});
			break;
		}
	}
	right.push_back({clock24(), TEXT});
	topBar("", right);
	drawMap();
	drawSideLists();
	drawControlBar();
	if (g.menu) drawMenu();
	if (g.ended) drawEnd();
	// the keys for what is going on
	if (g.ended && g.naming) keyBar({{"TYPE", "the name"}, {"ENTER", "save"}, {"ESC", "back"}});
	else if (g.ended) keyBar({{"←→", "choose"}, {"ENTER", "ok"}});
	else if (g.menu) keyBar({{"↑↓", "choose"}, {"ENTER", "ok"}, {"ESC", "resume"}});
	else if (g.mode == MODE_PLACE) keyBar({{"ARROWS", "place"}, {"R", "turn (the arrow: where units come out)"}, {"ENTER", "build here"}, {"ESC", "cancel"}});
	else if (g.mode == MODE_TARGET) keyBar({{"ARROWS", "aim"}, {"ENTER", "here"}, {"ESC", "cancel"}});
	else if (g.mode == MODE_BOX) keyBar({{"ARROWS", "other corner"}, {"SPACE", "select"}, {"ESC", "cancel"}});
	else if (g.mode == MODE_POWER) keyBar({{"ARROWS", "aim"}, {"ENTER", "use it here"}, {"ESC", "cancel"}});
	else if (g.powers) keyBar({{"Q-B", "choose a power"}, {"ENTER", "take it / use it"}, {"ESC", "close"}});
	else keyBar({{"ARROWS", "cursor"}, {"ENTER", "order"}, {"Q-B", "commands"}, {"SPACE x2 x3", "same kind: screen, all"}, {"! @ #..", "a kind (Tab next)"}, {"M", "box"}, {"*", "powers"}, {"N", "attack"}, {"= -", "zoom"}, {"ESC", "menu"}});
}

// a replay's map, drawn as the game's (termui's replay screen: its own view, the map on the whole screen)
void drawReplayMap(Real cx, Real cy, Real upc, bool fresh)
{
	g_replayView = true;
	if (fresh) { buildGameTerrain(); g.symbols.clear(); g.others.clear(); g.sel.clear(); g.notes.clear(); g.mode = MODE_NONE; }
	g.cx = cx; g.cy = cy; g.upc = upc;
	drawMap();
	g_replayView = false;
}

}	// namespace Game

#include "compat.h"
/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pengine.cpp: the engine's lockstep commands <-> the online module (main thread only).
**
**	The engine keeps its own lockstep logic (ConnectionManager: frame data, run-ahead, the host
**	as the router, disconnect votes), but nothing of its old packet layer: Connection::doSend
**	hands each command to send() below, and ConnectionManager::doRelay takes the commands
**	that arrived from receive(). Both directions are plain structs (p2pwire.h), already
**	checked and verified by the online thread for the incoming ones.
*/
#include "prerts.h"
#include "p2pengine.h"
#include "p2pnet.h"
#include "p2pwire.h"

#include "netcommandmsg.h"
#include "netcommandref.h"
#include "networkdefs.h"
#include "messagestream.h"

#include <cstring>
#include <chrono>
#include <algorithm>
#include <deque>
#include "playerlist.h"
#include "player.h"
#include "namekeygenerator.h"

using P2P::WireCmd;

static_assert(NETCOMMANDTYPE_FRAMEINFO == P2P::W_FRAMEINFO && NETCOMMANDTYPE_GAMECOMMAND == P2P::W_GAMECOMMAND &&
	NETCOMMANDTYPE_PLAYERLEAVE == P2P::W_PLAYERLEAVE && NETCOMMANDTYPE_RUNAHEADMETRICS == P2P::W_RUNAHEADMETRICS &&
	NETCOMMANDTYPE_RUNAHEAD == P2P::W_RUNAHEAD && NETCOMMANDTYPE_DESTROYPLAYER == P2P::W_DESTROYPLAYER &&
	NETCOMMANDTYPE_KEEPALIVE == P2P::W_KEEPALIVE && NETCOMMANDTYPE_DISCONNECTCHAT == P2P::W_DISCONNECTCHAT &&
	NETCOMMANDTYPE_CHAT == P2P::W_CHAT && NETCOMMANDTYPE_PROGRESS == P2P::W_PROGRESS &&
	NETCOMMANDTYPE_LOADCOMPLETE == P2P::W_LOADCOMPLETE && NETCOMMANDTYPE_TIMEOUTSTART == P2P::W_TIMEOUTSTART &&
	NETCOMMANDTYPE_FRAMERESENDREQUEST == P2P::W_FRAMERESENDREQUEST &&
	NETCOMMANDTYPE_DISCONNECTKEEPALIVE == P2P::W_DISCONNECTKEEPALIVE &&
	NETCOMMANDTYPE_DISCONNECTPLAYER == P2P::W_DISCONNECTPLAYER && NETCOMMANDTYPE_DISCONNECTVOTE == P2P::W_DISCONNECTVOTE &&
	NETCOMMANDTYPE_DISCONNECTFRAME == P2P::W_DISCONNECTFRAME && NETCOMMANDTYPE_DISCONNECTSCREENOFF == P2P::W_DISCONNECTSCREENOFF,
	"the wire types are the engine's command types");

namespace P2PEngine {

static bool s_active = false;
static int s_localSlot = -1;
static bool s_routerLeft = false;

void begin(int localSlot) { s_active = true; s_localSlot = localSlot; s_routerLeft = false; }
static bool s_observing = false;
static std::deque<WireCmd> s_observed;	// (by arrival: nearly by frame)
static UnsignedInt s_sealed = 0;
static bool s_observeLeaving = false;	// (leaving: the logic stops waiting for the host's commands)

void end() { s_active = false; s_localSlot = -1; s_observing = false; s_observed.clear(); s_sealed = 0; s_routerLeft = false; }
Bool routerLeft() { return s_routerLeft ? TRUE : FALSE; }
bool active() { return s_active; }

static void textToWire(const UnicodeString &t, WireCmd &c)
{
	const WideChar *p = t.str();
	c.textLen = 0;
	for (Int i = 0; p && p[i] && c.textLen < P2P::MAX_TEXT; ++i) c.text[c.textLen++] = (uint16_t)p[i];
}

static UnicodeString textFromWire(const WireCmd &c)
{
	UnicodeString t;
	for (int i = 0; i < c.textLen; ++i) t.concat((WideChar)c.text[i]);
	return t;
}

/// A game message's type and arguments as plain data.
static void gameMessageToWire(GameMessage *gm, WireCmd &c)
{
	c.gameType = (int32_t)gm->getType();
	c.argCount = 0;
	const Int n = gm->getArgumentCount();
	for (Int i = 0; i < n && c.argCount < P2P::MAX_ARGS; ++i) {
		const GameMessageArgumentType *a = gm->getArgument(i);
		P2P::WireArg &w = c.args[c.argCount++];
		w.type = (uint8_t)gm->getArgumentDataType(i);
		switch (gm->getArgumentDataType(i)) {
			case ARGUMENTDATATYPE_INTEGER: w.i[0] = a->integer; break;
			case ARGUMENTDATATYPE_REAL: w.f[0] = a->real; break;
			case ARGUMENTDATATYPE_BOOLEAN: w.i[0] = a->boolean ? 1 : 0; break;
			case ARGUMENTDATATYPE_OBJECTID: w.i[0] = (int32_t)a->objectID; break;
			case ARGUMENTDATATYPE_DRAWABLEID: w.i[0] = (int32_t)a->drawableID; break;
			case ARGUMENTDATATYPE_TEAMID: w.i[0] = (int32_t)a->teamID; break;
			case ARGUMENTDATATYPE_LOCATION: w.f[0] = a->location.x; w.f[1] = a->location.y; w.f[2] = a->location.z; break;
			case ARGUMENTDATATYPE_PIXEL: w.i[0] = a->pixel.x; w.i[1] = a->pixel.y; break;
			case ARGUMENTDATATYPE_PIXELREGION: w.i[0] = a->pixelRegion.lo.x; w.i[1] = a->pixelRegion.lo.y; w.i[2] = a->pixelRegion.hi.x; w.i[3] = a->pixelRegion.hi.y; break;
			case ARGUMENTDATATYPE_TIMESTAMP: w.i[0] = (int32_t)a->timestamp; break;
			case ARGUMENTDATATYPE_WIDECHAR: w.i[0] = (int32_t)(uint16_t)a->wChar; break;
			default: break;
		}
	}
}

/// The engine's command as plain data. False for types that never go on the network.
static bool toWire(NetCommandMsg *msg, WireCmd &c)
{
	c = WireCmd();
	c.type = (uint8_t)msg->getNetCommandType();
	c.slot = (uint8_t)msg->getPlayerID();
	c.id = msg->getID();
	c.frame = msg->getExecutionFrame();
	if (msg->m_p2pSigned) {
		c.signedBy = true;
		c.seq = msg->m_p2pSeq;
		memcpy(c.sig, msg->m_p2pSig, 64);
	}
	switch (msg->getNetCommandType()) {
		case NETCOMMANDTYPE_FRAMEINFO: c.count = ((NetFrameCommandMsg *)msg)->getCommandCount(); break;
		case NETCOMMANDTYPE_GAMECOMMAND: {
			GameMessage *gm = ((NetGameCommandMsg *)msg)->constructGameMessage();
			if (!gm) return false;
			gameMessageToWire(gm, c);
			gm->deleteInstance();
			break;
		}
		case NETCOMMANDTYPE_PLAYERLEAVE: c.slotArg = ((NetPlayerLeaveCommandMsg *)msg)->getLeavingPlayerID(); break;
		case NETCOMMANDTYPE_RUNAHEADMETRICS:
			c.latency = ((NetRunAheadMetricsCommandMsg *)msg)->getAverageLatency();
			c.fps = ((NetRunAheadMetricsCommandMsg *)msg)->getAverageFps();
			break;
		case NETCOMMANDTYPE_RUNAHEAD:
			c.runAhead = ((NetRunAheadCommandMsg *)msg)->getRunAhead();
			c.frameRate = ((NetRunAheadCommandMsg *)msg)->getFrameRate();
			break;
		case NETCOMMANDTYPE_DESTROYPLAYER: c.u32 = ((NetDestroyPlayerCommandMsg *)msg)->getPlayerIndex(); break;
		case NETCOMMANDTYPE_CHAT:
			c.playerMask = ((NetChatCommandMsg *)msg)->getPlayerMask();
			textToWire(((NetChatCommandMsg *)msg)->getText(), c);
			break;
		case NETCOMMANDTYPE_DISCONNECTCHAT: textToWire(((NetDisconnectChatCommandMsg *)msg)->getText(), c); break;
		case NETCOMMANDTYPE_PROGRESS: c.slotArg = ((NetProgressCommandMsg *)msg)->getPercentage(); break;
		case NETCOMMANDTYPE_DISCONNECTPLAYER:
			c.slotArg = ((NetDisconnectPlayerCommandMsg *)msg)->getDisconnectSlot();
			c.u32 = ((NetDisconnectPlayerCommandMsg *)msg)->getDisconnectFrame();
			break;
		case NETCOMMANDTYPE_DISCONNECTVOTE:
			c.slotArg = ((NetDisconnectVoteCommandMsg *)msg)->getSlot();
			c.u32 = ((NetDisconnectVoteCommandMsg *)msg)->getVoteFrame();
			break;
		case NETCOMMANDTYPE_DISCONNECTFRAME: c.u32 = ((NetDisconnectFrameCommandMsg *)msg)->getDisconnectFrame(); break;
		case NETCOMMANDTYPE_DISCONNECTSCREENOFF: c.u32 = ((NetDisconnectScreenOffCommandMsg *)msg)->getNewFrame(); break;
		case NETCOMMANDTYPE_FRAMERESENDREQUEST: c.u32 = ((NetFrameResendRequestCommandMsg *)msg)->getFrameToResend(); break;
		case NETCOMMANDTYPE_KEEPALIVE: case NETCOMMANDTYPE_LOADCOMPLETE: case NETCOMMANDTYPE_TIMEOUTSTART:
		case NETCOMMANDTYPE_DISCONNECTKEEPALIVE:
			break;
		default:
			return false;	// acknowledgements and the packet router's queries: not on the network
	}
	return true;
}

/// The engine's command from plain data (already checked by the online thread).
static NetCommandMsg *fromWire(const WireCmd &c)
{
	NetCommandMsg *m = NULL;
	switch (c.type) {
		case P2P::W_FRAMEINFO: { NetFrameCommandMsg *x = newInstance(NetFrameCommandMsg); x->setCommandCount(c.count); m = x; break; }
		case P2P::W_GAMECOMMAND: {
			NetGameCommandMsg *x = newInstance(NetGameCommandMsg);
			x->setGameMessageType((GameMessage::Type)c.gameType);
			for (int i = 0; i < c.argCount; ++i) {
				const P2P::WireArg &w = c.args[i];
				GameMessageArgumentType a;
				memset(&a, 0, sizeof(a));
				switch (w.type) {
					case ARGUMENTDATATYPE_INTEGER: a.integer = w.i[0]; break;
					case ARGUMENTDATATYPE_REAL: a.real = w.f[0]; break;
					case ARGUMENTDATATYPE_BOOLEAN: a.boolean = w.i[0] ? TRUE : FALSE; break;
					case ARGUMENTDATATYPE_OBJECTID: a.objectID = (ObjectID)w.i[0]; break;
					case ARGUMENTDATATYPE_DRAWABLEID: a.drawableID = (DrawableID)w.i[0]; break;
					case ARGUMENTDATATYPE_TEAMID: a.teamID = (UnsignedInt)w.i[0]; break;
					case ARGUMENTDATATYPE_LOCATION: a.location.x = w.f[0]; a.location.y = w.f[1]; a.location.z = w.f[2]; break;
					case ARGUMENTDATATYPE_PIXEL: a.pixel.x = w.i[0]; a.pixel.y = w.i[1]; break;
					case ARGUMENTDATATYPE_PIXELREGION: a.pixelRegion.lo.x = w.i[0]; a.pixelRegion.lo.y = w.i[1]; a.pixelRegion.hi.x = w.i[2]; a.pixelRegion.hi.y = w.i[3]; break;
					case ARGUMENTDATATYPE_TIMESTAMP: a.timestamp = (UnsignedInt)w.i[0]; break;
					case ARGUMENTDATATYPE_WIDECHAR: a.wChar = (WideChar)w.i[0]; break;
					default: break;
				}
				x->addArgument((GameMessageArgumentDataType)w.type, a);
			}
			m = x;
			break;
		}
		case P2P::W_PLAYERLEAVE: { NetPlayerLeaveCommandMsg *x = newInstance(NetPlayerLeaveCommandMsg); x->setLeavingPlayerID(c.slotArg); m = x; break; }
		case P2P::W_RUNAHEADMETRICS: { NetRunAheadMetricsCommandMsg *x = newInstance(NetRunAheadMetricsCommandMsg); x->setAverageLatency(c.latency); x->setAverageFps(c.fps); m = x; break; }
		case P2P::W_RUNAHEAD: { NetRunAheadCommandMsg *x = newInstance(NetRunAheadCommandMsg); x->setRunAhead(c.runAhead); x->setFrameRate(c.frameRate); m = x; break; }
		case P2P::W_DESTROYPLAYER: { NetDestroyPlayerCommandMsg *x = newInstance(NetDestroyPlayerCommandMsg); x->setPlayerIndex(c.u32); m = x; break; }
		case P2P::W_KEEPALIVE: m = newInstance(NetKeepAliveCommandMsg); break;
		case P2P::W_DISCONNECTKEEPALIVE: m = newInstance(NetDisconnectKeepAliveCommandMsg); break;
		case P2P::W_CHAT: { NetChatCommandMsg *x = newInstance(NetChatCommandMsg); x->setText(textFromWire(c)); x->setPlayerMask(c.playerMask); m = x; break; }
		case P2P::W_DISCONNECTCHAT: { NetDisconnectChatCommandMsg *x = newInstance(NetDisconnectChatCommandMsg); x->setText(textFromWire(c)); m = x; break; }
		case P2P::W_PROGRESS: { NetProgressCommandMsg *x = newInstance(NetProgressCommandMsg); x->setPercentage(c.slotArg); m = x; break; }
		case P2P::W_LOADCOMPLETE: m = newInstance(NetCommandMsg); m->setNetCommandType(NETCOMMANDTYPE_LOADCOMPLETE); break;
		case P2P::W_TIMEOUTSTART: m = newInstance(NetCommandMsg); m->setNetCommandType(NETCOMMANDTYPE_TIMEOUTSTART); break;
		case P2P::W_DISCONNECTPLAYER: { NetDisconnectPlayerCommandMsg *x = newInstance(NetDisconnectPlayerCommandMsg); x->setDisconnectSlot(c.slotArg); x->setDisconnectFrame(c.u32); m = x; break; }
		case P2P::W_DISCONNECTVOTE: { NetDisconnectVoteCommandMsg *x = newInstance(NetDisconnectVoteCommandMsg); x->setSlot(c.slotArg); x->setVoteFrame(c.u32); m = x; break; }
		case P2P::W_DISCONNECTFRAME: { NetDisconnectFrameCommandMsg *x = newInstance(NetDisconnectFrameCommandMsg); x->setDisconnectFrame(c.u32); m = x; break; }
		case P2P::W_DISCONNECTSCREENOFF: { NetDisconnectScreenOffCommandMsg *x = newInstance(NetDisconnectScreenOffCommandMsg); x->setNewFrame(c.u32); m = x; break; }
		case P2P::W_FRAMERESENDREQUEST: { NetFrameResendRequestCommandMsg *x = newInstance(NetFrameResendRequestCommandMsg); x->setFrameToResend(c.u32); m = x; break; }
		default: return NULL;
	}
	m->setPlayerID(c.slot);
	m->setID(c.id);
	m->setExecutionFrame(c.frame);
	m->m_p2pSigned = c.signedBy;
	m->m_p2pSeq = c.seq;
	memcpy(m->m_p2pSig, c.sig, 64);
	return m;
}

void send(NetCommandMsg *msg, int slot, UnsignedByte relay)
{
	if (!s_active || slot < 0 || slot >= 8) return;
	WireCmd c;
	if (!toWire(msg, c)) return;
	c.relay = relay;
	const bool mine = !msg->m_p2pSigned && (Int)msg->getPlayerID() == s_localSlot;
	if (!mine && !msg->m_p2pSigned && c.type != P2P::W_KEEPALIVE) return;	// (someone else's command without its signature: never)
	Online::matchSend(slot, c);
	if (mine && c.signedBy) {
		// signed once: the same command going to several players carries the same signature
		msg->m_p2pSigned = TRUE;
		msg->m_p2pSeq = c.seq;
		memcpy(msg->m_p2pSig, c.sig, 64);
	}
}

NetCommandRef *receive()
{
	if (!s_active) return NULL;
	WireCmd c;
	while (Online::matchReceive(c)) {
		if (c.type == 0) continue;	// (observer frame markers are for the replay feed)
		if (c.type == P2P::W_PLAYERLEAVE && c.slotArg == 0 && s_localSlot != 0) { s_routerLeft = true; continue; }	// (the host left: see routerLeft())
		if (s_routerLeft) continue;
		NetCommandMsg *m = fromWire(c);
		if (!m) continue;
		NetCommandRef *ref = NEW_NETCOMMANDREF(m);	// (attaches)
		m->detach();	// (the reference owns it now)
		ref->setRelay(c.relay);
		return ref;
	}
	return NULL;
}

// ---- observing

static std::chrono::steady_clock::time_point s_observeStart;
void beginObserve(int elapsedSeconds) { s_observeLeaving = false; s_observing = true; s_observed.clear(); s_sealed = 0; s_observeStart = std::chrono::steady_clock::now() - std::chrono::seconds(std::max(0, std::min(180, elapsedSeconds))); }
int observeCountdown()
{
	if (!s_observing || s_sealed > 0) return -1;	// (the match is showing: no countdown)
	const long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - s_observeStart).count();
	return (int)std::max(0LL, (180000 - ms + 999) / 1000);	// (the host holds the match back 3 minutes from its start)
}
Bool observing() { return s_observing ? TRUE : FALSE; }
void observeSealForTest(UnsignedInt frame) { if (frame > s_sealed) s_sealed = frame; }

void observeFeed()
{
	if (!s_observing) return;
	WireCmd c;
	while (Online::matchReceive(c)) {
		if (c.type == 0) { if (c.frame > s_sealed) s_sealed = c.frame; continue; }	// (a frame marker)
		if ((c.type != P2P::W_GAMECOMMAND && c.type != P2P::W_DESTROYPLAYER) || c.frame <= s_sealed || s_observed.size() > 200000) continue;	// (late or too much: dropped)
		s_observed.push_back(c);
	}
}

void observeLeave() { s_observeLeaving = true; }
Bool observeWaiting(UnsignedInt frame) { return s_observing && !s_observeLeaving && frame > 0 && frame > s_sealed ? TRUE : FALSE; }

void observeAppend(UnsignedInt frame)
{
	if (!s_observing || !ThePlayerList) return;
	for (auto it = s_observed.begin(); it != s_observed.end();) {
		if (it->frame > frame) { ++it; continue; }
		if (it->frame == frame && it->type == P2P::W_DESTROYPLAYER) {	// (a player who left: destroyed, as for the players)
			AsciiString name;
			name.format("player%d", (Int)it->u32);
			if (Player *p = it->u32 < 8 ? ThePlayerList->findPlayerWithNameKey(TheNameKeyGenerator->nameToKey(name)) : NULL) {
				GameMessage *msg = newInstance(GameMessage)(GameMessage::MSG_SELF_DESTRUCT);
				msg->appendBooleanArgument(FALSE);
				msg->friend_setPlayerIndex(p->getPlayerIndex());
				TheCommandList->appendMessage(msg);
			}
		} else if (it->frame == frame && it->slot < 8 && it->gameType != GameMessage::MSG_LOGIC_CRC) {	// (the players' CRCs: not compared here)
			AsciiString name;
			name.format("player%d", (Int)it->slot);
			Player *p = ThePlayerList->findPlayerWithNameKey(TheNameKeyGenerator->nameToKey(name));
			if (p) {
				GameMessage *msg = newInstance(GameMessage)((GameMessage::Type)it->gameType);
				msg->friend_setPlayerIndex(p->getPlayerIndex());
				for (int i = 0; i < it->argCount; ++i) {
					const P2P::WireArg &w = it->args[i];
					switch (w.type) {
						case ARGUMENTDATATYPE_INTEGER: msg->appendIntegerArgument(w.i[0]); break;
						case ARGUMENTDATATYPE_REAL: msg->appendRealArgument(w.f[0]); break;
						case ARGUMENTDATATYPE_BOOLEAN: msg->appendBooleanArgument(w.i[0] ? TRUE : FALSE); break;
						case ARGUMENTDATATYPE_OBJECTID: msg->appendObjectIDArgument((ObjectID)w.i[0]); break;
						case ARGUMENTDATATYPE_DRAWABLEID: msg->appendDrawableIDArgument((DrawableID)w.i[0]); break;
						case ARGUMENTDATATYPE_TEAMID: msg->appendTeamIDArgument((UnsignedInt)w.i[0]); break;
						case ARGUMENTDATATYPE_LOCATION: { Coord3D l; l.x = w.f[0]; l.y = w.f[1]; l.z = w.f[2]; msg->appendLocationArgument(l); break; }
						case ARGUMENTDATATYPE_PIXEL: { ICoord2D px; px.x = w.i[0]; px.y = w.i[1]; msg->appendPixelArgument(px); break; }
						case ARGUMENTDATATYPE_PIXELREGION: { IRegion2D r; r.lo.x = w.i[0]; r.lo.y = w.i[1]; r.hi.x = w.i[2]; r.hi.y = w.i[3]; msg->appendPixelRegionArgument(r); break; }
						case ARGUMENTDATATYPE_TIMESTAMP: msg->appendTimestampArgument((UnsignedInt)w.i[0]); break;
						case ARGUMENTDATATYPE_WIDECHAR: msg->appendWideCharArgument((WideChar)w.i[0]); break;
						default: break;
					}
				}
				if (replayMessageAllowed(msg)) TheCommandList->appendMessage(msg);
				else msg->deleteInstance();
			}
		}
		it = s_observed.erase(it);
	}
}

Bool replayMessageAllowed(GameMessage *msg)
{
	const Int type = msg->getType();
	if (type < GameMessage::MSG_BEGIN_NETWORK_MESSAGES || type > GameMessage::MSG_END_NETWORK_MESSAGES) return FALSE;
	if (msg->getArgumentCount() > P2P::MAX_ARGS) return FALSE;
	WireCmd c;
	gameMessageToWire(msg, c);
	std::string why;
	return P2P::checkGameCommand(c, why) ? TRUE : FALSE;
}

} // namespace P2PEngine

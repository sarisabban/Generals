/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pengine.h: the engine's lockstep commands <-> online play (main thread only); see
**	p2pengine.cpp.
*/
#pragma once
#ifndef PORT_P2PENGINE_H
#define PORT_P2PENGINE_H

#include "basetype.h"

class NetCommandMsg;
class GameMessage;
class NetCommandRef;

namespace P2PEngine {

/// An online match is running; `localSlot` is this player's slot (-1 for an observer).
void begin(int localSlot);
void end();
bool active();
/// Send one of the engine's commands to the player in `slot` (Connection::doSend).
void send(NetCommandMsg *msg, int slot, UnsignedByte relay);
/// The next command that arrived (ConnectionManager::doRelay), or NULL. The caller owns it.
NetCommandRef *receive();
/// The host (the packet router) left the match: its leaving was not passed to the engine (with
/// no router the engine would fail); the game ends instead (termonline.h).
Bool routerLeft();

/// A command read from a replay file may be played (plan 11.3): the same checks as commands
/// from the network (only the allowed game messages, in their exact shape).
Bool replayMessageAllowed(GameMessage *msg);

// ---- watching an online match (plan 9): the replay player, fed live, 3 minutes behind
/// Start taking the host's delayed command stream.
void beginObserve(int elapsedSeconds = 0);	///< elapsedSeconds: how long the match has gone on (a late watcher)
/// Watching, before the match shows (it is held back 3 minutes): the seconds left; else -1.
int observeCountdown();
/// The watcher is leaving: the game stops waiting for the host's commands (so it can be ended).
void observeLeave();
/// Main thread, every frame: the commands that arrived (and the frame sealed so far).
void observeFeed();
/// The logic must wait before running `frame`: not all of its commands have arrived yet.
Bool observeWaiting(UnsignedInt frame);
/// The recorder, at the start of `frame`: append that frame's commands to TheCommandList.
void observeAppend(UnsignedInt frame);
Bool observing();
/// Tests only (PORT_TEST_LIVE): mark frames up to `frame` as complete.
void observeSealForTest(UnsignedInt frame);

} // namespace P2PEngine

#endif

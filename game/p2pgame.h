/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	p2pgame.h: the setup of the online game being played, for the engine.
*/
#pragma once
#ifndef PORT_P2PGAME_H
#define PORT_P2PGAME_H

#include "unicodestring.h"

class GameInfo;

/// The online game being set up or played (peer to peer, p2pmatch.cpp), or NULL when no
/// online game is running. The engine reads it where it used to ask the LAN code.
extern GameInfo *TheP2PGame;

/// After an out-of-sync: the player(s) whose game differed from the majority's (3 or more
/// players), else empty (plan 8.4).
extern UnicodeString TheP2PDesyncPlayer;

#endif

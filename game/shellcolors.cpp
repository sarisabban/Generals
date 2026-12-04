#include "compat.h"
/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	shellcolors.cpp: see shellcolors.h.
*/
#include "prerts.h"
#include "shellcolors.h"

const Color playerColor = GameMakeColor(255, 255, 255, 255);
const Color gameColor = GameMakeColor(255, 255, 255, 255);
const Color gameInProgressColor = GameMakeColor(128, 128, 128, 255);
const Color chatNormalColor = GameMakeColor(50, 215, 230, 255);
const Color chatActionColor = GameMakeColor(255, 0, 255, 255);
const Color chatLocalNormalColor = GameMakeColor(255, 128, 0, 255);
const Color chatLocalActionColor = GameMakeColor(128, 255, 255, 255);
const Color chatSystemColor = GameMakeColor(255, 255, 255, 255);
const Color acceptTrueColor = GameMakeColor(0, 255, 0, 255);
const Color acceptFalseColor = GameMakeColor(255, 0, 0, 255);

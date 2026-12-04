/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	shellcolors.h: the chat and lobby colours of the engine's window-layout menus (they were
**	in the LAN lobby code, which online play no longer uses).
*/
#pragma once
#ifndef PORT_SHELLCOLORS_H
#define PORT_SHELLCOLORS_H

#include "color.h"

extern const Color playerColor;
extern const Color gameColor;
extern const Color gameInProgressColor;
extern const Color chatNormalColor;
extern const Color chatActionColor;
extern const Color chatLocalNormalColor;
extern const Color chatLocalActionColor;
extern const Color chatSystemColor;
extern const Color acceptTrueColor;
extern const Color acceptFalseColor;

#endif

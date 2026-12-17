/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	embedded.h: the standalone programs (binaries.sh), one file per system with the game's content
**	built in. At start, prepare() writes the content into a "Generals-data" folder next to the
**	program, laid out like the game's own folder (game/ and user/), and starts the game there.
**	play.sh builds embedded.cpp without content: prepare() then does nothing.
*/
#pragma once
#ifndef PORT_EMBEDDED_H
#define PORT_EMBEDDED_H

#include <string>

namespace Embedded {

/// Is the game's content built into this program?
bool active();

/// The standalone program: write the built-in files into Generals-data (when they changed), make
/// it the game's folder and go into Generals-data/game. Returns false (with `error` set) when the
/// files cannot be written. Does nothing in a play.sh build.
bool prepare(std::string &error);

/// The built-in content.big as written by prepare() ("" in a play.sh build).
std::string contentPath();

} // namespace Embedded

#endif

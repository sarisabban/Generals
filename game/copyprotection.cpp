#include "compat.h"
/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2025 Electronic Arts Inc.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

////////////////////////////////////////////////////////////////////////////////
//																																						//
//  (c) 2001-2003 Electronic Arts Inc.																				//
//																																						//
////////////////////////////////////////////////////////////////////////////////

// FILE: CopyProtection.cpp //////////////////////////////////////////////////
// Author: Matthew D. Campbell
// Taken From: Denzil Long's code in Tiberian Sun, by way of Yuri's Revenge
//////////////////////////////////////////////////////////////////////////////

#include "prerts.h"	// This must go first in EVERY cpp file int the GameEngine

#include "copyprotection.h"

// PORT: the SafeDisk/launcher handshake does not exist on the new platforms.
// The interface is kept so the call sites compile; every check succeeds.

#ifdef DO_COPY_PROTECTION

LPVOID CopyProtect::s_protectedData = NULL;

Bool CopyProtect::isLauncherRunning(void) { return TRUE; }
Bool CopyProtect::notifyLauncher(void) { return TRUE; }
void CopyProtect::checkForMessage(UINT, LPARAM) {}
Bool CopyProtect::validate(void) { return TRUE; }
void CopyProtect::shutdown(void) {}

#endif // DO_COPY_PROTECTION

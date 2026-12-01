/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	pdynlib.h: loading shared libraries (plugins such as the debug and
**	particle editor windows). "Foo.dll" maps to Foo.dll / libFoo.dylib /
**	libFoo.so; the executable's directory is searched first.
*/
#pragma once
#ifndef PORT_PLATFORM_PDYNLIB_H
#define PORT_PLATFORM_PDYNLIB_H

namespace Platform {
void *LoadDynamicLibrary(const char *name);
void *GetDynamicSymbol(void *library, const char *symbol);
bool FreeDynamicLibrary(void *library);
} // namespace Platform

#endif

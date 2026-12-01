/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	pfs.h: file system access with Windows path semantics on every OS.
**	The game and its data use paths like "Data\INI\Object\AmericaTank.ini"
**	with arbitrary letter case. ResolvePath() turns such a path into a native
**	one: separators become '/', and on case-sensitive file systems every
**	component is matched case-insensitively against what is on disk.
*/
#pragma once
#ifndef PORT_PLATFORM_PFS_H
#define PORT_PLATFORM_PFS_H

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace Platform {

/// Native path for a Windows-style path. If nothing on disk matches, the
/// result keeps the unmatched components as given (so files can be created).
std::string ResolvePath(const char *path);

/// Forget cached directory listings (called automatically by the mutating
/// functions below; call it if files are created through other means).
void InvalidatePathCache();

bool FileExists(const char *path);
bool IsDirectory(const char *path);
bool DeleteFile(const char *path);
bool MoveFile(const char *from, const char *to);
bool CreateDirectory(const char *path);
bool RemoveDirectory(const char *path);
int64_t FileSize(const char *path);			///< -1 if missing
int64_t FileModifiedTime(const char *path);	///< seconds since 1970, -1 if missing

std::string GetCurrentDir();
bool SetCurrentDir(const char *path);

/// Directory entry for ListDirectory.
struct DirEntry {
	std::string name;
	bool isDirectory;
	int64_t size;
	int64_t modifiedTime;
};

/// Entries of `dir` whose names match the Windows wildcard `pattern`
/// ('*' and '?', case-insensitive). "." and ".." are never returned.
std::vector<DirEntry> ListDirectory(const char *dir, const char *pattern = "*");

/// Case-insensitive Windows wildcard match.
bool WildcardMatch(const char *pattern, const char *name);

/// fopen with ResolvePath applied.
FILE *OpenFile(const char *path, const char *mode);

/// The one folder the game writes to: user data, settings, caches. It is
/// $PORT_DATA_ROOT if set, else <source checkout>/UserData when the program
/// lives anywhere inside the checkout, else UserData next to the executable.
/// Nothing is ever written to the user's profile or system folders.
std::string DataRoot();

/// DataRoot()/<appName> (created); replaces %APPDATA% / Application Support.
std::string UserDataDir(const char *appName);

/// The folder the program is in (empty when unknown).
std::string ExecutableDir();

/// Stand-ins for the shell's Documents and Desktop folders (both in DataRoot()).
std::string DocumentsDir();
std::string DesktopDir();

} // namespace Platform

#endif

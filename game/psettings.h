/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	psettings.h: replacement for the Windows registry. Keys are registry-style
**	paths ("SOFTWARE\Electronic Arts\EA Games\...", case-insensitive) holding
**	named DWORD, string or binary values. Everything is kept in memory and
**	written to a human-readable text file in the user data directory.
*/
#pragma once
#ifndef PORT_PLATFORM_PSETTINGS_H
#define PORT_PLATFORM_PSETTINGS_H

#include <cstdint>
#include <string>
#include <vector>

namespace Platform {
namespace Settings {

enum class Type { None, Dword, String, Binary };

/// Load the store from `file` (created on first Flush if missing). Calling any
/// other function first loads from the default location
/// UserDataDir("Command and Conquer Generals Zero Hour")/settings.reg.
void Load(const char *file);
/// Write pending changes to disk. Called automatically after every change.
void Flush();

bool KeyExists(const char *key);
void CreateKey(const char *key);
void DeleteKeyTree(const char *key);
/// Names of the direct sub-keys of `key`.
std::vector<std::string> SubKeys(const char *key);

Type ValueType(const char *key, const char *name);
std::vector<std::string> ValueNames(const char *key);
void DeleteValue(const char *key, const char *name);

bool GetDword(const char *key, const char *name, uint32_t &out);
void SetDword(const char *key, const char *name, uint32_t value);
bool GetString(const char *key, const char *name, std::string &out);	///< UTF-8
void SetString(const char *key, const char *name, const std::string &value);
bool GetBinary(const char *key, const char *name, std::vector<uint8_t> &out);
void SetBinary(const char *key, const char *name, const void *data, size_t size);

} // namespace Settings
} // namespace Platform

#endif

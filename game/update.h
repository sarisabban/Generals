/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	update.h: automatic updates from the game's GitHub releases.
**
**	When the game exits, checkOnExit() asks GitHub for the newest release. A release is three
**	files made by release.sh: manifest.txt (version, size and SHA-512 of the package),
**	manifest.txt.sig (the manifest signed with the developer's private key) and Generals.tar.gz
**	(the game's files). The update is accepted only when the signature matches the public key
**	built into this file's .cpp, the version is higher than the installed one and the package
**	matches the manifest. It is unpacked into user/update/new and installed by install() the
**	next time the game starts (play.sh / play.bat), before the game is built.
**
**	No update check happens when the folder is a git checkout (.git), when user/no-updates
**	exists, or when PORT_NO_UPDATE is set.
*/
#pragma once
#ifndef PORT_UPDATE_H
#define PORT_UPDATE_H

#include <cstddef>
#include <string>

namespace Update {

/// The installed version (game/version.txt), or "" for a copy that is not a release.
std::string installedVersion();

/// Check GitHub for a newer, correctly signed release and unpack it into user/update/new.
/// Prints its progress (the terminal is already given back). Never throws.
void checkOnExit();

/// Install the update in user/update/new (moving the replaced files into user/update/old).
/// Returns the process exit code: 0 installed, 1 failed (nothing changed).
int install();

// ---- the parts, exposed for the tests
/// SHA-512 of `n` bytes.
void sha512(const void *data, size_t n, unsigned char out[64]);
/// Is `sig` (an OpenSSH "SSH SIGNATURE" file) a valid signature of `message` by the release
/// key, in the release namespace?
bool verifySignature(const std::string &message, const std::string &sig);
/// The same, with another public key (the base64 part of an ssh-rsa public key line).
bool verifySignatureWithKey(const std::string &message, const std::string &sig, const std::string &publicKeyBase64);
/// Compare dotted version numbers ("1.10" > "1.9"); "" is the lowest. Invalid ones compare as "".
int compareVersions(const std::string &a, const std::string &b);
/// Unpack a .tar.gz made by release.sh into `dir` (which must not exist yet). Rejects links,
/// absolute paths, "..", the folders user/ and .git/, and anything outside the "Generals/"
/// top folder. Returns "" on success, else the reason.
std::string unpack(const std::string &tgz, const std::string &dir);

} // namespace Update

#endif

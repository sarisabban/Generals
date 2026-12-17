/*
**	Generals - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	embedded.cpp: the standalone programs' built-in files (see embedded.h).
**	binaries.sh compiles this file with PORT_EMBED_DIR (the folder holding content.big and
**	cacert.pem, built into the program with the assembler's .incbin) and PORT_EMBED_VERSION;
**	play.sh compiles it without them.
*/
#include "embedded.h"
#include "pfs.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace fs = std::filesystem;

#if defined(PORT_EMBED_DIR)
// ------------------------------------------------------------------ the files, in the program
#if defined(__APPLE__)
#define EMBED_SYM(x) "_" #x
#define EMBED_SECTION ".section __TEXT,__const\n"
#elif defined(_WIN32)
#define EMBED_SYM(x) #x
#define EMBED_SECTION ".section .rdata,\"dr\"\n"
#else
#define EMBED_SYM(x) #x
#define EMBED_SECTION ".section .rodata\n"
#endif
#define EMBED_FILE(name, file) \
	__asm__(EMBED_SECTION ".p2align 4\n" \
		".globl " EMBED_SYM(name) "\n" EMBED_SYM(name) ":\n" \
		".incbin \"" PORT_EMBED_DIR "/" file "\"\n" \
		".globl " EMBED_SYM(name##_end) "\n" EMBED_SYM(name##_end) ":\n" \
		".byte 0\n.text\n");

EMBED_FILE(port_embed_content, "content.big")
EMBED_FILE(port_embed_cacert, "cacert.pem")

extern "C" const unsigned char port_embed_content[], port_embed_content_end[];
extern "C" const unsigned char port_embed_cacert[], port_embed_cacert_end[];

#if !defined(PORT_EMBED_VERSION)
#define PORT_EMBED_VERSION ""	// (no version given: the game shows DEV)
#endif

namespace Embedded {

static std::string s_content;

bool active() { return true; }
std::string contentPath() { return s_content; }

static fs::path toPath(const std::string &s) { return fs::path(std::u8string(s.begin(), s.end())); }
static std::string fromPath(const fs::path &p) { const auto u = p.u8string(); return std::string(u.begin(), u.end()); }

// write `data` to `p` unless it already holds exactly that (a new file replaces the old one whole)
static bool writeIfChanged(const fs::path &p, std::string_view data)
{
	std::error_code ec;
	if (fs::is_regular_file(p, ec) && fs::file_size(p, ec) == data.size()) {
		std::ifstream f(p, std::ios::binary);
		std::string have(data.size(), '\0');
		if (f.read(have.data(), (std::streamsize)have.size()) && have == data) return true;
	}
	fs::create_directories(p.parent_path(), ec);
	fs::path tmp = p;
	tmp += ".new";
	{
		std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
		if (!f.write(data.data(), (std::streamsize)data.size()) || !f.flush()) return false;
	}
	fs::rename(tmp, p, ec);
	if (ec) { fs::remove(p, ec); fs::rename(tmp, p, ec); }	// (Windows: a file in use)
	return !ec;
}

static void setEnv(const char *name, const std::string &value)
{
#if defined(_WIN32)
	_putenv_s(name, value.c_str());
#else
	setenv(name, value.c_str(), 1);
#endif
}

static std::string_view bytes(const unsigned char *a, const unsigned char *b)
{
	return std::string_view((const char *)a, (size_t)(b - a));
}

bool prepare(std::string &error)
{
	const std::string exeDir = Platform::ExecutableDir();
	if (exeDir.empty()) { error = "The program's folder could not be found."; return false; }
	const fs::path root = toPath(exeDir) / "Generals-data", game = root / "game";
	const std::string version = PORT_EMBED_VERSION;
	if (!writeIfChanged(game / "content.big", bytes(port_embed_content, port_embed_content_end)) ||
		!writeIfChanged(game / "vendor" / "cacert" / "cacert.pem", bytes(port_embed_cacert, port_embed_cacert_end)) ||
		!writeIfChanged(game / "version.txt", version.empty() ? std::string_view() : std::string_view(version + "\n"))) {
		error = "The game's files could not be written into " + fromPath(root) + ".";
		return false;
	}
	std::error_code ec;
	fs::create_directories(root / "user", ec);
	fs::current_path(game, ec);
	if (ec) { error = "The game could not start in " + fromPath(game) + "."; return false; }
	s_content = fromPath(game / "content.big");
	setEnv("PORT_DATA_ROOT", fromPath(root / "user"));	// saves, replays and settings: Generals-data/user
	setEnv("PORT_NO_UPDATE", "1");	// (the updater updates play.sh copies; a new program is downloaded instead)
	return true;
}

} // namespace Embedded

#else
// ------------------------------------------------------------------ play.sh: nothing built in
namespace Embedded {
bool active() { return false; }
bool prepare(std::string &) { return true; }
std::string contentPath() { return std::string(); }
} // namespace Embedded
#endif

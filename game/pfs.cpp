/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
*/
#include "pfs.h"

#include <filesystem>
#include <mutex>
#include <unordered_map>
#include <cstdlib>
#include <cstring>
#include <cctype>
#include <system_error>
#if defined(__APPLE__)
#	include <mach-o/dyld.h>
#elif !defined(_WIN32)
#	include <unistd.h>
#endif
#if defined(_WIN32)
#	ifndef WIN32_LEAN_AND_MEAN
#		define WIN32_LEAN_AND_MEAN
#	endif
#	include <windows.h>
// <windows.h> maps these to their A/W variants; here they are Platform's own functions
#	undef CreateDirectory
#	undef DeleteFile
#	undef MoveFile
#	undef RemoveDirectory
#endif

namespace fs = std::filesystem;

namespace Platform {

namespace {

fs::path toPath(const std::string &s) { return fs::path(std::u8string(s.begin(), s.end())); }
std::string fromPath(const fs::path &p) { auto u = p.u8string(); return std::string(u.begin(), u.end()); }

std::string lower(const std::string &s)
{
	std::string r(s);
	for (char &c : r) c = (char)tolower((unsigned char)c);
	return r;
}

#if !defined(_WIN32)
// Cache: native directory path -> (lowercase name -> real name)
// Constructed on first use: files are opened from static initialisers in other units.
std::mutex &cacheMutex() { static std::mutex *m = new std::mutex; return *m; }
std::unordered_map<std::string, std::unordered_map<std::string, std::string>> &dirCache()
{
	static auto *c = new std::unordered_map<std::string, std::unordered_map<std::string, std::string>>;
	return *c;
}
#define g_cacheMutex cacheMutex()
#define g_dirCache dirCache()

const std::unordered_map<std::string, std::string> *listing(const std::string &dir)
{
	auto it = g_dirCache.find(dir);
	if (it != g_dirCache.end()) return &it->second;
	std::error_code ec;
	fs::directory_iterator di(toPath(dir.empty() ? std::string(".") : dir), ec);
	if (ec) return nullptr;
	std::unordered_map<std::string, std::string> names;
	for (const auto &e : di) {
		std::string n = fromPath(e.path().filename());
		names.emplace(lower(n), n);
	}
	return &g_dirCache.emplace(dir, std::move(names)).first->second;
}
#endif

} // namespace

void InvalidatePathCache()
{
#if !defined(_WIN32)
	std::lock_guard<std::mutex> lock(g_cacheMutex);
	g_dirCache.clear();
#endif
}

std::string ResolvePath(const char *path)
{
	if (!path) return std::string();
	std::string p(path);
	for (char &c : p) if (c == '\\') c = '/';
#if defined(_WIN32)
	return p;
#else
	if (p.empty()) return p;
	std::error_code ec;
	if (fs::exists(toPath(p), ec)) return p;

	std::lock_guard<std::mutex> lock(g_cacheMutex);
	std::string out;
	size_t i = 0;
	if (p[0] == '/') { out = "/"; i = 1; }
	bool matching = true;
	while (i <= p.size()) {
		size_t j = p.find('/', i);
		if (j == std::string::npos) j = p.size();
		std::string comp = p.substr(i, j - i);
		if (!comp.empty()) {
			std::string real = comp;
			if (matching && comp != "." && comp != "..") {
				const auto *names = listing(out.empty() ? std::string(".") : out);
				bool found = false;
				if (names) {
					auto it = names->find(lower(comp));
					if (it != names->end()) { real = it->second; found = true; }
				}
				if (!found) matching = false;
			}
			if (!out.empty() && out.back() != '/') out += '/';
			out += real;
		}
		if (j == p.size()) break;
		i = j + 1;
	}
	if (p.back() == '/' && (out.empty() || out.back() != '/')) out += '/';
	return out;
#endif
}

bool FileExists(const char *path)
{
	std::error_code ec;
	return fs::exists(toPath(ResolvePath(path)), ec);
}

bool IsDirectory(const char *path)
{
	std::error_code ec;
	return fs::is_directory(toPath(ResolvePath(path)), ec);
}

bool DeleteFile(const char *path)
{
	std::error_code ec;
	bool ok = fs::remove(toPath(ResolvePath(path)), ec);
	InvalidatePathCache();
	return ok && !ec;
}

bool MoveFile(const char *from, const char *to)
{
	std::error_code ec;
	fs::rename(toPath(ResolvePath(from)), toPath(ResolvePath(to)), ec);
	InvalidatePathCache();
	return !ec;
}

bool CreateDirectory(const char *path)
{
	std::error_code ec;
	bool ok = fs::create_directory(toPath(ResolvePath(path)), ec);
	InvalidatePathCache();
	return ok && !ec;
}

bool RemoveDirectory(const char *path)
{
	std::error_code ec;
	bool ok = fs::remove(toPath(ResolvePath(path)), ec);
	InvalidatePathCache();
	return ok && !ec;
}

int64_t FileSize(const char *path)
{
	std::error_code ec;
	auto s = fs::file_size(toPath(ResolvePath(path)), ec);
	return ec ? -1 : (int64_t)s;
}

static int64_t toUnixSeconds(fs::file_time_type t)
{
	auto sys = std::chrono::time_point_cast<std::chrono::seconds>(
		t - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
	return (int64_t)sys.time_since_epoch().count();
}

int64_t FileModifiedTime(const char *path)
{
	std::error_code ec;
	auto t = fs::last_write_time(toPath(ResolvePath(path)), ec);
	return ec ? -1 : toUnixSeconds(t);
}

std::string GetCurrentDir()
{
	std::error_code ec;
	return fromPath(fs::current_path(ec));
}

bool SetCurrentDir(const char *path)
{
	std::error_code ec;
	fs::current_path(toPath(ResolvePath(path)), ec);
	InvalidatePathCache();
	return !ec;
}

bool WildcardMatch(const char *pat, const char *name)
{
	// Iterative '*' / '?' matcher. Windows treats "*.*" as "*", and a trailing
	// '.' matches names without an extension ("*." lists the subdirectories
	// the engine's recursive searches walk, e.g. Maps\<name>\).
	if (strcmp(pat, "*.*") == 0) pat = "*";
	size_t pl = strlen(pat);
	if (pl > 1 && pat[pl - 1] == '.' && pat[pl - 2] != '.' && !strchr(name, '.')) {
		std::string trimmed(pat, pl - 1);
		return WildcardMatch(trimmed.c_str(), name);
	}
	const char *star = nullptr, *resume = nullptr;
	while (*name) {
		if (*pat == '*') { star = pat++; resume = name; continue; }
		if (*pat == '?' || tolower((unsigned char)*pat) == tolower((unsigned char)*name)) { ++pat; ++name; continue; }
		if (star) { pat = star + 1; name = ++resume; continue; }
		return false;
	}
	while (*pat == '*') ++pat;
	return *pat == 0;
}

std::vector<DirEntry> ListDirectory(const char *dir, const char *pattern)
{
	std::vector<DirEntry> out;
	std::string d = ResolvePath(dir && *dir ? dir : ".");
	std::error_code ec;
	fs::directory_iterator di(toPath(d), ec);
	if (ec) return out;
	for (const auto &e : di) {
		std::string n = fromPath(e.path().filename());
		if (n == "." || n == "..") continue;
		if (!WildcardMatch(pattern ? pattern : "*", n.c_str())) continue;
		DirEntry de;
		de.name = n;
		de.isDirectory = e.is_directory(ec);
		de.size = de.isDirectory ? 0 : (int64_t)e.file_size(ec);
		auto t = e.last_write_time(ec);
		de.modifiedTime = ec ? 0 : toUnixSeconds(t);
		out.push_back(std::move(de));
	}
	return out;
}

FILE *OpenFile(const char *path, const char *mode)
{
	std::string p = ResolvePath(path);
	FILE *f = ::fopen(p.c_str(), mode);
	if (f && mode && (strchr(mode, 'w') || strchr(mode, 'a'))) InvalidatePathCache();
	return f;
}

// PORT: the game never writes outside its own folders. Everything it would
// put in the user's profile (Documents, AppData, Application Support,
// ~/.local/share, the desktop) goes under DataRoot() instead.
static std::string exePath()
{
#if defined(_WIN32)
	wchar_t w[4096];
	DWORD n = GetModuleFileNameW(nullptr, w, 4096);
	if (n == 0 || n >= 4096) return std::string();
	return fromPath(fs::path(std::wstring(w, n)));
#elif defined(__APPLE__)
	char buf[4096] = { 0 };
	uint32_t n = sizeof(buf);
	if (_NSGetExecutablePath(buf, &n) != 0) return std::string();
	return buf;
#else
	char buf[4096];
	ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
	if (n <= 0) return std::string();
	return std::string(buf, (size_t)n);
#endif
}

std::string ExecutableDir()
{
	const std::string exe = exePath();
	return exe.empty() ? std::string() : fromPath(toPath(exe).parent_path());
}

std::string DataRoot()
{
	static std::string root;
	static std::once_flag once;
	std::call_once(once, [] {
		if (const char *r = getenv("PORT_DATA_ROOT"); r && *r) { root = r; return; }
		std::error_code ec;
		fs::path exe = toPath(exePath());
		fs::path dir = exe.empty() ? fs::current_path(ec) : exe.parent_path();
		dir = fs::weakly_canonical(dir, ec);
		// the game's folder: <folder>/game holds the game (content.big), <folder>/user its data
		for (fs::path d = dir; !d.empty(); d = d.parent_path()) {
			if (fs::is_regular_file(d / "game" / "content.big", ec)) {
				root = fromPath(d / "user");
				return;
			}
			if (d == d.parent_path()) break;
		}
		root = fromPath(dir / "user");	// otherwise next to the program
	});
	std::error_code ec;
	fs::create_directories(toPath(root), ec);
	return root;
}

std::string UserDataDir(const char *appName)
{
	std::string base = DataRoot();
	if (appName && *appName) base += "/" + std::string(appName);
	std::error_code ec;
	fs::create_directories(toPath(base), ec);
	return base;
}

std::string DocumentsDir() { return DataRoot(); }

std::string DesktopDir()
{
	std::string d = DataRoot() + "/Desktop";
	std::error_code ec;
	fs::create_directories(toPath(d), ec);
	return d;
}

} // namespace Platform

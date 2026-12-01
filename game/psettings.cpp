/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	File format (one value per line, keys in brackets):
**	  [SOFTWARE\Electronic Arts\EA Games\Command and Conquer Generals Zero Hour]
**	  "Language"=s:english
**	  "Version"=d:65540
**	  "Blob"=b:00ff10
**	Strings escape '\\', '\n' and '"' with a backslash.
*/
#include "psettings.h"
#include "pfs.h"

#include <map>
#include <mutex>
#include <cstdio>
#include <cstring>
#include <cctype>

namespace Platform {
namespace Settings {

namespace {

struct Value {
	Type type = Type::None;
	uint32_t dword = 0;
	std::string str;
	std::vector<uint8_t> bin;
};

struct CaseLess {
	bool operator()(const std::string &a, const std::string &b) const { return strcasecmp(a.c_str(), b.c_str()) < 0; }
};

struct Key {
	std::string name;	// as first written, for display
	std::map<std::string, Value, CaseLess> values;
};

std::recursive_mutex g_mutex;
std::map<std::string, Key, CaseLess> g_keys;
std::string g_file;
bool g_loaded = false;

std::string normKey(const char *k)
{
	std::string s(k ? k : "");
	for (char &c : s) if (c == '/') c = '\\';
	while (!s.empty() && s.back() == '\\') s.pop_back();
	while (!s.empty() && s.front() == '\\') s.erase(s.begin());
	return s;
}

std::string escape(const std::string &s)
{
	std::string r;
	for (char c : s) {
		if (c == '\\' || c == '"') { r += '\\'; r += c; }
		else if (c == '\n') r += "\\n";
		else r += c;
	}
	return r;
}

std::string unescape(const std::string &s)
{
	std::string r;
	for (size_t i = 0; i < s.size(); ++i) {
		if (s[i] == '\\' && i + 1 < s.size()) { ++i; r += (s[i] == 'n') ? '\n' : s[i]; }
		else r += s[i];
	}
	return r;
}

void parse(FILE *f)
{
	char line[65536];
	Key *cur = nullptr;
	while (fgets(line, sizeof(line), f)) {
		std::string l(line);
		while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
		if (l.empty() || l[0] == ';' || l[0] == '#') continue;
		if (l[0] == '[') {
			size_t e = l.rfind(']');
			std::string k = normKey(l.substr(1, e == std::string::npos ? std::string::npos : e - 1).c_str());
			Key &key = g_keys[k];
			if (key.name.empty()) key.name = k;
			cur = &key;
			continue;
		}
		if (!cur || l[0] != '"') continue;
		// "name"=t:data   (name may contain escaped quotes)
		size_t i = 1; std::string rawName;
		while (i < l.size() && l[i] != '"') { if (l[i] == '\\' && i + 1 < l.size()) rawName += l[i++]; rawName += l[i++]; }
		if (i + 3 >= l.size() || l[i + 1] != '=' || l[i + 3] != ':') continue;
		char t = l[i + 2];
		std::string data = l.substr(i + 4);
		Value v;
		if (t == 'd') { v.type = Type::Dword; v.dword = (uint32_t)strtoul(data.c_str(), nullptr, 10); }
		else if (t == 's') { v.type = Type::String; v.str = unescape(data); }
		else if (t == 'b') {
			v.type = Type::Binary;
			for (size_t j = 0; j + 1 < data.size(); j += 2) v.bin.push_back((uint8_t)strtoul(data.substr(j, 2).c_str(), nullptr, 16));
		} else continue;
		cur->values[unescape(rawName)] = std::move(v);
	}
}

#ifndef PORT_SETTINGS_APP
#define PORT_SETTINGS_APP "Command and Conquer Generals Zero Hour"	// the original game's build defines its own
#endif

void ensureLoaded()
{
	if (g_loaded) return;
	g_loaded = true;
	if (g_file.empty())
		g_file = UserDataDir(PORT_SETTINGS_APP) + "/settings.reg";
	if (FILE *f = OpenFile(g_file.c_str(), "rb")) { parse(f); fclose(f); }
}

Value *find(const char *key, const char *name)
{
	ensureLoaded();
	auto k = g_keys.find(normKey(key));
	if (k == g_keys.end()) return nullptr;
	auto v = k->second.values.find(name ? name : "");
	return v == k->second.values.end() ? nullptr : &v->second;
}

Value &slot(const char *key, const char *name)
{
	ensureLoaded();
	std::string k = normKey(key);
	Key &kk = g_keys[k];
	if (kk.name.empty()) kk.name = k;
	return kk.values[name ? name : ""];
}

} // namespace

void Load(const char *file)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	g_keys.clear();
	g_file = file ? file : "";
	g_loaded = false;
	ensureLoaded();
}

void Flush()
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	ensureLoaded();
	std::string tmp = g_file + ".tmp";
	FILE *f = OpenFile(tmp.c_str(), "wb");
	if (!f) return;
	fputs("; Command & Conquer Generals settings (replaces the Windows registry)\n", f);
	for (auto &k : g_keys) {
		fprintf(f, "\n[%s]\n", k.second.name.c_str());
		for (auto &v : k.second.values) {
			fprintf(f, "\"%s\"=", escape(v.first).c_str());
			switch (v.second.type) {
			case Type::Dword: fprintf(f, "d:%u\n", v.second.dword); break;
			case Type::String: fprintf(f, "s:%s\n", escape(v.second.str).c_str()); break;
			case Type::Binary:
				fputs("b:", f);
				for (uint8_t b : v.second.bin) fprintf(f, "%02x", b);
				fputc('\n', f);
				break;
			default: fputs("s:\n", f); break;
			}
		}
	}
	fclose(f);
	DeleteFile(g_file.c_str());
	MoveFile(tmp.c_str(), g_file.c_str());
}

bool KeyExists(const char *key)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	ensureLoaded();
	std::string k = normKey(key);
	if (g_keys.count(k)) return true;
	// A key also exists if it has sub-keys.
	std::string prefix = k + "\\";
	for (auto &e : g_keys) if (strncasecmp(e.first.c_str(), prefix.c_str(), prefix.size()) == 0) return true;
	return false;
}

void CreateKey(const char *key)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	ensureLoaded();
	std::string k = normKey(key);
	if (!g_keys.count(k)) { g_keys[k].name = k; Flush(); }
}

void DeleteKeyTree(const char *key)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	ensureLoaded();
	std::string k = normKey(key), prefix = k + "\\";
	for (auto it = g_keys.begin(); it != g_keys.end();) {
		if (strcasecmp(it->first.c_str(), k.c_str()) == 0 || strncasecmp(it->first.c_str(), prefix.c_str(), prefix.size()) == 0)
			it = g_keys.erase(it);
		else ++it;
	}
	Flush();
}

std::vector<std::string> SubKeys(const char *key)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	ensureLoaded();
	std::string prefix = normKey(key);
	if (!prefix.empty()) prefix += "\\";
	std::vector<std::string> out;
	for (auto &e : g_keys) {
		if (strncasecmp(e.second.name.c_str(), prefix.c_str(), prefix.size()) != 0) continue;
		std::string rest = e.second.name.substr(prefix.size());
		if (rest.empty()) continue;
		std::string child = rest.substr(0, rest.find('\\'));
		bool dup = false;
		for (auto &o : out) if (strcasecmp(o.c_str(), child.c_str()) == 0) dup = true;
		if (!dup) out.push_back(child);
	}
	return out;
}

Type ValueType(const char *key, const char *name)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	Value *v = find(key, name);
	return v ? v->type : Type::None;
}

std::vector<std::string> ValueNames(const char *key)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	ensureLoaded();
	std::vector<std::string> out;
	auto k = g_keys.find(normKey(key));
	if (k != g_keys.end()) for (auto &v : k->second.values) out.push_back(v.first);
	return out;
}

void DeleteValue(const char *key, const char *name)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	ensureLoaded();
	auto k = g_keys.find(normKey(key));
	if (k != g_keys.end() && k->second.values.erase(name ? name : "")) Flush();
}

bool GetDword(const char *key, const char *name, uint32_t &out)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	Value *v = find(key, name);
	if (!v || v->type != Type::Dword) return false;
	out = v->dword;
	return true;
}

void SetDword(const char *key, const char *name, uint32_t value)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	Value &v = slot(key, name);
	v = Value(); v.type = Type::Dword; v.dword = value;
	Flush();
}

bool GetString(const char *key, const char *name, std::string &out)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	Value *v = find(key, name);
	if (!v || v->type != Type::String) return false;
	out = v->str;
	return true;
}

void SetString(const char *key, const char *name, const std::string &value)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	Value &v = slot(key, name);
	v = Value(); v.type = Type::String; v.str = value;
	Flush();
}

bool GetBinary(const char *key, const char *name, std::vector<uint8_t> &out)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	Value *v = find(key, name);
	if (!v || v->type != Type::Binary) return false;
	out = v->bin;
	return true;
}

void SetBinary(const char *key, const char *name, const void *data, size_t size)
{
	std::lock_guard<std::recursive_mutex> lock(g_mutex);
	Value &v = slot(key, name);
	v = Value(); v.type = Type::Binary;
	v.bin.assign((const uint8_t *)data, (const uint8_t *)data + size);
	Flush();
}

} // namespace Settings
} // namespace Platform

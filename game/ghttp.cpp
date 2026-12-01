#include "compat.h"
/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	ghttp.cpp: the HTTP client API (GameSpy/ghttp/ghttp.h): HTTP/1.0 GET and
**	HEAD over the platform sockets, one worker thread per request, completion
**	callbacks from ghttpThink() (or from the call itself when blocking).
**	Requests for the retired EA / GameSpy / Westwood hosts are sent to the
**	configured lobby server, which serves those files.
*/
#include "ghttp.h"
#include "wire.h"
#include "sockets.h"

#include <atomic>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

using namespace PortOnline;

namespace {

struct Request {
	GHTTPRequest id = 0;
	std::string url;
	bool head = false;
	ghttpCompletedCallback cb = nullptr;
	void *param = nullptr;
	std::atomic<bool> done{ false };
	GHTTPResult result = GHTTPSuccess;
	std::string body, headers;
};

std::mutex g_mutex;
std::map<GHTTPRequest, std::shared_ptr<Request>> g_requests;
GHTTPRequest g_nextId = 1;
std::string g_proxyHost;
uint16_t g_proxyPort = 0;
std::string g_currentHeaders;	///< headers of the request whose callback is running

bool endsWith(const std::string &s, const std::string &suffix)
{
	return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

/// True for hosts of services that no longer exist (served by the lobby server instead).
bool isRetiredHost(std::string host)
{
	for (char &c : host) c = (char)tolower((unsigned char)c);
	static const char *suffixes[] = { "ea.com", "gamespy.com", "gamespy.net", "westwood.com" };
	for (const char *s : suffixes) if (host == s || endsWith(host, std::string(".") + s)) return true;
	return false;
}

bool parseUrl(const std::string &url, std::string &host, uint16_t &port, std::string &path)
{
	std::string u = url;
	if (u.compare(0, 7, "http://") == 0) u = u.substr(7);
	else if (u.find("://") != std::string::npos) return false;
	size_t slash = u.find('/');
	std::string hostport = u.substr(0, slash);
	path = slash == std::string::npos ? "/" : u.substr(slash);
	size_t colon = hostport.find(':');
	host = hostport.substr(0, colon);
	port = 80;
	if (colon != std::string::npos) {
		int p = atoi(hostport.c_str() + colon + 1);
		if (p <= 0 || p > 65535) return false;
		port = (uint16_t)p;
	}
	return !host.empty();
}

void perform(Request &r)
{
	std::string host, path;
	uint16_t port;
	if (!parseUrl(r.url, host, port, path)) { r.result = GHTTPParseURLFailed; return; }
	std::string connectHost = host, requestTarget = path;
	uint16_t connectPort = port;
	if (isRetiredHost(host)) {
		ServerAddress(connectHost, connectPort);
	} else {
		std::lock_guard<std::mutex> l(g_mutex);
		if (!g_proxyHost.empty()) { connectHost = g_proxyHost; connectPort = g_proxyPort; requestTarget = r.url; }
	}
	uint32_t addr;
	if (!ResolveIPv4(connectHost, addr)) { r.result = GHTTPHostLookupFailed; return; }
	LineConn conn;
	if (!conn.connect(connectHost, connectPort, 5000)) { r.result = GHTTPConnectFailed; return; }
	std::string req = std::string(r.head ? "HEAD " : "GET ") + requestTarget + " HTTP/1.0\r\nHost: " + host +
		"\r\nUser-Agent: GameClient\r\nConnection: close\r\n\r\n";
	conn.sendRaw(req);
	uint64_t deadline = NowMs() + 15000;
	while (conn.isOpen() && NowMs() < deadline) {
		if (conn.hasPendingOutput()) conn.flush();
		fd_set set;
		FD_ZERO(&set);
		FD_SET((SOCKET)conn.socket(), &set);
		timeval tv = { 0, 100000 };
		if (select((int)conn.socket() + 1, &set, nullptr, nullptr, &tv) > 0) {
			if (!conn.readSome()) break;	// closed: the response is complete
		}
	}
	std::string &in = conn.inBuffer();
	size_t hend = in.find("\r\n\r\n");
	size_t skip = 4;
	if (hend == std::string::npos) { hend = in.find("\n\n"); skip = 2; }
	if (in.compare(0, 5, "HTTP/") != 0 || hend == std::string::npos) { r.result = in.empty() ? GHTTPConnectFailed : GHTTPBadResponse; return; }
	r.headers = in.substr(0, hend + skip);
	r.body = in.substr(hend + skip);
	int code = atoi(in.c_str() + in.find(' ') + 1);
	// honour Content-Length when present
	std::string lowerHeaders = r.headers;
	for (char &c : lowerHeaders) c = (char)tolower((unsigned char)c);
	size_t cl = lowerHeaders.find("content-length:");
	if (cl != std::string::npos && !r.head) {
		long len = atol(r.headers.c_str() + cl + 15);
		if (len >= 0 && (size_t)len < r.body.size()) r.body.resize((size_t)len);
		else if (len >= 0 && (size_t)len > r.body.size()) { r.result = GHTTPFileIncomplete; return; }
	}
	if (code >= 200 && code < 300) r.result = GHTTPSuccess;
	else if (code == 401) r.result = GHTTPUnauthorized;
	else if (code == 403) r.result = GHTTPForbidden;
	else if (code == 404) r.result = GHTTPFileNotFound;
	else if (code >= 500) r.result = GHTTPServerError;
	else r.result = GHTTPRequestRejected;
}

/// Runs the completion callback; returns after the buffer is disposed of.
void complete(const std::shared_ptr<Request> &r)
{
	char *buffer = (char *)malloc(r->body.size() + 1);
	if (!buffer) return;
	memcpy(buffer, r->body.data(), r->body.size());
	buffer[r->body.size()] = 0;
	{
		std::lock_guard<std::mutex> l(g_mutex);
		g_currentHeaders = r->headers;
	}
	GHTTPBool freeIt = GHTTPTrue;
	if (r->cb) freeIt = r->cb(r->id, r->result, buffer, (int)r->body.size(), r->param);
	if (freeIt) free(buffer);	// otherwise the caller owns the malloc'd buffer
	std::lock_guard<std::mutex> l(g_mutex);
	g_requests.erase(r->id);
}

GHTTPRequest start(const char *URL, bool head, GHTTPBool blocking, ghttpCompletedCallback cb, void *param)
{
	if (!URL) return GHTTPInvalidRequest;
	SocketsInit();
	auto r = std::make_shared<Request>();
	r->url = URL;
	r->head = head;
	r->cb = cb;
	r->param = param;
	{
		std::lock_guard<std::mutex> l(g_mutex);
		r->id = g_nextId++;
		g_requests[r->id] = r;
	}
	if (blocking) {
		perform(*r);
		r->done = true;
		GHTTPRequest id = r->id;
		complete(r);
		return id;
	}
	std::thread([r] { perform(*r); r->done = true; }).detach();
	return r->id;
}

} // namespace

void ghttpStartup(void) { SocketsInit(); }

void ghttpCleanup(void)
{
	std::lock_guard<std::mutex> l(g_mutex);
	g_requests.clear();	// workers keep their own reference and finish quietly
}

void ghttpThink(void)
{
	std::vector<std::shared_ptr<Request>> finished;
	{
		std::lock_guard<std::mutex> l(g_mutex);
		for (auto &kv : g_requests) if (kv.second->done) finished.push_back(kv.second);
	}
	for (auto &r : finished) complete(r);
}

GHTTPBool ghttpSetProxy(const char *server)
{
	std::lock_guard<std::mutex> l(g_mutex);
	if (!server || !*server) { g_proxyHost.clear(); g_proxyPort = 0; return GHTTPTrue; }
	std::string s = server;
	if (s.compare(0, 7, "http://") == 0) s = s.substr(7);
	size_t colon = s.rfind(':');
	g_proxyHost = s.substr(0, colon);
	g_proxyPort = colon == std::string::npos ? 80 : (uint16_t)atoi(s.c_str() + colon + 1);
	if (!g_proxyPort) g_proxyPort = 80;
	return GHTTPTrue;
}

GHTTPRequest ghttpGet(const char *URL, GHTTPBool blocking, ghttpCompletedCallback completedCallback, void *param)
{
	return start(URL, false, blocking, completedCallback, param);
}

GHTTPRequest ghttpHead(const char *URL, GHTTPBool blocking, ghttpCompletedCallback completedCallback, void *param)
{
	return start(URL, true, blocking, completedCallback, param);
}

const char *ghttpGetHeaders(GHTTPRequest request)
{
	static thread_local std::string copy;
	std::lock_guard<std::mutex> l(g_mutex);
	auto it = g_requests.find(request);
	copy = it != g_requests.end() ? it->second->headers : g_currentHeaders;
	return copy.c_str();
}

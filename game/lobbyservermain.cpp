#include "compat.h"
/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	The self-hosted lobby / stats server for online play (play.sh --server):
**	  game --lobby-server [-port N] [-bind ADDR] [-data DIR] [-www DIR] [-v]
**	                    [-mangler PORT|off] [-relay ADDR] [-relayports MIN-MAX] [-norelay]
**	                    [-noquickmatch] [-qmbot PROFILE]
*/
#include "lobby_server.h"
#include "pfs.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static std::atomic<bool> g_stop{ false };
static void onSignal(int) { g_stop = true; }

int LobbyServerMain(int argc, char **argv)	// the game program with --lobby-server
{
	PortServer::Options opt;
	opt.dataDir = Platform::UserDataDir("Server");	// PORT: default inside the data root (-data overrides)
	for (int i = 1; i < argc; ++i) {
		const char *a = argv[i];
		const char *v = i + 1 < argc ? argv[i + 1] : nullptr;
		if (!strcmp(a, "-port") && v) { opt.port = (uint16_t)atoi(v); ++i; }
		else if (!strcmp(a, "-bind") && v) { opt.bindAddress = v; ++i; }
		else if (!strcmp(a, "-data") && v) { opt.dataDir = v; ++i; }
		else if (!strcmp(a, "-www") && v) { opt.wwwDir = v; ++i; }
		else if (!strcmp(a, "-v")) opt.verbose = true;
		else if (!strcmp(a, "-mangler") && v) { opt.manglerPort = strcmp(v, "off") ? atoi(v) : -1; ++i; }
		else if (!strcmp(a, "-relay") && v) { opt.relayAddress = v; ++i; }
		else if (!strcmp(a, "-relayports") && v) {
			int lo = 0, hi = 0;
			if (sscanf(v, "%d-%d", &lo, &hi) != 2 || lo <= 0 || hi < lo || hi > 65535) { fprintf(stderr, "bad -relayports %s\n", v); return 2; }
			opt.relayPortMin = (uint16_t)lo;
			opt.relayPortMax = (uint16_t)hi;
			++i;
		}
		else if (!strcmp(a, "-norelay")) opt.relay = false;
		else if (!strcmp(a, "-noquickmatch")) opt.quickMatch = false;
		else if (!strcmp(a, "-qmbot") && v) { opt.qmBotProfile = atoi(v); ++i; }
		else {
			fprintf(stderr, "usage: %s [-port N] [-bind ADDR] [-data DIR] [-www DIR] [-v] [-mangler PORT|off]\n"
				"          [-relay PUBLIC_ADDR] [-relayports MIN-MAX] [-norelay] [-noquickmatch] [-qmbot PROFILE]\n", argv[0]);
			return 2;
		}
	}
	PortServer::LobbyServer server;
	if (!server.start(opt)) {
		fprintf(stderr, "Lobby server: cannot listen on port %u\n", (unsigned)opt.port);
		return 1;
	}
	signal(SIGINT, onSignal);
	signal(SIGTERM, onSignal);
	printf("Lobby server: listening on port %u, data in %s (Ctrl+C stops it)\n", (unsigned)server.port(), opt.dataDir.c_str());
	fflush(stdout);
	server.run(g_stop);
	server.shutdown();
	return 0;
}

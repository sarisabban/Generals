// termmain.cpp: the program's entry point. Starts the game engine in the terminal.
//   game                 play (the game data is in the current folder or next to the program)
//   game --install-update  install a downloaded update (play.sh / play.bat; see update.h)

#include "compat.h"
#include <stdlib.h>
#include <string.h>
#include <cstdio>

#include "basetype.h"
#include "criticalsection.h"
#include "globaldata.h"
#include "gameengine.h"
#include "gamememory.h"
#include "debug.h"
#include "p2pnet.h"
#include "version.h"
#include "buildversion.h"
#include "generatedversion.h"
#include "pdebug.h"
#include "term.h"
#include "termui.h"
#include "update.h"
#include "embedded.h"

// things the engine expects from the program
HINSTANCE ApplicationHInstance = NULL;
HWND ApplicationHWnd = NULL;
Bool ApplicationIsWindowed = true;
DWORD TheMessageTime = 0;
const Char *g_strFile = "data\\Generals.str";
const Char *g_csfFile = "data\\%s\\Generals.csf";
char *gAppPrefix = (char *)"";

static CriticalSection critSec1, critSec2, critSec3, critSec4, critSec5;

// a message box of the engine (fatal errors): the terminal is given back and the message printed
static Platform::MsgResult terminalMessageBox(const std::string &title, const std::string &text,
	Platform::MsgButtons buttons, Platform::MsgIcon)
{
	Term::close();
	fprintf(stderr, "%s: %s\n", title.c_str(), text.c_str());
	return buttons == Platform::MsgButtons::YesNo || buttons == Platform::MsgButtons::YesNoCancel ?
		Platform::MsgResult::Yes : Platform::MsgResult::Ok;
}

extern void GameMain(int argc, char *argv[]);

int main(int argc, char *argv[])
{
	if (argc > 1 && !strcmp(argv[1], "--install-update"))	// (play.sh / play.bat, before building)
		return Update::install();

	// the standalone program (binaries.sh): its built-in files go into Generals-data, next to it
	std::string embedError;
	if (!Embedded::prepare(embedError)) {
		fprintf(stderr, "%s\n", embedError.c_str());
		return 1;
	}

	Platform::InstallCrashHandler();
	Platform::MessageBoxOverride = terminalMessageBox;
	if (!TermUI::start()) {	// (after the crash handler: a crash gives the terminal back first)
		fprintf(stderr, "Please start the game in a terminal window.\n");
		return 1;
	}
	try {
		TheUnicodeStringCriticalSection = &critSec2;
		TheDmaCriticalSection = &critSec3;
		TheMemoryPoolCriticalSection = &critSec4;
		TheDebugLogCriticalSection = &critSec5;

		char startFolder[_MAX_PATH] = "";
		GetCurrentDirectory(sizeof(startFolder), startFolder);
		// the game data is in the current folder or next to the program
		if (GetFileAttributes("INIZH.big") == INVALID_FILE_ATTRIBUTES && GetFileAttributes("Data") == INVALID_FILE_ATTRIBUTES &&
			GetFileAttributes("content.big") == INVALID_FILE_ATTRIBUTES)
		{
			Char buffer[_MAX_PATH];
			GetModuleFileName(NULL, buffer, sizeof(buffer));
			Char *pEnd = buffer + strlen(buffer);
			while (pEnd != buffer) {
				if (*pEnd == '\\' || *pEnd == '/') { *pEnd = 0; break; }
				pEnd--;
			}
			::SetCurrentDirectory(buffer);
		}

		if (GetFileAttributes("INIZH.big") == INVALID_FILE_ATTRIBUTES && GetFileAttributes("Data\\INI") == INVALID_FILE_ATTRIBUTES &&
			GetFileAttributes("content.big") == INVALID_FILE_ATTRIBUTES)
		{
			Term::close();
			fprintf(stderr, "The game's data was not found in %s\n(it needs the expansion folder of your copy of the game).\n", startFolder);
			return 1;
		}

		// the engine's options for the terminal: no background map, no intro movies
		char *args[24];
		int n = 0;
		static char opt1[] = "-win", opt2[] = "-noshellmap", opt3[] = "-nologo", opt4[] = "-quickstart";
		args[n++] = NULL;	// argv[0] is skipped by the engine
		args[n++] = opt1; args[n++] = opt2; args[n++] = opt3; args[n++] = opt4;
		for (int i = 1; i < argc && n < 24; ++i) args[n++] = argv[i];

		DEBUG_INIT(DEBUG_FLAGS_DEFAULT);
		initMemoryManager();
		TheVersion = NEW Version;
		TheVersion->setVersion(VERSION_MAJOR, VERSION_MINOR, VERSION_BUILDNUM, VERSION_LOCALBUILDNUM,
			AsciiString(VERSION_BUILDUSER), AsciiString(VERSION_BUILDLOC),
			AsciiString(__TIME__), AsciiString(__DATE__));

		GameMain(n, args);
		Online::goOffline();	// (the online thread uses the game's memory: it stops first)

		delete TheVersion;
		TheVersion = NULL;
		shutdownMemoryManager();
		DEBUG_SHUTDOWN();
	}
	catch (...) {
		Online::goOffline();
		Term::close();
		fprintf(stderr, "The game stopped because of an unexpected error.\n");
	}
	Term::close();
	Update::checkOnExit();	// a newer signed release: downloaded now, installed at the next start
	TheUnicodeStringCriticalSection = NULL;
	TheDmaCriticalSection = NULL;
	TheMemoryPoolCriticalSection = NULL;
	fflush(stdout);
	fflush(stderr);
	std::_Exit(0);
	return 0;
}

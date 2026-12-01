#include "compat.h"
/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2025 Electronic Arts Inc.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

////////////////////////////////////////////////////////////////////////////////
//																																						//
//  (c) 2001-2003 Electronic Arts Inc.																				//
//																																						//
////////////////////////////////////////////////////////////////////////////////

// FILE: StagingRoomGameInfo.cpp //////////////////////////////////////////////////////
// Generals GameSpy GameInfo-related code
// Author: Matthew D. Campbell, July 2002

#include "prerts.h"
#include "sockets.h"	// This must go first in EVERY cpp file int the GameEngine
#include "wire.h"	// PORT: lobby server address

#include "gamestate.h"
#include "player.h"
#include "playerlist.h"
#include "playertemplate.h"
#include "randomvalue.h"
#include "scorekeeper.h"
#include "gametext.h"
#include "maputil.h"
#include "shell.h"
#include "gamelogic.h"
#include "victoryconditions.h"
#include "filetransfer.h"
#include "buddythread.h"
#include "peerdefs.h"
#include "persistentstoragethread.h"
#include "threadutils.h"
#include "gamespyoverlay.h"
#include "nat.h"
#include "networkinterface.h"

#ifdef _INTERNAL
// for occasional debugging...
//#pragma optimize("", off)
//#pragma MESSAGE("************************************** WARNING, optimization disabled for debugging purposes")
#endif

// GameSpyGameSlot -------------------------------------------

GameSpyGameSlot::GameSpyGameSlot()
{
	GameSlot();
	m_gameSpyLogin.clear();
	m_gameSpyLocale.clear();
	m_profileID = 0;
	m_wins = 0;
	m_losses = 0;
	m_rankPoints = 0;
	m_favoriteSide = 0;
	m_pingInt = 0;
	// Added By Sadullah Nader
	// Initializations missing and needed
	m_profileID = 0;
	m_pingStr.clear();
}

// Helper Functions ----------------------------------------

/***********************************************************************************************
 * GetLocalChatConnectionAddress -- Which local address do we use to talk to the chat server?
 *
 * PORT: the original walked the TCP connection table through the Windows SNMP
 * MIB-II extension. Connecting a UDP socket to the server makes the OS choose the
 * route without sending anything; getsockname() then reports the local address.
 ***********************************************************************************************/
Bool GetLocalChatConnectionAddress(AsciiString serverName, UnsignedShort serverPort, UnsignedInt& localIP)
{
	// PORT: the GameSpy chat servers are gone; route through the configured lobby server instead.
	UnsignedInt serverAddr = 0;
	HOSTENT *host = gethostbyname(serverName.str());
	if (host && host->h_length == 4 && host->h_addr_list[0])
		memcpy(&serverAddr, host->h_addr_list[0], 4);
	else
	{
		std::string lobbyHost;
		uint16_t lobbyPort;
		PortOnline::ServerAddress(lobbyHost, lobbyPort);
		if (!PortOnline::ResolveIPv4(lobbyHost, serverAddr))
			return false;
		serverPort = lobbyPort;
	}

	SOCKET sock = socket(AF_INET, SOCK_DGRAM, 0);
	if (sock == INVALID_SOCKET)
		return false;

	struct sockaddr_in remote;
	memset(&remote, 0, sizeof(remote));
	remote.sin_family = AF_INET;
	remote.sin_port = htons(serverPort);
	remote.sin_addr.s_addr = serverAddr;

	Bool ok = false;
	if (connect(sock, (struct sockaddr *)&remote, sizeof(remote)) == 0)
	{
		struct sockaddr_in local;
		socklen_t len = sizeof(local);
		if (getsockname(sock, (struct sockaddr *)&local, &len) == 0 && local.sin_addr.s_addr != 0)
		{
			localIP = local.sin_addr.s_addr;	// PORT: network byte order, as the MIB-II code returned (callers ntohl it)
			ok = true;
			DEBUG_LOG(("Using address 0x%8.8X to talk to chat server\n", localIP));
		}
	}
	closesocket(sock);
	return ok;
}

// GameSpyGameSlot ----------------------------------------

void GameSpyGameSlot::setPingString( AsciiString pingStr )
{
	m_pingStr = pingStr;
	m_pingInt = TheGameSpyInfo->getPingValue(pingStr);
}

// GameSpyStagingRoom ----------------------------------------

GameSpyStagingRoom::GameSpyStagingRoom()
{
	cleanUpSlotPointers();

	setLocalIP(0);
	m_transport = NULL;

	m_localName = "localhost";

	m_ladderIP.clear();
	m_ladderPort = 0;
}

void GameSpyStagingRoom::cleanUpSlotPointers( void )
{
	for (Int i = 0; i< MAX_SLOTS; ++i)
		setSlotPointer(i, &m_GameSpySlot[i]);
}

GameSpyGameSlot * GameSpyStagingRoom::getGameSpySlot( Int index )
{
	GameSlot *slot = getSlot(index);
	DEBUG_ASSERTCRASH(slot && (slot == &(m_GameSpySlot[index])), ("Bad game slot pointer\n"));
	return (GameSpyGameSlot *)slot;
}

void GameSpyStagingRoom::init( void )
{
	GameInfo::init();
}

void GameSpyStagingRoom::setPingString( AsciiString pingStr )
{
	m_pingStr = pingStr;
	m_pingInt = TheGameSpyInfo->getPingValue(pingStr);
}

Bool GameSpyStagingRoom::amIHost( void ) const
{
	DEBUG_ASSERTCRASH(m_inGame, ("Looking for game slot while not in game"));
	if (!m_inGame)
		return false;

	return getConstSlot(0)->isPlayer(m_localName);
}

void GameSpyStagingRoom::resetAccepted( void )
{
	GameInfo::resetAccepted();

	if (amIHost())
	{
		/*
		peerStateChanged(TheGameSpyChat->getPeer());
		m_hasBeenQueried = false;
		DEBUG_LOG(("resetAccepted() called peerStateChange()\n"));
		*/
	}
}

Int GameSpyStagingRoom::getLocalSlotNum( void ) const
{
	DEBUG_ASSERTCRASH(m_inGame, ("Looking for local game slot while not in game"));
	if (!m_inGame)
		return -1;

	AsciiString localName = TheGameSpyInfo->getLocalName();

	for (Int i=0; i<MAX_SLOTS; ++i)
	{
		const GameSlot *slot = getConstSlot(i);
		if (slot == NULL) {
			continue;
		}
		if (slot->isPlayer(localName))
			return i;
	}
	return -1;
}

void GameSpyStagingRoom::startGame(Int gameID)
{
	DEBUG_ASSERTCRASH(m_inGame, ("Starting a game while not in game"));
	DEBUG_LOG(("GameSpyStagingRoom::startGame - game id = %d\n", gameID));
	DEBUG_ASSERTCRASH(m_transport == NULL, ("m_transport is not NULL when it should be"));
	DEBUG_ASSERTCRASH(TheNAT == NULL, ("TheNAT is not NULL when it should be"));

	UnsignedInt localIP = TheGameSpyInfo->getInternalIP();
	setLocalIP(localIP);

	if (TheNAT != NULL) {
		delete TheNAT;
		TheNAT = NULL;
	}

	// fill in GS-specific info
	Int numHumans = 0;
	for (Int i=0; i<MAX_SLOTS; ++i)
	{
		if (m_GameSpySlot[i].isHuman())
		{
			++numHumans;
			AsciiString gsName;
			gsName.translate( m_GameSpySlot[i].getName() );
			m_GameSpySlot[i].setLoginName( gsName );

			if (m_isQM)
			{
				if (getLocalSlotNum() == i)
					m_GameSpySlot[i].setProfileID(TheGameSpyInfo->getLocalProfileID());  // hehe - we know our own.  the rest, they'll tell us.
			}
			else
			{
				PlayerInfoMap *pInfoMap = TheGameSpyInfo->getPlayerInfoMap();
				PlayerInfoMap::iterator it = pInfoMap->find(gsName);
				if (it != pInfoMap->end())
				{
					m_GameSpySlot[i].setProfileID(it->second.m_profileID);
					m_GameSpySlot[i].setLocale(it->second.m_locale);
					m_GameSpySlot[i].setSlotRankPoints(it->second.m_rankPoints);
					m_GameSpySlot[i].setFavoriteSide(it->second.m_side);
				}
				else
				{
					DEBUG_CRASH(("No player info for %s", gsName.str()));
				}
			}
		}
	}

//#if defined(_DEBUG) || defined(_INTERNAL)
	if (numHumans < 2)
	{
		launchGame();
		if (TheGameSpyInfo)
			TheGameSpyInfo->leaveStagingRoom();
	}
	else
//#endif defined(_DEBUG) || defined(_INTERNAL)
	{
		TheNAT = NEW NAT();
		TheNAT->attachSlotList(m_slot, getLocalSlotNum(), m_localIP);
		TheNAT->establishConnectionPaths();
	}
}

AsciiString GameSpyStagingRoom::generateGameSpyGameResultsPacket( void )
{
	Int i;
	Int endFrame = TheVictoryConditions->getEndFrame();
	Int localSlotNum = getLocalSlotNum();
	Int winningTeam = -1;
	Int numHumans = 0;
	Int numPlayers = 0;
	Int numAIs = 0;
	Int numTeamsAtGameEnd = 0;
	Int lastTeamAtGameEnd = -1;
	for (i=0; i<MAX_SLOTS; ++i)
	{
		AsciiString playerName;
		playerName.format("player%d", i);
		Player *p = ThePlayerList->findPlayerWithNameKey(NAMEKEY(playerName));
		if (p)
		{
			++numHumans;
			if (TheVictoryConditions->hasAchievedVictory(p))
			{
				winningTeam = getSlot(i)->getTeamNumber();
			}

			// check if he lasted
			GameSlot *slot = getSlot(i);
			if (!slot->disconnected())
			{
				if (slot->getTeamNumber() != lastTeamAtGameEnd || numTeamsAtGameEnd == 0)
				{
					lastTeamAtGameEnd = slot->getTeamNumber();
					++numTeamsAtGameEnd;
				}
			}
		}
		else
		{
			if (m_GameSpySlot[i].isAI())
				++numAIs;
		}
	}
	numPlayers = numHumans + numAIs;

	AsciiString mapName;
	for (i=0; i<getMap().getLength(); ++i)
	{
		char c = getMap().getCharAt(i);
		if (c == '\\')
			c = '/';
		mapName.concat(c);
	}

	AsciiString results;
	results.format("\\seed\\%d\\hostname\\%s\\mapname\\%s\\numplayers\\%d\\duration\\%d\\gamemode\\exiting\\localplayer\\%d",
		getSeed(), m_GameSpySlot[0].getLoginName().str(), mapName.str(), numPlayers, endFrame, localSlotNum);

	Int playerID = 0;
	for (i=0; i<MAX_SLOTS; ++i)
	{
		AsciiString playerName;
		playerName.format("player%d", i);
		Player *p = ThePlayerList->findPlayerWithNameKey(NAMEKEY(playerName));
		if (p)
		{
			GameSpyGameSlot *slot = &(m_GameSpySlot[i]);
			AsciiString playerName = (slot->isHuman())?slot->getLoginName():"AIPlayer";
			Int gsPlayerID = slot->getProfileID();
			Bool disconnected = slot->disconnected();

			AsciiString result = "loss";
			if (disconnected)
				result = "discon";
			else if (TheNetwork->sawCRCMismatch())
				result = "desync";
			else if (TheVictoryConditions->hasAchievedVictory(p))
				result = "win";

			AsciiString side = p->getPlayerTemplate()->getSide();

			AsciiString playerStr;
			playerStr.format("\\player_%d\\%s\\pid_%d\\%d\\team_%d\\%d\\result_%d\\%s\\side_%d\\%s",
				playerID, playerName.str(), playerID, gsPlayerID, playerID, slot->getTeamNumber(),
				playerID, result.str(), playerID, side.str());
			results.concat(playerStr);

			++playerID;
		}
	}

	return results;
}

AsciiString GameSpyStagingRoom::generateLadderGameResultsPacket( void )
{
	Int i;
	Int endFrame = TheVictoryConditions->getEndFrame();
	Int localSlotNum = getLocalSlotNum();
	Bool sawGameEnd = (endFrame > 0);
	Int winningTeam = -1;
	Int numPlayers = 0;
	Int numTeamsAtGameEnd = 0;
	Int lastTeamAtGameEnd = -1;
	Player* p[MAX_SLOTS];
	for (i=0; i<MAX_SLOTS; ++i)
	{
		AsciiString playerName;
		playerName.format("player%d", i);
		p[i] = ThePlayerList->findPlayerWithNameKey(NAMEKEY(playerName));
		if (p[i])
		{
			++numPlayers;
			if (TheVictoryConditions->hasAchievedVictory(p[i]))
			{
				winningTeam = getSlot(i)->getTeamNumber();
			}

			// check if he lasted
			GameSlot *slot = getSlot(i);
			if (!slot->disconnected())
			{
				if (slot->getTeamNumber() != lastTeamAtGameEnd || numTeamsAtGameEnd == 0)
				{
					lastTeamAtGameEnd = slot->getTeamNumber();
					++numTeamsAtGameEnd;
				}
			}
		}
	}

	AsciiString results;
	results.format("seed=%d,slotNum=%d,sawDesync=%d,sawGameEnd=%d,winningTeam=%d,disconEnd=%d,duration=%d,numPlayers=%d,isQM=%d,map=%s",
		getSeed(), localSlotNum, TheNetwork->sawCRCMismatch(), sawGameEnd, winningTeam, (numTeamsAtGameEnd < 2),
		endFrame, numPlayers, m_isQM, TheGameState->realMapPathToPortableMapPath(getMap()).str());

	AsciiString tempStr;
	tempStr.format("ladderIP=%s,ladderPort=%d", getLadderIP().str(), getLadderPort());
	results.concat(tempStr);

	Int playerID = 0;
	for (i=0; i<MAX_SLOTS; ++i)
	{
		AsciiString playerName;
		playerName.format("player%d", i);
		if (p[i])
		{
			GameSpyGameSlot *slot = &(m_GameSpySlot[i]);
			ScoreKeeper *keeper = p[i]->getScoreKeeper();
			AsciiString playerName = slot->getLoginName();
			Int gsPlayerID = slot->getProfileID();
			PSPlayerStats stats = TheGameSpyPSMessageQueue->findPlayerStatsByID(gsPlayerID);
			Int fps = TheNetwork->getAverageFPS();
			Int unitsKilled = keeper->getTotalUnitsDestroyed();
			Int unitsLost = keeper->getTotalUnitsLost();
			Int unitsBuilt = keeper->getTotalUnitsBuilt();
			Int buildingsKilled = keeper->getTotalBuildingsDestroyed();
			Int buildingsLost = keeper->getTotalBuildingsLost();
			Int buildingsBuilt = keeper->getTotalBuildingsBuilt();
			Int earnings = keeper->getTotalMoneyEarned();
			Int techCaptured = keeper->getTotalTechBuildingsCaptured();
			Bool disconnected = slot->disconnected();

			AsciiString playerStr;
			playerStr.format(",player%d=%s,playerID%d=%d,locale%d=%d",
				playerID, playerName.str(), playerID, gsPlayerID, playerID, stats.locale);
			results.concat(playerStr);
			playerStr.format(",unitsKilled%d=%d,unitsLost%d=%d,unitsBuilt%d=%d",
				playerID, unitsKilled, playerID, unitsLost, playerID, unitsBuilt);
			results.concat(playerStr);
			playerStr.format(",buildingsKilled%d=%d,buildingsLost%d=%d,buildingsBuilt%d=%d",
				playerID, buildingsKilled, playerID, buildingsLost, playerID, buildingsBuilt);
			results.concat(playerStr);
			playerStr.format(",fps%d=%d,cash%d=%d,capturedTech%d=%d,discon%d=%d,side%d=%s",
				playerID, fps, playerID, earnings, playerID, techCaptured, playerID, disconnected, playerID, p[i]->getPlayerTemplate()->getSide().str());
			results.concat(playerStr);

			++playerID;
		}
	}

	// Add a trailing size value (so the server can ensure it got the entire packet)
	results.concat(",size=");
	int resultsLen = results.getLength()+10;
	AsciiString tail;
	tail.format("%10.10d", resultsLen);
	results.concat(tail);

	return results;
}

void GameSpyStagingRoom::launchGame( void )
{
	setGameInProgress(TRUE);
	
	for (Int i=0; i<MAX_SLOTS; ++i)
	{
		const GameSpyGameSlot *slot = getGameSpySlot(i);
		if (slot->isHuman())
		{
			if (TheGameSpyInfo->didPlayerPreorder(slot->getProfileID()))
				markPlayerAsPreorder(i);
		}
	}

	// Set up the game network
	AsciiString user;
	AsciiString userList;
	DEBUG_ASSERTCRASH(TheNetwork == NULL, ("For some reason TheNetwork isn't NULL at the start of this game.  Better look into that."));

	if (TheNetwork != NULL) {
		delete TheNetwork;
		TheNetwork = NULL;
	}

	// Time to initialize TheNetwork for this game.
	TheNetwork = NetworkInterface::createNetwork();
	TheNetwork->init();
	
	TheNetwork->setLocalAddress(getLocalIP(), (TheNAT)?TheNAT->getSlotPort(getLocalSlotNum()):8888);
	if (TheNAT)
		TheNetwork->attachTransport(TheNAT->getTransport());
	else
		TheNetwork->initTransport();

	TheNetwork->parseUserList(this);


	if (TheGameLogic->isInGame()) {
		TheGameLogic->clearGameData();
	}

	Bool filesOk = DoAnyMapTransfers(this);

	// see if we really have the map.  if not, back out.
	TheMapCache->updateCache();
	if (!filesOk || TheMapCache->findMap(getMap()) == NULL)
	{
		DEBUG_LOG(("After transfer, we didn't really have the map.  Bailing...\n"));
		if (TheNetwork != NULL) {
			delete TheNetwork;
			TheNetwork = NULL;
		}
		GSMessageBoxOk(TheGameText->fetch("GUI:Error"), TheGameText->fetch("GUI:CouldNotTransferMap"));

		void PopBackToLobby( void );
		PopBackToLobby();
		return;
	}


	// shutdown the top, but do not pop it off the stack
//		TheShell->hideShell();
	// setup the Global Data with the Map and Seed
	TheWritableGlobalData->m_pendingFile = TheGameSpyGame->getMap();

	// send a message to the logic for a new game
	GameMessage *msg = TheMessageStream->appendMessage( GameMessage::MSG_NEW_GAME );
	msg->appendIntegerArgument(GAME_INTERNET);

	TheWritableGlobalData->m_useFpsLimit = false;

	// Set the random seed
	InitGameLogicRandom( getSeed() );
	DEBUG_LOG(("InitGameLogicRandom( %d )\n", getSeed()));

	// mark us as "Loading" in the buddy list
	BuddyRequest req;
	req.buddyRequestType = BuddyRequest::BUDDYREQUEST_SETSTATUS;
	req.arg.status.status = GP_PLAYING;
	strcpy(req.arg.status.statusString, "Loading");
	sprintf(req.arg.status.locationString, "%s", WideCharStringToMultiByte(TheGameSpyGame->getGameName().str()).c_str());
	TheGameSpyBuddyMessageQueue->addRequest(req);

	if (TheNAT != NULL) {
		delete TheNAT;
		TheNAT = NULL;
	}
}

void GameSpyStagingRoom::reset(void)
{
#ifdef DEBUG_LOGGING
	if (this == TheGameSpyGame)
	{
		WindowLayout *theLayout = TheShell->findScreenByFilename("Menus/GameSpyGameOptionsMenu.wnd");
		if (theLayout)
		{
			DEBUG_LOG(("Resetting TheGameSpyGame on the game options menu!\n"));
		}
	}
#endif
	GameInfo::reset();
}

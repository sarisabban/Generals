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

#include "prerts.h"	// This must go first in EVERY cpp file int the GameEngine

#include "ipenumeration.h"
#include <vector>
#if !defined(_WIN32)
#include <ifaddrs.h>
#include <net/if.h>
#endif

IPEnumeration::IPEnumeration( void )
{
	m_IPlist = NULL;
	m_isWinsockInitialized = false;
}

IPEnumeration::~IPEnumeration( void )
{
	if (m_isWinsockInitialized)
	{
		WSACleanup();
		m_isWinsockInitialized = false;
	}

	EnumeratedIP *ip = m_IPlist;
	while (ip)
	{
		ip = ip->getNext();
		m_IPlist->deleteInstance();
		m_IPlist = ip;
	}
}

EnumeratedIP * IPEnumeration::getAddresses( void )
{
	if (m_IPlist)
		return m_IPlist;

	if (!m_isWinsockInitialized)
	{
		WORD verReq = MAKEWORD(2, 2);
		WSADATA wsadata;

		int err = WSAStartup(verReq, &wsadata);
		if (err != 0) {
			return NULL;
		}

		if ((LOBYTE(wsadata.wVersion) != 2) || (HIBYTE(wsadata.wVersion) !=2)) {
			WSACleanup();
			return NULL;
		}
		m_isWinsockInitialized = true;
	}

	// PORT: collect the IPv4 addresses of the network interfaces.
	// gethostbyname(hostname) often yields only 127.0.0.1 on macOS/Linux.
	std::vector<UnsignedInt> addresses;	// network byte order
#if defined(_WIN32)
	char hostname[256];
	if (gethostname(hostname, sizeof(hostname)))
	{
		DEBUG_LOG(("Failed call to gethostname; WSAGetLastError returned %d\n", WSAGetLastError()));
		return NULL;
	}
	HOSTENT* hostEnt = gethostbyname(hostname);
	if (hostEnt == NULL || hostEnt->h_length != 4)
		return NULL;
	for (int n = 0; hostEnt->h_addr_list[n]; ++n)
		addresses.push_back(*((UnsignedInt *)hostEnt->h_addr_list[n]));
#else
	struct ifaddrs *ifs = NULL;
	if (getifaddrs(&ifs) != 0)
	{
		DEBUG_LOG(("Failed call to getifaddrs; errno %d\n", errno));
		return NULL;
	}
	for (struct ifaddrs *i = ifs; i; i = i->ifa_next)
	{
		if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET) continue;
		// (tests running two games on one machine use the loopback address for one of them)
		if (!(i->ifa_flags & IFF_UP) || ((i->ifa_flags & IFF_LOOPBACK) && !getenv("PORT_LAN_EXACT_BIND"))) continue;
		addresses.push_back(((struct sockaddr_in *)i->ifa_addr)->sin_addr.s_addr);
	}
	freeifaddrs(ifs);
#endif

	// construct a list of addresses
	for (size_t n = 0; n < addresses.size(); ++n)
	{
		EnumeratedIP *newIP = newInstance(EnumeratedIP);

		const unsigned char *entry = (const unsigned char *)&addresses[n];
		AsciiString str;
		str.format("%d.%d.%d.%d", entry[0], entry[1], entry[2], entry[3]);

		UnsignedInt testIP = addresses[n];
		UnsignedInt ip = ntohl(testIP);

		newIP->setIPstring(str);
		newIP->setIP(ip);

		DEBUG_LOG(("IP: 0x%8.8X / 0x%8.8X (%s)\n", testIP, ip, str.str()));

		// Add the IP to the list in ascending order
		if (!m_IPlist)
		{
			m_IPlist = newIP;
			newIP->setNext(NULL);
		}
		else
		{
			if (newIP->getIP() < m_IPlist->getIP())
			{
				newIP->setNext(m_IPlist);
				m_IPlist = newIP;
			}
			else
			{
				EnumeratedIP *p = m_IPlist;
				while (p->getNext() && p->getNext()->getIP() < newIP->getIP())
				{
					p = p->getNext();
				}
				newIP->setNext(p->getNext());
				p->setNext(newIP);
			}
		}
	}

	return m_IPlist;
}

AsciiString IPEnumeration::getMachineName( void )
{
	if (!m_isWinsockInitialized)
	{
		WORD verReq = MAKEWORD(2, 2);
		WSADATA wsadata;

		int err = WSAStartup(verReq, &wsadata);
		if (err != 0) {
			return NULL;
		}

		if ((LOBYTE(wsadata.wVersion) != 2) || (HIBYTE(wsadata.wVersion) !=2)) {
			WSACleanup();
			return NULL;
		}
		m_isWinsockInitialized = true;
	}

	// get the local machine's host name
	char hostname[256];
	if (gethostname(hostname, sizeof(hostname)))
	{
		DEBUG_LOG(("Failed call to gethostname; WSAGetLastError returned %d\n", WSAGetLastError()));
		return NULL;
	}

	return AsciiString(hostname);
}



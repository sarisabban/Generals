/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	sockets.h: Winsock names on top of BSD sockets. Include this instead of
**	<winsock.h> / <winsock2.h>.
**
**	On Windows it declares the subset of Winsock 2 (ws2_32.dll) the game and
**	Port/Online use, with the Win64 ABI layouts. <winsock2.h> cannot be used:
**	it includes <windows.h>, whose declarations clash with Port/Compat (the
**	compatibility layer's HWND, CreateThread, ... are its own).
*/
#pragma once
#ifndef PORT_COMPAT_SOCKETS_H
#define PORT_COMPAT_SOCKETS_H

#if defined(_WIN32)
#	include <cstddef>
#	include <cstdint>
#	include <_timeval.h>	// struct timeval (shared with the CRT headers)

typedef unsigned char  u_char;
typedef unsigned short u_short;
typedef unsigned int   u_int;
typedef unsigned long  u_long;	// 32-bit on Windows
typedef uintptr_t SOCKET;
typedef int socklen_t;

#define INVALID_SOCKET  ((SOCKET)~(SOCKET)0)
#define SOCKET_ERROR    (-1)

#define AF_UNSPEC 0
#define AF_INET   2
#define PF_INET   AF_INET
#define SOCK_STREAM 1
#define SOCK_DGRAM  2
#define SOCK_RAW    3
#define IPPROTO_IP   0
#define IPPROTO_ICMP 1
#define IPPROTO_TCP  6
#define IPPROTO_UDP  17
#define SOL_SOCKET   0xffff
#define SO_DEBUG     0x0001
#define SO_REUSEADDR 0x0004
#define SO_KEEPALIVE 0x0008
#define SO_BROADCAST 0x0020
#define SO_LINGER    0x0080
#define SO_SNDBUF    0x1001
#define SO_RCVBUF    0x1002
#define SO_SNDTIMEO  0x1005
#define SO_RCVTIMEO  0x1006
#define SO_ERROR     0x1007
#define TCP_NODELAY  0x0001
#define MSG_OOB      0x1
#define MSG_PEEK     0x2
#define SD_RECEIVE 0
#define SD_SEND    1
#define SD_BOTH    2
#define SOMAXCONN  0x7fffffff
#define INADDR_ANY       ((u_long)0x00000000)
#define INADDR_LOOPBACK  ((u_long)0x7f000001)
#define INADDR_BROADCAST ((u_long)0xffffffff)
#define INADDR_NONE      0xffffffff
#define FIONREAD ((long)0x4004667F)
#define FIONBIO  ((long)0x8004667E)
#define AI_PASSIVE     0x01
#define AI_CANONNAME   0x02
#define AI_NUMERICHOST 0x04

struct in_addr { u_long s_addr; };	// Win32: a union whose S_un.S_addr this is
struct sockaddr { u_short sa_family; char sa_data[14]; };
struct sockaddr_in { short sin_family; u_short sin_port; struct in_addr sin_addr; char sin_zero[8]; };
struct hostent { char *h_name; char **h_aliases; short h_addrtype; short h_length; char **h_addr_list; };
#define h_addr h_addr_list[0]
struct addrinfo {
	int ai_flags, ai_family, ai_socktype, ai_protocol;
	size_t ai_addrlen;
	char *ai_canonname;
	struct sockaddr *ai_addr;
	struct addrinfo *ai_next;
};
#ifndef FD_SETSIZE
#	define FD_SETSIZE 64
#endif
typedef struct fd_set { u_int fd_count; SOCKET fd_array[FD_SETSIZE]; } fd_set;
struct pollfd { SOCKET fd; short events; short revents; };
#define POLLRDNORM 0x0100
#define POLLRDBAND 0x0200
#define POLLIN     (POLLRDNORM | POLLRDBAND)
#define POLLWRNORM 0x0010
#define POLLOUT    POLLWRNORM
#define POLLERR    0x0001
#define POLLHUP    0x0002
#define POLLNVAL   0x0004

#define WSADESCRIPTION_LEN 256
#define WSASYS_STATUS_LEN  128
typedef struct WSAData {	// Win64 member order
	unsigned short wVersion;
	unsigned short wHighVersion;
	unsigned short iMaxSockets;
	unsigned short iMaxUdpDg;
	char *lpVendorInfo;
	char szDescription[WSADESCRIPTION_LEN + 1];
	char szSystemStatus[WSASYS_STATUS_LEN + 1];
} WSADATA, *LPWSADATA;

typedef struct sockaddr SOCKADDR, *LPSOCKADDR;
typedef struct sockaddr_in SOCKADDR_IN, *LPSOCKADDR_IN;
typedef struct hostent HOSTENT, *LPHOSTENT;
typedef struct in_addr IN_ADDR;

// ws2_32.dll (Win64 has a single calling convention)
extern "C" {
__declspec(dllimport) int WSAStartup(unsigned short version, WSADATA *data);
__declspec(dllimport) int WSACleanup(void);
__declspec(dllimport) int WSAGetLastError(void);
__declspec(dllimport) void WSASetLastError(int error);
__declspec(dllimport) int WSAPoll(struct pollfd *fds, u_long count, int timeoutMs);
__declspec(dllimport) int __WSAFDIsSet(SOCKET s, fd_set *set);
__declspec(dllimport) SOCKET socket(int af, int type, int protocol);
__declspec(dllimport) int closesocket(SOCKET s);
__declspec(dllimport) int ioctlsocket(SOCKET s, long cmd, u_long *arg);
__declspec(dllimport) int bind(SOCKET s, const struct sockaddr *name, int nameLen);
__declspec(dllimport) int connect(SOCKET s, const struct sockaddr *name, int nameLen);
__declspec(dllimport) int listen(SOCKET s, int backlog);
__declspec(dllimport) SOCKET accept(SOCKET s, struct sockaddr *addr, int *addrLen);
__declspec(dllimport) int shutdown(SOCKET s, int how);
__declspec(dllimport) int send(SOCKET s, const char *buf, int len, int flags);
__declspec(dllimport) int recv(SOCKET s, char *buf, int len, int flags);
__declspec(dllimport) int sendto(SOCKET s, const char *buf, int len, int flags, const struct sockaddr *to, int toLen);
__declspec(dllimport) int recvfrom(SOCKET s, char *buf, int len, int flags, struct sockaddr *from, int *fromLen);
__declspec(dllimport) int select(int nfds, fd_set *readSet, fd_set *writeSet, fd_set *exceptSet, const struct timeval *timeout);
__declspec(dllimport) int setsockopt(SOCKET s, int level, int name, const char *value, int len);
__declspec(dllimport) int getsockopt(SOCKET s, int level, int name, char *value, int *len);
__declspec(dllimport) int getsockname(SOCKET s, struct sockaddr *name, int *nameLen);
__declspec(dllimport) int getpeername(SOCKET s, struct sockaddr *name, int *nameLen);
__declspec(dllimport) struct hostent *gethostbyname(const char *name);
__declspec(dllimport) struct hostent *gethostbyaddr(const char *addr, int len, int type);
__declspec(dllimport) int gethostname(char *name, int len);
__declspec(dllimport) u_long inet_addr(const char *cp);
__declspec(dllimport) char *inet_ntoa(struct in_addr in);
__declspec(dllimport) int inet_pton(int family, const char *src, void *dst);
__declspec(dllimport) const char *inet_ntop(int family, const void *src, char *dst, size_t size);
__declspec(dllimport) int getaddrinfo(const char *node, const char *service, const struct addrinfo *hints, struct addrinfo **result);
__declspec(dllimport) void freeaddrinfo(struct addrinfo *info);
}

inline u_short htons(u_short v) { return __builtin_bswap16(v); }
inline u_short ntohs(u_short v) { return __builtin_bswap16(v); }
inline u_long htonl(u_long v) { return __builtin_bswap32(v); }
inline u_long ntohl(u_long v) { return __builtin_bswap32(v); }

#define FD_ZERO(set) ((set)->fd_count = 0)
#define FD_ISSET(s, set) __WSAFDIsSet((SOCKET)(s), (fd_set *)(set))
#define FD_SET(s, set) Port_FD_SET((SOCKET)(s), (set))
#define FD_CLR(s, set) Port_FD_CLR((SOCKET)(s), (set))
inline void Port_FD_SET(SOCKET s, fd_set *set)
{
	for (u_int i = 0; i < set->fd_count; ++i) if (set->fd_array[i] == s) return;
	if (set->fd_count < FD_SETSIZE) set->fd_array[set->fd_count++] = s;
}
inline void Port_FD_CLR(SOCKET s, fd_set *set)
{
	for (u_int i = 0; i < set->fd_count; ++i)
		if (set->fd_array[i] == s) { set->fd_array[i] = set->fd_array[--set->fd_count]; return; }
}
inline int poll(struct pollfd *fds, u_long count, int timeoutMs) { return WSAPoll(fds, count, timeoutMs); }
#ifndef MAKEWORD
#	define MAKEWORD(a,b) ((unsigned short)(((unsigned char)(a)) | ((unsigned short)((unsigned char)(b))) << 8))
#endif

#define WSABASEERR          10000
#define WSAEINTR            10004
#define WSAEBADF            10009
#define WSAEACCES           10013
#define WSAEFAULT           10014
#define WSAEINVAL           10022
#define WSAEMFILE           10024
#define WSAEWOULDBLOCK      10035
#define WSAEINPROGRESS      10036
#define WSAEALREADY         10037
#define WSAENOTSOCK         10038
#define WSAEDESTADDRREQ     10039
#define WSAEMSGSIZE         10040
#define WSAEPROTOTYPE       10041
#define WSAENOPROTOOPT      10042
#define WSAEPROTONOSUPPORT  10043
#define WSAESOCKTNOSUPPORT  10044
#define WSAEOPNOTSUPP       10045
#define WSAEPFNOSUPPORT     10046
#define WSAEAFNOSUPPORT     10047
#define WSAEADDRINUSE       10048
#define WSAEADDRNOTAVAIL    10049
#define WSAENETDOWN         10050
#define WSAENETUNREACH      10051
#define WSAENETRESET        10052
#define WSAECONNABORTED     10053
#define WSAECONNRESET       10054
#define WSAENOBUFS          10055
#define WSAEISCONN          10056
#define WSAENOTCONN         10057
#define WSAESHUTDOWN        10058
#define WSAETOOMANYREFS     10059
#define WSAETIMEDOUT        10060
#define WSAECONNREFUSED     10061
#define WSAELOOP            10062
#define WSAENAMETOOLONG     10063
#define WSAEHOSTDOWN        10064
#define WSAEHOSTUNREACH     10065
#define WSAENOTEMPTY        10066
#define WSAEPROCLIM         10067
#define WSAEUSERS           10068
#define WSAEDQUOT           10069
#define WSAESTALE           10070
#define WSAEREMOTE          10071
#define WSASYSNOTREADY      10091
#define WSAVERNOTSUPPORTED  10092
#define WSANOTINITIALISED   10093
#define WSAEDISCON          10101
#define WSAHOST_NOT_FOUND   11001
#define WSATRY_AGAIN        11002
#define WSANO_RECOVERY      11003
#define WSANO_DATA          11004

static_assert(sizeof(struct sockaddr_in) == 16 && sizeof(struct in_addr) == 4, "Winsock layout");
static_assert(sizeof(WSADATA) == 408, "Win64 WSADATA layout");
#else
#	include <sys/types.h>
#	include <sys/socket.h>
#	include <sys/ioctl.h>
#	include <sys/select.h>
#	include <netinet/in.h>
#	include <netinet/tcp.h>
#	include <arpa/inet.h>
#	include <netdb.h>
#	include <fcntl.h>
#	include <unistd.h>
#	include <errno.h>

typedef int SOCKET;
typedef struct sockaddr SOCKADDR, *LPSOCKADDR;
typedef struct sockaddr_in SOCKADDR_IN, *LPSOCKADDR_IN;
typedef struct hostent HOSTENT, *LPHOSTENT;
typedef struct in_addr IN_ADDR;

#define INVALID_SOCKET  (-1)
#define SOCKET_ERROR    (-1)

struct WSADATA {
	unsigned short wVersion;
	unsigned short wHighVersion;
	char szDescription[257];
	char szSystemStatus[129];
	unsigned short iMaxSockets;
	unsigned short iMaxUdpDg;
	char *lpVendorInfo;
};
typedef WSADATA *LPWSADATA;

inline int WSAStartup(unsigned short version, WSADATA *data)
{
	if (data) { data->wVersion = data->wHighVersion = version; data->szDescription[0] = data->szSystemStatus[0] = 0;
		data->iMaxSockets = 1024; data->iMaxUdpDg = 65467; data->lpVendorInfo = 0; }
	return 0;
}
inline int WSACleanup() { return 0; }
inline int WSAGetLastError() { return errno; }
inline void WSASetLastError(int e) { errno = e; }
inline int closesocket(SOCKET s) { return ::close(s); }
inline int ioctlsocket(SOCKET s, long cmd, unsigned long *arg)
{
	if (cmd == (long)FIONBIO) {
		int flags = fcntl(s, F_GETFL, 0);
		if (flags < 0) return -1;
		flags = *arg ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
		return fcntl(s, F_SETFL, flags) < 0 ? -1 : 0;
	}
	if (cmd == (long)FIONREAD) { int n = 0; int r = ioctl(s, FIONREAD, &n); *arg = (unsigned long)n; return r; }
	return -1;
}
#ifndef MAKEWORD
#	define MAKEWORD(a,b) ((unsigned short)(((unsigned char)(a)) | ((unsigned short)((unsigned char)(b))) << 8))
#endif

// Winsock error codes mapped to errno values.
#define WSAEINTR            EINTR
#define WSAEBADF            EBADF
#define WSAEACCES           EACCES
#define WSAEFAULT           EFAULT
#define WSAEINVAL           EINVAL
#define WSAEMFILE           EMFILE
#define WSAEWOULDBLOCK      EWOULDBLOCK
#define WSAEINPROGRESS      EINPROGRESS
#define WSAEALREADY         EALREADY
#define WSAENOTSOCK         ENOTSOCK
#define WSAEDESTADDRREQ     EDESTADDRREQ
#define WSAEMSGSIZE         EMSGSIZE
#define WSAEPROTOTYPE       EPROTOTYPE
#define WSAENOPROTOOPT      ENOPROTOOPT
#define WSAEPROTONOSUPPORT  EPROTONOSUPPORT
#define WSAESOCKTNOSUPPORT  ESOCKTNOSUPPORT
#define WSAEOPNOTSUPP       EOPNOTSUPP
#define WSAEPFNOSUPPORT     EPFNOSUPPORT
#define WSAEAFNOSUPPORT     EAFNOSUPPORT
#define WSAEADDRINUSE       EADDRINUSE
#define WSAEADDRNOTAVAIL    EADDRNOTAVAIL
#define WSAENETDOWN         ENETDOWN
#define WSAENETUNREACH      ENETUNREACH
#define WSAENETRESET        ENETRESET
#define WSAECONNABORTED     ECONNABORTED
#define WSAECONNRESET       ECONNRESET
#define WSAENOBUFS          ENOBUFS
#define WSAEISCONN          EISCONN
#define WSAENOTCONN         ENOTCONN
#define WSAESHUTDOWN        ESHUTDOWN
#define WSAETOOMANYREFS     ETOOMANYREFS
#define WSAETIMEDOUT        ETIMEDOUT
#define WSAECONNREFUSED     ECONNREFUSED
#define WSAELOOP            ELOOP
#define WSAENAMETOOLONG     ENAMETOOLONG
#define WSAEHOSTDOWN        EHOSTDOWN
#define WSAEHOSTUNREACH     EHOSTUNREACH
#define WSAENOTEMPTY        ENOTEMPTY
#define WSAEPROCLIM         10067
#define WSAEUSERS           EUSERS
#define WSAEDQUOT           EDQUOT
#define WSAESTALE           ESTALE
#define WSAEREMOTE          EREMOTE
#define WSAEDISCON          10101
#define WSASYSNOTREADY      10091
#define WSAVERNOTSUPPORTED  10092
#define WSANOTINITIALISED   10093
#define WSAHOST_NOT_FOUND   11001
#define WSATRY_AGAIN        11002
#define WSANO_RECOVERY      11003
#define WSANO_DATA          11004
#endif

#endif

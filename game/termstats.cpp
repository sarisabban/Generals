// termstats.cpp: see termstats.h. Only operating-system calls; nothing is ever sent over the network.

#include "termstats.h"
#include <cstdint>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <algorithm>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach/mach.h>
#include <net/if_var.h>
#endif
#endif

namespace TermStats {

static const size_t HISTORY = 20;
static std::mutex s_mutex;
static Snapshot s_snap;
static std::atomic<bool> s_started{false};

// ------------------------------------------------------------------------------------------------
// CPU: busy and total time since boot (all cores)
// ------------------------------------------------------------------------------------------------
static bool cpuTimes(unsigned long long &busy, unsigned long long &total)
{
#ifdef _WIN32
	FILETIME idle, kernel, user;
	if (!GetSystemTimes(&idle, &kernel, &user)) return false;
	auto v = [](const FILETIME &f) { return ((unsigned long long)f.dwHighDateTime << 32) | f.dwLowDateTime; };
	total = v(kernel) + v(user);	// kernel time includes the idle time
	busy = total - v(idle);
	return true;
#elif defined(__APPLE__)
	host_cpu_load_info_data_t info;
	mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
	if (host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, (host_info_t)&info, &count) != KERN_SUCCESS) return false;
	busy = (unsigned long long)info.cpu_ticks[CPU_STATE_USER] + info.cpu_ticks[CPU_STATE_SYSTEM] + info.cpu_ticks[CPU_STATE_NICE];
	total = busy + info.cpu_ticks[CPU_STATE_IDLE];
	return true;
#else
	FILE *f = fopen("/proc/stat", "r");
	if (!f) return false;
	unsigned long long v[8] = {0};
	int n = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
	fclose(f);
	if (n < 4) return false;
	total = 0;
	for (int i = 0; i < 8; ++i) total += v[i];
	busy = total - v[3] - v[4];	// minus idle and waiting for disk
	return true;
#endif
}

// ------------------------------------------------------------------------------------------------
// network: bytes received and sent by the real network cards since boot
// ------------------------------------------------------------------------------------------------
static bool netBytes(unsigned long long &in, unsigned long long &out)
{
	in = out = 0;
#ifdef _WIN32
	MIB_IF_TABLE2 *table = NULL;
	if (GetIfTable2(&table) != NO_ERROR || !table) return false;
	for (ULONG i = 0; i < table->NumEntries; ++i) {
		const MIB_IF_ROW2 &r = table->Table[i];
		if (!r.InterfaceAndOperStatusFlags.HardwareInterface || r.Type == IF_TYPE_SOFTWARE_LOOPBACK) continue;
		if (r.OperStatus != IfOperStatusUp) continue;
		in += r.InOctets;
		out += r.OutOctets;
	}
	FreeMibTable(table);
	return true;
#elif defined(__APPLE__)
	struct ifaddrs *list = NULL;
	if (getifaddrs(&list) != 0) return false;
	for (struct ifaddrs *a = list; a; a = a->ifa_next) {
		if (!a->ifa_addr || a->ifa_addr->sa_family != AF_LINK || !a->ifa_data) continue;
		if ((a->ifa_flags & IFF_LOOPBACK) || !(a->ifa_flags & IFF_UP)) continue;
		const struct if_data *d = (const struct if_data *)a->ifa_data;
		in += d->ifi_ibytes;
		out += d->ifi_obytes;
	}
	freeifaddrs(list);
	return true;
#else
	FILE *f = fopen("/proc/net/dev", "r");
	if (!f) return false;
	char line[512];
	while (fgets(line, sizeof(line), f)) {
		char *colon = strchr(line, ':');
		if (!colon) continue;
		*colon = 0;
		const char *name = line;
		while (*name == ' ') ++name;
		if (!strcmp(name, "lo")) continue;
		unsigned long long v[9];
		if (sscanf(colon + 1, "%llu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8]) == 9) {
			in += v[0];
			out += v[8];
		}
	}
	fclose(f);
	return true;
#endif
}

#ifdef _WIN32
typedef SOCKET Sock;
static const Sock BAD = INVALID_SOCKET;
static void closeSock(Sock s) { closesocket(s); }
#else
typedef int Sock;
static const Sock BAD = -1;
static void closeSock(Sock s) { ::close(s); }
#endif

// the address this computer uses on its network (a UDP "connect" picks the route; nothing is sent)
static std::string localAddress()
{
	Sock s = socket(AF_INET, SOCK_DGRAM, 0);
	if (s == BAD) return std::string();
	sockaddr_in to;
	memset(&to, 0, sizeof(to));
	to.sin_family = AF_INET;
	to.sin_port = htons(9);
	to.sin_addr.s_addr = htonl(0x0A000001);	// 10.0.0.1: any address outside this computer
	std::string result;
	if (connect(s, (sockaddr *)&to, sizeof(to)) == 0) {
		sockaddr_in me;
		socklen_t len = sizeof(me);
		if (getsockname(s, (sockaddr *)&me, &len) == 0 && me.sin_addr.s_addr != 0) {
			char buf[64];
			if (inet_ntop(AF_INET, &me.sin_addr, buf, sizeof(buf))) result = buf;
		}
	}
	closeSock(s);
	if (result == "0.0.0.0") result.clear();
	return result;
}


static void push(std::vector<float> &v, float x) { v.push_back(x); if (v.size() > HISTORY) v.erase(v.begin()); }
static void push(std::vector<double> &v, double x) { v.push_back(x); if (v.size() > HISTORY) v.erase(v.begin()); }

static void run()
{
#ifdef _WIN32
	WSADATA wsa;
	WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
	unsigned long long busy0 = 0, total0 = 0, in0 = 0, out0 = 0;
	bool haveCpu = cpuTimes(busy0, total0), haveNet = netBytes(in0, out0);
	auto last = std::chrono::steady_clock::now();
	int tick = 0;
	for (;;) {
		std::this_thread::sleep_for(std::chrono::seconds(1));
		const auto now = std::chrono::steady_clock::now();
		const double secs = std::max(0.001, std::chrono::duration<double>(now - last).count());
		last = now;
		float cpu = 0;
		unsigned long long busy, total, in, out;
		if (cpuTimes(busy, total)) {
			if (haveCpu && total > total0) cpu = (float)((double)(busy - busy0) / (double)(total - total0));
			busy0 = busy; total0 = total; haveCpu = true;
		}
		double down = 0, up = 0;
		if (netBytes(in, out)) {
			if (haveNet) {
				// the counters can wrap (32-bit on some systems) or restart (a card going away): no negative rates
				down = in >= in0 ? (double)(in - in0) / secs : 0;
				up = out >= out0 ? (double)(out - out0) / secs : 0;
			}
			in0 = in; out0 = out; haveNet = true;
		}
		std::string addr;
		if (tick % 5 == 0) addr = localAddress();	// (this computer's own address: nothing is sent anywhere)
		{
			std::lock_guard<std::mutex> l(s_mutex);
			push(s_snap.cpu, std::max(0.0f, std::min(1.0f, cpu)));
			push(s_snap.down, down);
			push(s_snap.up, up);
			if (tick % 5 == 0) s_snap.localAddress = addr;
		}
		++tick;
	}
}

void start()
{
	if (s_started.exchange(true)) return;
	{
		std::lock_guard<std::mutex> l(s_mutex);
		s_snap.localAddress = localAddress();
	}
	std::thread(run).detach();
}

Snapshot get()
{
	std::lock_guard<std::mutex> l(s_mutex);
	return s_snap;
}

std::string rate(double b)
{
	char buf[32];
	if (b >= 1e6) snprintf(buf, sizeof(buf), "%.1f MB/s", b / 1e6);
	else if (b >= 1e3) snprintf(buf, sizeof(buf), "%.0f KB/s", b / 1e3);
	else snprintf(buf, sizeof(buf), "%.0f B/s", b);
	return buf;
}

}

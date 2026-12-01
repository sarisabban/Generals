// termstats.h: the live readouts on the game's screens. A background thread measures,
// once a second: this computer's CPU load, the traffic through its network card(s),
// and its local network address. It never contacts anything on the network.
#pragma once

#include <string>
#include <vector>

namespace TermStats {

struct Snapshot {
	std::vector<float> cpu;			// CPU load 0..1, oldest first (one sample a second)
	std::vector<double> down, up;	// bytes per second in / out, oldest first
	std::string localAddress;		// e.g. "192.168.1.24"; empty without a network
};

// starts the measuring thread (once)
void start();
Snapshot get();

// "1.2 MB/s", "86 KB/s", "0 B/s"
std::string rate(double bytesPerSecond);

}

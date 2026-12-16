// Network leak probe: open+close N HTTP demuxers, then hold so netstat can
// count live connections. Usage: net_leak_probe <url> <iterations> <hold_ms>
#include "demux/demux.h"

#include <chrono>
#include <cstdio>
#include <thread>

int main(int argc, char** argv) {
    if (argc < 4) { std::printf("usage: net_leak_probe <url> <n> <hold_ms>\n"); return 2; }
    std::string url = argv[1];
    int n = std::atoi(argv[2]);
    int hold = std::atoi(argv[3]);
    int opened = 0;
    for (int i = 0; i < n; ++i) {
        try {
            auto d = wdy::Demuxer::open(url);
            ++opened;
            // scope end -> destructor -> release() -> avio_closep
        } catch (const std::exception& e) {
            std::printf("open %d failed: %s\n", i, e.what());
        }
    }
    std::printf("opened=%d/%d, holding %dms for netstat\n", opened, n, hold);
    std::fflush(stdout);
    std::this_thread::sleep_for(std::chrono::milliseconds(hold));
    return opened == n ? 0 : 1;
}

// L6a probe: PreloadManager active/next slot + first-frame warmup.
#include "preload.h"

#include <cstdio>

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: preload_probe <video-file>\n"); return 2; }
    int fails = 0;
#define EXPECT(c,m) do{ if(!(c)){ printf("  FAIL: %s\n",m); ++fails;} }while(0)
    try {
        wdy::PlayerConfig cfg;
        wdy::PreloadManager mgr(cfg);
        EXPECT(mgr.active() == nullptr && mgr.next() == nullptr, "starts empty");
        EXPECT(mgr.open_active(argv[1]), "open_active");
        EXPECT(mgr.active() != nullptr, "active slot present");
        EXPECT(!mgr.activate_next(), "activate_next without next returns false");
        EXPECT(mgr.preload_next(argv[1]), "preload_next");
        EXPECT(mgr.next() != nullptr, "next slot present");
        printf("next has_frame=%d\n", mgr.next()->has_frame() ? 1 : 0);
        // Paused slot seeks to 0 to warm the first frame; bounded 8 ticks.
        EXPECT(mgr.next()->is_paused(), "next slot starts paused");
        EXPECT(mgr.activate_next(), "activate_next promotes");
        EXPECT(mgr.next() == nullptr, "next cleared after promotion");
        EXPECT(mgr.active() != nullptr, "active now promoted slot");
        mgr.clear();
        EXPECT(mgr.active() == nullptr && mgr.next() == nullptr, "clear empties both");
    } catch (const std::exception& e) {
        printf("EXCEPTION: %s\n", e.what()); ++fails;
    }
    printf("L6a PRELOAD PROBE: %s (%d failures)\n", fails==0?"PASS":"FAIL", fails);
    return fails==0?0:1;
}

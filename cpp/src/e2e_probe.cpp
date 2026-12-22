#define NOMINMAX
// L4 end-to-end probe: load windouyin_player.dll by absolute path, drive the
// full C ABI (create/open/render_tick/position/seek/pause/stop/destroy).
// No window is created (composition swapchain); video-only clip -> no audio.
#include <windows.h>
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <chrono>
#include <vector>
#include <thread>
#include <string>

static int fails = 0;
#define EXPECT(c,m) do{ if(!(c)){ printf("  FAIL: %s\n",m); ++fails;} }while(0)

int main(int argc, char** argv) {
    if (argc < 2) { printf("usage: e2e_probe <video-file>\n"); return 2; }
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring ws(buf); size_t p = ws.find_last_of(L"\\/"); if(p!=std::wstring::npos) ws.erase(p);
    ws += L"\\windouyin_player.dll";
    HMODULE dll = LoadLibraryExW(ws.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!dll) { printf("load DLL failed %lu\n", GetLastError()); return 1; }

    auto create = reinterpret_cast<void*(*)()>(GetProcAddress(dll,"wdy_player_create"));
    auto destroy = reinterpret_cast<void(*)(void*)>(GetProcAddress(dll,"wdy_player_destroy"));
    auto open_ = reinterpret_cast<int(*)(void*,const char*,unsigned,unsigned,float,float)>(GetProcAddress(dll,"wdy_player_open"));
    auto render = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll,"wdy_player_render"));
    auto position = reinterpret_cast<double(*)(void*)>(GetProcAddress(dll,"wdy_player_position"));
    auto duration = reinterpret_cast<double(*)(void*)>(GetProcAddress(dll,"wdy_player_duration"));
    auto width = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll,"wdy_player_video_width"));
    auto height = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll,"wdy_player_video_height"));
    auto has_frame = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll,"wdy_player_has_frame"));
    auto is_paused = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll,"wdy_player_is_paused"));
    auto set_paused = reinterpret_cast<void(*)(void*,int)>(GetProcAddress(dll,"wdy_player_set_paused"));
    auto is_seeking = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll,"wdy_player_is_seeking"));
    auto presented = reinterpret_cast<uint64_t(*)(void*,double*)>(GetProcAddress(dll,"wdy_player_last_presented"));
    auto performance = reinterpret_cast<void(*)(int)>(GetProcAddress(dll,"wdy_player_set_high_performance"));
    auto seek = reinterpret_cast<int(*)(void*,double)>(GetProcAddress(dll,"wdy_player_seek"));
    auto last_error = reinterpret_cast<size_t(*)(void*,char*,size_t)>(GetProcAddress(dll,"wdy_player_last_error"));
    auto stop = reinterpret_cast<void(*)(void*)>(GetProcAddress(dll,"wdy_player_stop"));
    auto b2lite = reinterpret_cast<int(*)(void*,unsigned,unsigned,const float*,size_t,const float*,size_t)>(GetProcAddress(dll,"wdy_player_set_b2lite_activity"));
    auto get_rect = reinterpret_cast<int(*)(void*,unsigned*,unsigned*,unsigned*,unsigned*)>(GetProcAddress(dll,"wdy_player_get_content_rect"));
    EXPECT(create&&destroy&&open_&&render&&position&&duration&&width&&has_frame&&is_paused&&set_paused&&seek&&last_error&&stop&&b2lite&&get_rect, "all E2E symbols resolve");
    if (!create||!open_||!render||!is_seeking||!presented||!seek||!duration||!set_paused) { FreeLibrary(dll); return 1; }

    void* h = create();
    EXPECT(h != nullptr, "create handle");
    int rc = open_(h, argv[1], 640, 480, 1.0f, 1.0f);
    char err[512]={0}; last_error(h, err, sizeof(err));
    printf("open rc=%d err='%s'\n", rc, err);
    EXPECT(rc == 0, "open succeeded");
    if (rc != 0) { destroy(h); FreeLibrary(dll); return 1; }
    printf("video %dx%d duration=%.2fs\n", width(h), height(h), duration(h));
    EXPECT(width(h) > 0, "video width > 0");

    // B2-Lite via C ABI: build a grid for the ACTUAL video size, activate the
    // middle third of rows, and expect a full-width middle band.
    if (b2lite && get_rect) {
        uint32_t sw = (uint32_t)std::max(1, width(h));
        uint32_t sh = (uint32_t)std::max(1, height(h));
        uint32_t gw = (sw + 15) / 16, gh = (sh + 15) / 16;
        std::vector<float> rows(gh, 1.0f), cols(gw, 12.0f);
        uint32_t first = gh / 3, last = (gh * 2) / 3 - 1;
        for (uint32_t i = first; i <= last && i < gh; ++i) rows[i] = 12.0f;
        int brc = b2lite(h, sw, sh, rows.data(), rows.size(), cols.data(), cols.size());
        unsigned rx=0, ry=0, rw=0, rh=0;
        int grc = get_rect(h, &rx, &ry, &rw, &rh);
        uint32_t want_y = first * 16, want_h = (last - first + 1) * 16;
        printf("b2lite rc=%d rect=%d -> %ux%u+%u+%u (expect 0,%u %ux%u)\n",
               brc, grc, rw, rh, rx, ry, want_y, sw, want_h);
        EXPECT(brc == 0, "b2lite accepted");
        EXPECT(grc == 0, "content rect available after b2lite");
        EXPECT(rx == 0 && ry == want_y && rw == sw && rh >= want_h, "b2lite rect matches expected band");
    }

    // Drive ~1s of render ticks (wall-clock gated; frames appear as due).
    double p0 = position(h);
    int ticks = 0;
    for (int i = 0; i < 200; ++i) {
        render(h); ++ticks;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (has_frame(h)) break;
    }
    printf("ticks=%d has_frame=%d position=%.3f\n", ticks, has_frame(h), position(h));
    EXPECT(has_frame(h) == 1, "decoded at least one frame via C ABI");
    EXPECT(position(h) >= p0, "position did not go backwards");

    // Check the first new video frame, not the optimistic position in the UI.
    // A 14s / 30fps clip with 10s between keyframes exposes keyframe snap-back.
    auto check_seek = [&](double target) {
        double pts = 0;
        auto before = presented(h, &pts);
        auto start = std::chrono::steady_clock::now();
        EXPECT(seek(h, target) == 0, "seek accepted");
        EXPECT(is_seeking(h), "worker stays awake for pending seek");
        EXPECT(std::abs(position(h) - target) < 0.05, "position reflects pending seek");
        while (std::chrono::steady_clock::now() - start < std::chrono::seconds(3)) {
            render(h);
            if (presented(h, &pts) > before) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        printf("seek target=%.3f first_pts=%.3f elapsed=%lldms paused=%d\n",
               target, pts, (long long)elapsed, is_paused(h));
        EXPECT(!is_seeking(h), "seek settled after presentation");
        EXPECT(presented(h, &pts) > before, "seek presents a new frame");
        EXPECT(std::abs(pts - target) < 0.1, "first frame lands at seek target");
    };
    double forward = std::min(5.633, duration(h) * 0.75);
    double back = std::max(0.0, forward - 5.0);
    check_seek(forward);
    check_seek(back);
    EXPECT(performance, "high performance switch available");
    if (performance) performance(1);
    check_seek(forward);
    check_seek(back);
    set_paused(h, 1);
    check_seek(forward);
    seek(h, 0);
    render(h);
    seek(h, forward);
    render(h);
    check_seek(back);
    EXPECT(is_paused(h) == 1, "paused flag set");
    double frozen_pts = 0;
    auto frozen_frame = presented(h, &frozen_pts);
    double pp = position(h);
    for (int i = 0; i < 20; ++i) { render(h); std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
    EXPECT(position(h) == pp, "position frozen while paused");
    EXPECT(presented(h, &frozen_pts) == frozen_frame, "paused seek stops at one frame");
    set_paused(h, 0);
    if (duration(h) > 22.0) {
        for (double target : { 16.0, 1.0, duration(h) - 6.0, 16.0 }) {
            double step = target > position(h) ? 5.0 : -5.0;
            for (int key = 2; key > 0; --key) {
                seek(h, target - step * key);
                render(h);
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
            }
            check_seek(target);
            double pts = 0;
            auto before = presented(h, &pts);
            auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (pts < target + 0.3 && std::chrono::steady_clock::now() < until) {
                EXPECT(render(h) == 0, "render after burst");
                presented(h, &pts);
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            EXPECT(presented(h, &pts) > before + 2 && pts >= target + 0.3,
                   "multiple frames advance after burst");
            EXPECT(std::abs(position(h) - pts) < 0.1, "progress follows submitted video");
        }
    }
    check_seek(std::max(0.0, duration(h) - 0.25));
    check_seek(duration(h));
    check_seek(0.0);
    stop(h);
    destroy(h);
    FreeLibrary(dll);
    printf("L4 E2E PROBE: %s (%d failures)\n", fails==0?"PASS":"FAIL", fails);
    return fails==0?0:1;
}

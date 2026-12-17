#define NOMINMAX
// Open/stop/destroy cycle probe for the player DLL: measures per-cycle private
// bytes + handle growth and prints the native live-object counters after each
// cycle. Used to attribute "memory creeps up per video switch" leaks.
//
// usage: player_leak_probe <url-or-file> [cycles=20] [w=800] [h=450]
// env knobs (diagnostic bisect): WDY_DIAG_NO_AUDIO, WDY_DIAG_NO_RANGE,
// WDY_RENDER_PATH=vp (skip shader pipeline).
#include <windows.h>
#include <psapi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

static std::wstring dll_next_to_exe() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring ws(buf);
    size_t p = ws.find_last_of(L"\\/");
    if (p != std::wstring::npos) ws.erase(p);
    ws += L"\\windouyin_player.dll";
    return ws;
}

static long long private_bytes() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        return (long long)pmc.PrivateUsage;
    return 0;
}

static DWORD handle_count() {
    DWORD n = 0;
    GetProcessHandleCount(GetCurrentProcess(), &n);
    return n;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: player_leak_probe <url-or-file> [cycles] [w] [h]\n"); return 2; }
    const char* url = argv[1];
    int cycles = argc > 2 ? std::atoi(argv[2]) : 20;
    unsigned w = argc > 3 ? (unsigned)std::atoi(argv[3]) : 800;
    unsigned h = argc > 4 ? (unsigned)std::atoi(argv[4]) : 450;

    HMODULE dll = LoadLibraryExW(dll_next_to_exe().c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!dll) { std::printf("load DLL failed %lu\n", GetLastError()); return 1; }

    auto create = reinterpret_cast<void*(*)()>(GetProcAddress(dll, "wdy_player_create"));
    auto destroy = reinterpret_cast<void(*)(void*)>(GetProcAddress(dll, "wdy_player_destroy"));
    auto open_ = reinterpret_cast<int(*)(void*, const char*, unsigned, unsigned, float, float)>(GetProcAddress(dll, "wdy_player_open"));
    auto render = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll, "wdy_player_render"));
    auto has_frame = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll, "wdy_player_has_frame"));
    auto set_paused = reinterpret_cast<void(*)(void*, int)>(GetProcAddress(dll, "wdy_player_set_paused"));
    auto seek = reinterpret_cast<int(*)(void*, double)>(GetProcAddress(dll, "wdy_player_seek"));
    auto stop = reinterpret_cast<void(*)(void*)>(GetProcAddress(dll, "wdy_player_stop"));
    auto last_error = reinterpret_cast<int(*)(void*, char*, size_t)>(GetProcAddress(dll, "wdy_player_last_error"));
    auto stats = reinterpret_cast<int(*)(char*, int)>(GetProcAddress(dll, "wdy_player_stats"));
    if (!create || !destroy || !open_ || !render || !has_frame || !stop || !stats) {
        std::printf("missing exports\n"); return 1;
    }

    char err[400];
    std::printf("cycles=%d size=%ux%u no_audio=%d no_range=%d vp=%d\n", cycles, w, h,
        std::getenv("WDY_DIAG_NO_AUDIO") != nullptr,
        std::getenv("WDY_DIAG_NO_RANGE") != nullptr,
        std::getenv("WDY_RENDER_PATH") != nullptr);

    auto snapshot = [&](int i) {
        char sbuf[640] = {0};
        stats(sbuf, (int)sizeof(sbuf));
        std::printf("cycle %3d: priv=%lldMB handles=%lu | %s\n", i,
            private_bytes() / (1024 * 1024), (unsigned long)handle_count(), sbuf);
        std::fflush(stdout);
    };

    snapshot(0);
    for (int i = 1; i <= cycles; ++i) {
        void* hp = create();
        if (!hp) { std::printf("create failed\n"); break; }
        int rc = open_(hp, url, w, h, 1.0f, 1.0f);
        if (rc != 0) {
            err[0] = 0; last_error(hp, err, (size_t)sizeof(err));
            std::printf("cycle %d: open rc=%d err=%s\n", i, rc, err);
            destroy(hp);
            break;
        }
        // Warm up one frame like the preload path then pause/seek/render once.
        for (int k = 0; k < 200 && !has_frame(hp); ++k) {
            render(hp);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        // Optional steady-state rendering window (app presents ~60fps for seconds).
        if (const char* ms = std::getenv("WDY_PROBE_RENDER_MS")) {
            int total = std::atoi(ms);
            auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(total);
            while (std::chrono::steady_clock::now() < until) {
                render(hp);
                std::this_thread::sleep_for(std::chrono::milliseconds(16));
            }
        }
        set_paused(hp, 1);
        seek(hp, 0.0);
        render(hp);
        stop(hp);
        destroy(hp);
        snapshot(i);
    }
    FreeLibrary(dll);
    return 0;
}

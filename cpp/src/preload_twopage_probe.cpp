#define NOMINMAX
// Two-page preload simulation: keep a front full player + a back mini-preload
// candidate alive at the same time (same shape as ForYouPage), switch by
// promoting the candidate, suspending + disposing the outgoing player, and
// preloading the next candidate. Prints private bytes per cycle to expose any
// per-switch growth that needs two live devices.
//
// usage: preload_twopage_probe <url> [cycles=20] [w=774] [h=727] [play_ms=400]
#include <windows.h>
#include <psapi.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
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
static long long priv_mb() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc)))
        return (long long)pmc.PrivateUsage / (1024 * 1024);
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: preload_twopage_probe <url> [cycles] [w] [h] [play_ms]\n"); return 2; }
    const char* url = argv[1];
    int cycles = argc > 2 ? std::atoi(argv[2]) : 20;
    unsigned w = argc > 3 ? (unsigned)std::atoi(argv[3]) : 774;
    unsigned h = argc > 4 ? (unsigned)std::atoi(argv[4]) : 727;
    int play_ms = argc > 5 ? std::atoi(argv[5]) : 400;

    HMODULE dll = LoadLibraryExW(dll_next_to_exe().c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!dll) { std::printf("load DLL failed %lu\n", GetLastError()); return 1; }
    auto create = reinterpret_cast<void*(*)()>(GetProcAddress(dll, "wdy_player_create"));
    auto destroy = reinterpret_cast<void(*)(void*)>(GetProcAddress(dll, "wdy_player_destroy"));
    auto open_preload = reinterpret_cast<int(*)(void*, const char*, unsigned, unsigned, float, float)>(GetProcAddress(dll, "wdy_player_open_preload"));
    auto promote = reinterpret_cast<int(*)(void*, double)>(GetProcAddress(dll, "wdy_player_promote"));
    auto suspend = reinterpret_cast<void(*)(void*)>(GetProcAddress(dll, "wdy_player_suspend"));
    auto render = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll, "wdy_player_render"));
    auto set_paused = reinterpret_cast<void(*)(void*, int)>(GetProcAddress(dll, "wdy_player_set_paused"));
    auto stop = reinterpret_cast<void(*)(void*)>(GetProcAddress(dll, "wdy_player_stop"));
    auto stats = reinterpret_cast<int(*)(char*, int)>(GetProcAddress(dll, "wdy_player_stats"));
    if (!create || !destroy || !open_preload || !promote || !suspend || !render ||
        !set_paused || !stop || !stats) { std::printf("missing exports\n"); return 1; }

    auto snap = [&](const char* tag, int i) {
        char sbuf[640] = {0};
        stats(sbuf, (int)sizeof(sbuf));
        std::printf("%s %3d: priv=%lldMB | %s\n", tag, i, priv_mb(), sbuf);
        std::fflush(stdout);
    };

    void* front = nullptr;
    void* back = nullptr;
    // Initial: front cold-ish via preload+promote, back preload candidate.
    front = create();
    if (open_preload(front, url, w, h, 1.0f, 1.0f) != 0 || promote(front, 100.0) != 0) {
        std::printf("front open failed\n"); return 1;
    }
    set_paused(front, 0);
    back = create();
    if (open_preload(back, url, w, h, 1.0f, 1.0f) != 0) { std::printf("back preload failed\n"); return 1; }
    snap("init", 0);

    for (int i = 1; i <= cycles; ++i) {
        // switch: promote back, play
        if (promote(back, 100.0) != 0) { std::printf("cycle %d promote failed\n", i); break; }
        set_paused(back, 0);
        auto t0 = std::chrono::steady_clock::now();
        while (std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - t0).count() < play_ms) {
            render(back);
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        // outgoing goes standby + gets disposed (as Preload does on the back page)
        set_paused(front, 1);
        suspend(front);
        stop(front);
        destroy(front);
        front = back;
        back = nullptr;
        // next candidate
        back = create();
        if (open_preload(back, url, w, h, 1.0f, 1.0f) != 0) { std::printf("cycle %d preload failed\n", i); break; }
        snap("cycle", i);
    }
    set_paused(front, 1);
    suspend(front);
    stop(front);
    destroy(front);
    destroy(back);
    snap("done", cycles + 1);
    FreeLibrary(dll);
    return 0;
}

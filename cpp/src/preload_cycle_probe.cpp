#define NOMINMAX
// Cycle probe for the preload-ticket flow: repeat
//   create -> open_preload -> promote -> play -> suspend -> destroy
// and print private bytes / handles / native object counters after each cycle.
// Isolates per-switch leaks in the native preload/promote/suspend path.
//
// usage: preload_cycle_probe <url> [cycles=20] [w=774] [h=727] [play_ms=700]
#include <windows.h>
#include <psapi.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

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
static DWORD handle_count() { DWORD n = 0; GetProcessHandleCount(GetCurrentProcess(), &n); return n; }

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: preload_cycle_probe <url>[,<url2>...] [cycles] [w] [h] [play_ms]\n"); return 2; }
    std::string urlspec = argv[1];
    std::vector<std::string> urls;
    {
        size_t pos = 0;
        while (pos <= urlspec.size()) {
            size_t comma = urlspec.find(',', pos);
            if (comma == std::string::npos) { urls.push_back(urlspec.substr(pos)); break; }
            urls.push_back(urlspec.substr(pos, comma - pos));
            pos = comma + 1;
        }
    }
    int cycles = argc > 2 ? std::atoi(argv[2]) : 20;
    unsigned w = argc > 3 ? (unsigned)std::atoi(argv[3]) : 774;
    unsigned h = argc > 4 ? (unsigned)std::atoi(argv[4]) : 727;
    int play_ms = argc > 5 ? std::atoi(argv[5]) : 700;

    HMODULE dll = LoadLibraryExW(dll_next_to_exe().c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!dll) { std::printf("load DLL failed %lu\n", GetLastError()); return 1; }
    auto create = reinterpret_cast<void*(*)()>(GetProcAddress(dll, "wdy_player_create"));
    auto destroy = reinterpret_cast<void(*)(void*)>(GetProcAddress(dll, "wdy_player_destroy"));
    auto open_preload = reinterpret_cast<int(*)(void*, const char*, unsigned, unsigned, float, float)>(GetProcAddress(dll, "wdy_player_open_preload"));
    auto promote = reinterpret_cast<int(*)(void*, double)>(GetProcAddress(dll, "wdy_player_promote"));
    auto suspend = reinterpret_cast<void(*)(void*)>(GetProcAddress(dll, "wdy_player_suspend"));
    auto render = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll, "wdy_player_render"));
    auto has_frame = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll, "wdy_player_has_frame"));
    auto set_paused = reinterpret_cast<void(*)(void*, int)>(GetProcAddress(dll, "wdy_player_set_paused"));
    auto last_error = reinterpret_cast<int(*)(void*, char*, size_t)>(GetProcAddress(dll, "wdy_player_last_error"));
    auto stats = reinterpret_cast<int(*)(char*, int)>(GetProcAddress(dll, "wdy_player_stats"));
    if (!create || !destroy || !open_preload || !promote || !suspend || !render ||
        !has_frame || !set_paused || !stats) {
        std::printf("missing exports\n"); return 1;
    }
    auto snap = [&](int i, long long extra_ms) {
        char sbuf[640] = {0};
        stats(sbuf, (int)sizeof(sbuf));
        std::printf("cycle %3d: priv=%lldMB handles=%lu t=%lldms | %s\n", i,
            private_bytes() / (1024 * 1024), (unsigned long)handle_count(), extra_ms, sbuf);
        std::fflush(stdout);
    };

    snap(0, 0);
    char err[400];
    for (int i = 1; i <= cycles; ++i) {
        const char* url = urls[(size_t)((i - 1) % urls.size())].c_str();
        auto t0 = std::chrono::steady_clock::now();
        void* hp = create();
        int rc = open_preload(hp, url, w, h, 1.0f, 1.0f);
        if (rc != 0) {
            err[0] = 0; last_error(hp, err, sizeof(err));
            std::printf("cycle %d: open_preload rc=%d err=%s\n", i, rc, err);
            destroy(hp);
            break;
        }
        rc = promote(hp, 100.0);
        if (rc != 0) {
            err[0] = 0; last_error(hp, err, sizeof(err));
            std::printf("cycle %d: promote rc=%d err=%s\n", i, rc, err);
            destroy(hp);
            break;
        }
        set_paused(hp, 0);
        auto t1 = std::chrono::steady_clock::now();
        while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count() < play_ms) {
            render(hp);
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        bool hf = has_frame(hp) != 0;
        set_paused(hp, 1);
        suspend(hp);
        render(hp);
        long long priv_suspended = private_bytes() / (1024 * 1024);
        char sbuf2[640] = {0};
        stats(sbuf2, (int)sizeof(sbuf2));
        destroy(hp);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        snap(i, (long long)ms);
        std::printf("         after_suspend(before destroy) priv=%lldMB | %s\n", priv_suspended, sbuf2);
        std::fflush(stdout);
    }
    FreeLibrary(dll);
    return 0;
}

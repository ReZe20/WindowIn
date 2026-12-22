#define NOMINMAX
// Preload-ticket smoke probe: open_preload (mini pool + spool) -> promote
// (full decoder from the moved demux + spool) -> play -> suspend -> resume.
// Prints private bytes + native live-object counters at each step.
//
// usage: preload_promote_probe <url-or-file> [w=540] [h=960] [play_ms=2500]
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

static long long private_bytes() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        return (long long)pmc.PrivateUsage;
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: preload_promote_probe <url-or-file> [w] [h] [play_ms]\n"); return 2; }
    const char* url = argv[1];
    unsigned w = argc > 2 ? (unsigned)std::atoi(argv[2]) : 540;
    unsigned h = argc > 3 ? (unsigned)std::atoi(argv[3]) : 960;
    int play_ms = argc > 4 ? std::atoi(argv[4]) : 2500;

    HMODULE dll = LoadLibraryExW(dll_next_to_exe().c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!dll) { std::printf("load DLL failed %lu\n", GetLastError()); return 1; }

    auto create = reinterpret_cast<void*(*)()>(GetProcAddress(dll, "wdy_player_create"));
    auto destroy = reinterpret_cast<void(*)(void*)>(GetProcAddress(dll, "wdy_player_destroy"));
    auto open_preload = reinterpret_cast<int(*)(void*, const char*, unsigned, unsigned, float, float)>(GetProcAddress(dll, "wdy_player_open_preload"));
    auto promote = reinterpret_cast<int(*)(void*, double)>(GetProcAddress(dll, "wdy_player_promote"));
    auto can_promote = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll, "wdy_player_can_promote"));
    auto suspend = reinterpret_cast<void(*)(void*)>(GetProcAddress(dll, "wdy_player_suspend"));
    auto resume = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll, "wdy_player_resume"));
    auto is_suspended = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll, "wdy_player_is_suspended"));
    auto is_paused_fn = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll, "wdy_player_is_paused"));
    auto render = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll, "wdy_player_render"));
    auto has_frame = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll, "wdy_player_has_frame"));
    auto set_paused = reinterpret_cast<void(*)(void*, int)>(GetProcAddress(dll, "wdy_player_set_paused"));
    auto presented = reinterpret_cast<uint64_t(*)(void*, double*)>(GetProcAddress(dll, "wdy_player_last_presented"));
    auto position = reinterpret_cast<double(*)(void*)>(GetProcAddress(dll, "wdy_player_position"));
    auto duration = reinterpret_cast<double(*)(void*)>(GetProcAddress(dll, "wdy_player_duration"));
    auto stop = reinterpret_cast<void(*)(void*)>(GetProcAddress(dll, "wdy_player_stop"));
    auto last_error = reinterpret_cast<int(*)(void*, char*, size_t)>(GetProcAddress(dll, "wdy_player_last_error"));
    auto stats = reinterpret_cast<int(*)(char*, int)>(GetProcAddress(dll, "wdy_player_stats"));
    if (!create || !destroy || !open_preload || !promote || !can_promote || !suspend || !resume ||
        !presented || !is_suspended || !render || !has_frame || !set_paused || !position || !stop || !stats) {
        std::printf("missing exports\n"); return 1;
    }

    auto snap = [&](const char* tag) {
        char sbuf[640] = {0};
        stats(sbuf, (int)sizeof(sbuf));
        std::printf("[%s] priv=%lldMB | %s\n", tag, private_bytes() / (1024 * 1024), sbuf);
        std::fflush(stdout);
    };

    auto now = []() { return std::chrono::steady_clock::now(); };
    auto ms_since = [&](std::chrono::steady_clock::time_point t) {
        return (long long)std::chrono::duration_cast<std::chrono::milliseconds>(now() - t).count();
    };

    snap("idle");
    void* hp = create();
    char err[400] = {0};
    auto t0 = now();
    int rc = open_preload(hp, url, w, h, 1.0f, 1.0f);
    std::printf("open_preload rc=%d in %lldms has_frame=%d can_promote=%d duration=%.2f\n",
        rc, ms_since(t0), has_frame(hp), can_promote(hp), duration(hp));
    if (rc != 0) {
        last_error(hp, err, sizeof(err));
        std::printf("open_preload error: %s\n", err);
        destroy(hp);
        return 1;
    }
    snap("preloaded");

    t0 = now();
    rc = promote(hp, 0.0);
    std::printf("promote rc=%d in %lldms has_frame=%d\n", rc, ms_since(t0), has_frame(hp));
    if (rc != 0) {
        last_error(hp, err, sizeof(err));
        std::printf("promote error: %s\n", err);
        destroy(hp);
        return 1;
    }
    snap("promoted");

    set_paused(hp, 0);
    t0 = now();
    double last_pos = -1.0;
    int moved = 0;
    int ticks = 0;
    while (ms_since(t0) < play_ms) {
        render(hp);
        ticks++;
        double p = position(hp);
        if (p > last_pos + 0.05) {
            moved++;
            last_pos = p;
            std::printf("  t=%lldms pos=%.2f\n", ms_since(t0), p);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }
    std::printf("play done: ticks=%d pos=%.2f moved_events=%d\n", ticks, position(hp), moved);
    snap("playing");

    set_paused(hp, 1);
    double pos_before = position(hp);
    suspend(hp);
    std::printf("after suspend: is_suspended=%d has_frame=%d pos %.2f -> %.2f\n",
        is_suspended(hp), has_frame(hp), pos_before, position(hp));
    render(hp);
    snap("suspended");

    double pts = 0;
    auto previous = presented(hp, &pts);
    auto r0 = now();
    rc = resume(hp);
    auto resume_ms = ms_since(r0);
    set_paused(hp, 0);
    std::printf("resume rc=%d is_suspended=%d is_paused=%d took=%lldms\n", rc, is_suspended(hp), is_paused_fn ? is_paused_fn(hp) : -1, resume_ms);
    t0 = now();
    double pos_after = position(hp);
    long long first_present_ms = -1;
    double first_pts = -1.0;
    while (ms_since(t0) < 1500) {
        render(hp);
        if (presented(hp, &pts) > previous) {
            first_present_ms = ms_since(r0);
            first_pts = pts;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    std::printf("after resume: target=%.3f first_pts=%.3f resume_to_frame=%lldms\n",
        pos_after, first_pts, first_present_ms);
    {
        err[0] = 0;
        last_error(hp, err, sizeof(err));
        std::printf("last_error=[%s]\n", err);
    }
    snap("resumed");

    stop(hp);
    destroy(hp);
    snap("destroyed");
    FreeLibrary(dll);
    return rc == 0 && first_present_ms >= 0 && first_pts + 0.05 >= pos_after ? 0 : 3;
}

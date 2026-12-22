#define NOMINMAX
// Cycle probe for the preload-ticket flow: repeat
//   create -> open_preload -> promote -> play -> suspend -> destroy
// and print private bytes / handles / native object counters after each cycle.
// Isolates per-switch leaks in the native preload/promote/suspend path.
//
// usage: preload_cycle_probe <url> [cycles=20] [w=774] [h=727] [play_ms=700]
#include <windows.h>
#include <psapi.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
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

static unsigned long long filetime_ticks(FILETIME time) {
    return (static_cast<unsigned long long>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

using Microsoft::WRL::ComPtr;

static ComPtr<IDXGIAdapter3> player_adapter(void* player, int (*get_chain)(void*, void**)) {
    void* raw = nullptr;
    if (get_chain(player, &raw) != 0 || !raw) return {};
    ComPtr<IUnknown> owner;
    owner.Attach(static_cast<IUnknown*>(raw));
    ComPtr<IDXGISwapChain> chain;
    ComPtr<IDXGIDevice> device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIAdapter3> result;
    if (SUCCEEDED(owner.As(&chain)) && SUCCEEDED(chain->GetDevice(IID_PPV_ARGS(&device))) &&
        SUCCEEDED(device->GetAdapter(&adapter))) adapter.As(&result);
    return result;
}

static long long local_mb(IDXGIAdapter3* adapter) {
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (!adapter || FAILED(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return -1;
    return static_cast<long long>(info.CurrentUsage / (1024 * 1024));
}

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
    auto get_chain = reinterpret_cast<int(*)(void*, void**)>(GetProcAddress(dll, "wdy_player_get_swap_chain"));
    auto render = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll, "wdy_player_render"));
    auto presented = reinterpret_cast<uint64_t(*)(void*, double*)>(GetProcAddress(dll, "wdy_player_last_presented"));
    auto has_frame = reinterpret_cast<int(*)(void*)>(GetProcAddress(dll, "wdy_player_has_frame"));
    auto set_paused = reinterpret_cast<void(*)(void*, int)>(GetProcAddress(dll, "wdy_player_set_paused"));
    auto last_error = reinterpret_cast<int(*)(void*, char*, size_t)>(GetProcAddress(dll, "wdy_player_last_error"));
    auto stats = reinterpret_cast<int(*)(char*, int)>(GetProcAddress(dll, "wdy_player_stats"));
    if (!create || !destroy || !open_preload || !promote || !suspend || !render ||
        !get_chain || !presented || !has_frame || !set_paused || !last_error || !stats) {
        std::printf("missing exports\n"); return 1;
    }
    auto snap = [&](int i, long long extra_ms) {
        char sbuf[640] = {0};
        stats(sbuf, (int)sizeof(sbuf));
        std::printf("cycle %3d: priv=%lldMB handles=%lu t=%lldms | %s\n", i,
            private_bytes() / (1024 * 1024), (unsigned long)handle_count(), extra_ms, sbuf);
        FILETIME created{}, exited{}, kernel{}, user{};
        IO_COUNTERS io{};
        if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) &&
            GetProcessIoCounters(GetCurrentProcess(), &io)) {
            std::printf("process %d: cpu=%.2fms read=%lluB write=%lluB\n", i,
                (filetime_ticks(kernel) + filetime_ticks(user)) / 10000.0,
                io.ReadTransferCount, io.WriteTransferCount);
        }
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
            return 1;
        }
        auto ready = std::chrono::steady_clock::now();
        rc = promote(hp, 0.0);
        if (rc != 0) {
            err[0] = 0; last_error(hp, err, sizeof(err));
            std::printf("cycle %d: promote rc=%d err=%s\n", i, rc, err);
            destroy(hp);
            return 1;
        }
        set_paused(hp, 0);
        auto t1 = std::chrono::steady_clock::now();
        long long first_ms = -1;
        long long playback_ms = -1;
        double pts = 0;
        const auto previous = presented(hp, &pts);
        while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t1).count() < play_ms) {
            render(hp);
            if (first_ms < 0 && has_frame(hp))
                first_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - ready).count();
            if (playback_ms < 0 && presented(hp, &pts) > previous)
                playback_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - ready).count();
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        auto load_ms = std::chrono::duration_cast<std::chrono::milliseconds>(ready - t0).count();
        std::printf("frame %d: preload=%lldms promote_to_frame=%lldms promote_to_new_frame=%lldms priv=%lldMB\n",
                    i, (long long)load_ms, first_ms, playback_ms, private_bytes() / (1024 * 1024));
        if (first_ms < 0 || (play_ms >= 420 && playback_ms < 0)) {
            destroy(hp);
            return 1;
        }
        auto adapter = player_adapter(hp, get_chain);
        long long active_mb = local_mb(adapter.Get());
        char active[640] = {0};
        stats(active, (int)sizeof(active));
        set_paused(hp, 1);
        suspend(hp);
        render(hp);
        long long priv_suspended = private_bytes() / (1024 * 1024);
        char sbuf2[640] = {0};
        stats(sbuf2, (int)sizeof(sbuf2));
        long long suspended_mb = local_mb(adapter.Get());
        destroy(hp);
        std::printf("gpu %d: active=%lldMB suspended=%lldMB destroyed=%lldMB | %s\n",
            i, active_mb, suspended_mb, local_mb(adapter.Get()), active);
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        snap(i, (long long)ms);
        std::printf("         after_suspend(before destroy) priv=%lldMB | %s\n", priv_suspended, sbuf2);
        std::fflush(stdout);
    }
    FreeLibrary(dll);
    return 0;
}

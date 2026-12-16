// L1 ABI probe: load THIS build's DLL by absolute path and exercise all 28
// exports, asserting return contracts last_error length/NUL behavior.
// Mirrors C# [DllImport(Cdecl)] binding without launching any GUI.
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>

static int g_fail = 0;
#define EXPECT(cond, msg) do { if (!(cond)) { std::printf("  FAIL: %s\n", msg); ++g_fail; } } while (0)

// Build the absolute WIDE path of windouyin_player.dll next to this probe exe.
static std::wstring dll_path() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring ws = n > 0 ? buf : L"";
    size_t slash = ws.find_last_of(L"\\/");
    if (slash != std::wstring::npos) ws.erase(slash);
    ws += L"\\windouyin_player.dll";
    return ws;
}

int main() {
    std::wstring wpath = dll_path();
    std::wprintf(L"loading: %s\n", wpath.c_str());
    HMODULE dll = LoadLibraryExW(
        wpath.c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!dll) { std::wprintf(L"L1 PROBE: FAIL - cannot load DLL (err=%lu)\n", GetLastError()); return 1; }

    int resolved = 0, total = 0;
#define RESOLVE(var, name) do { \
        ++total; \
        (var) = reinterpret_cast<decltype(var)>(GetProcAddress(dll, name)); \
        if (!(var)) std::printf("  MISSING: %s\n", name); else ++resolved; \
    } while (0)

    void* (*create)() = nullptr;
    void (*destroy)(void*) = nullptr;
    int (*open_)(void*, const char*, unsigned, unsigned, float, float) = nullptr;
    int (*video_width)(void*) = nullptr;
    int (*video_height)(void*) = nullptr;
    int (*get_content_rect)(void*, unsigned*, unsigned*, unsigned*, unsigned*) = nullptr;
    int (*get_swap_chain)(void*, void**) = nullptr;
    int (*render)(void*) = nullptr;
    int (*resize_)(void*, unsigned, unsigned, float, float) = nullptr;
    void (*set_paused)(void*, int) = nullptr;
    void (*cancel)(void*) = nullptr;
    void (*toggle_pause)(void*) = nullptr;
    int (*seek)(void*, double) = nullptr;
    void (*set_volume)(void*, double) = nullptr;
    int (*set_super_resolution)(void*, int, float) = nullptr;
    int (*set_content_rect)(void*, unsigned, unsigned, unsigned, unsigned) = nullptr;
    int (*set_b2lite_activity)(void*, unsigned, unsigned, const float*, size_t, const float*, size_t) = nullptr;
    int (*set_b2lite_activity_luma)(void*, unsigned, unsigned, const float*, size_t, const float*, size_t, const unsigned char*, size_t, unsigned, unsigned, size_t) = nullptr;
    int (*set_b2lite_counts_luma)(void*, unsigned, unsigned, const unsigned long long*, size_t, const unsigned long long*, size_t, unsigned long long, const unsigned char*, size_t, unsigned, unsigned, size_t) = nullptr;
    double (*position)(void*) = nullptr;
    double (*duration)(void*) = nullptr;
    int (*is_paused)(void*) = nullptr;
    int (*has_frame)(void*) = nullptr;
    void (*stop)(void*) = nullptr;
    size_t (*last_error)(void*, char*, size_t) = nullptr;
    int (*cache_put)(const char*, const char*, const char*, unsigned long long, unsigned long long, const unsigned char*, size_t, unsigned char, int) = nullptr;
    int (*cache_has)(const char*, const char*, const char*, unsigned long long) = nullptr;
    unsigned long long (*cache_used_bytes)() = nullptr;

    RESOLVE(create, "wdy_player_create");
    RESOLVE(destroy, "wdy_player_destroy");
    RESOLVE(open_, "wdy_player_open");
    RESOLVE(video_width, "wdy_player_video_width");
    RESOLVE(video_height, "wdy_player_video_height");
    RESOLVE(get_content_rect, "wdy_player_get_content_rect");
    RESOLVE(get_swap_chain, "wdy_player_get_swap_chain");
    RESOLVE(render, "wdy_player_render");
    RESOLVE(resize_, "wdy_player_resize");
    RESOLVE(set_paused, "wdy_player_set_paused");
    RESOLVE(cancel, "wdy_player_cancel");
    RESOLVE(toggle_pause, "wdy_player_toggle_pause");
    RESOLVE(seek, "wdy_player_seek");
    RESOLVE(set_volume, "wdy_player_set_volume");
    RESOLVE(set_super_resolution, "wdy_player_set_super_resolution");
    RESOLVE(set_content_rect, "wdy_player_set_content_rect");
    RESOLVE(set_b2lite_activity, "wdy_player_set_b2lite_activity");
    RESOLVE(set_b2lite_activity_luma, "wdy_player_set_b2lite_activity_with_luma");
    RESOLVE(set_b2lite_counts_luma, "wdy_player_set_b2lite_counts_with_luma");
    RESOLVE(position, "wdy_player_position");
    RESOLVE(duration, "wdy_player_duration");
    RESOLVE(is_paused, "wdy_player_is_paused");
    RESOLVE(has_frame, "wdy_player_has_frame");
    RESOLVE(stop, "wdy_player_stop");
    RESOLVE(last_error, "wdy_player_last_error");
    RESOLVE(cache_put, "wdy_player_cache_put");
    RESOLVE(cache_has, "wdy_player_cache_has");
    RESOLVE(cache_used_bytes, "wdy_player_cache_used_bytes");
#undef RESOLVE
    std::printf("symbols resolved: %d/%d\n", resolved, total);
    EXPECT(resolved == total, "all 28 symbols must resolve");
    if (resolved != total) { FreeLibrary(dll); return 1; } // don't call null pointers

    // Create handle + assert contract.
    void* h = create();
    EXPECT(h != nullptr, "create must return a non-null handle");

    // Null-path guard (Rust returns -2 before touching the player).
    EXPECT(open_(h, nullptr, 100, 100, 1, 1) == -2, "open(null path) must be -2");

    // Every remaining export is callable with dummy args and must not crash.
    // Value-returning stubs must match the Rust fallback values.
    EXPECT(video_width(h) == 0, "video_width fallback 0");
    EXPECT(video_height(h) == 0, "video_height fallback 0");
    unsigned x=9,y=9,w=9,ht=9;
    EXPECT(get_content_rect(h, &x,&y,&w,&ht) == 1, "get_content_rect returns 1 (full frame)");
    void* sc = nullptr;
    EXPECT(get_swap_chain(h, &sc) == -1, "get_swap_chain fallback -1");
    EXPECT(render(h) == 0, "render (no source) succeeds");
    EXPECT(resize_(h, 100, 100, 1, 1) == 0, "resize (no source) succeeds");
    EXPECT(seek(h, 3.0) == 0, "seek (no source) succeeds");
    EXPECT(set_super_resolution(h, 1, 0) == 0, "set_super_resolution succeeds");
    EXPECT(set_content_rect(h, 0,0,10,10) == 0, "set_content_rect succeeds");
    float row[2] = {1,1};
    EXPECT(set_b2lite_activity(h, 100,100, row,2, row,2) == 0, "set_b2lite_activity accepted");
    EXPECT(set_b2lite_activity_luma(h, 100,100, row,2, row,2, nullptr,0,0,0,0) == 0, "activity_with_luma accepted");
    unsigned long long cnt[2] = {1,1};
    EXPECT(set_b2lite_counts_luma(h, 100,100, cnt,2, cnt,2, 10, nullptr,0,0,0,0) == 0, "counts_with_luma accepted");
    EXPECT(position(h) == 0.0, "position fallback 0.0");
    EXPECT(duration(h) == 0.0, "duration fallback 0.0");
    EXPECT(is_paused(h) == 0, "is_paused default false");
    EXPECT(has_frame(h) == 0, "has_frame fallback 0");
    // void-returning exports: just call, survival is the assertion.
    set_paused(h, 1); cancel(h); toggle_pause(h); set_volume(h, 0.5); stop(h);

    // last_error: failed open wrote a message; query length, then NUL truncation.
    (void)open_(h, "dummy.mp4", 100, 100, 1, 1); // sets error text
    size_t need = last_error(h, nullptr, 0);
    EXPECT(need > 0, "last_error query length > 0 after failed open");
    char sbuf[8] = {0};
    size_t n2 = last_error(h, sbuf, sizeof(sbuf));
    EXPECT(n2 == need, "last_error returns required length with small buffer");
    EXPECT(strlen(sbuf) == sizeof(sbuf) - 1, "last_error NUL-terminates/truncates to len-1");
    char bbuf[512] = {0};
    size_t n3 = last_error(h, bbuf, sizeof(bbuf));
    EXPECT(n3 == need && strlen(bbuf) == need, "last_error full copy into large buffer");

    // cache exports are static (no handle) but must resolve and run.
    const unsigned char dummy_bytes[2] = {1,2};
    // The store is real now and may already hold data from earlier runs, so
    // compare against the baseline instead of assuming an empty cache.
    unsigned long long cache_before = cache_used_bytes();
    EXPECT(cache_put("v","q","o", 10,0, dummy_bytes,2, 0,0) <= 0, "cache_put rejects length mismatch");
    EXPECT(cache_has("v","q","o", 0) == 0, "cache_has rejects unknown key");
    EXPECT(cache_used_bytes() == cache_before, "failed cache_put leaves store unchanged");

    destroy(h);

    FreeLibrary(dll);
    std::printf("L1 PROBE: %s (%d contract failures)\n", g_fail == 0 ? "PASS" : "FAIL", g_fail);
    return g_fail == 0 ? 0 : 1;
}

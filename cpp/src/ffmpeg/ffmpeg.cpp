// Implementation of the runtime FFmpeg loader. Keep comments ASCII.
#include "ffmpeg/ffmpeg.h"
#include "env_util.h"

#include <windows.h>

#include <cstring>
#include <sstream>

namespace wdy {
namespace {

constexpr const wchar_t* FFMPEG_DIR_ENV = L"WDY_FFMPEG_DIR";
constexpr const wchar_t* AVFORMAT_DLL = L"avformat-62.dll";
constexpr const wchar_t* AVCODEC_DLL = L"avcodec-62.dll";
constexpr const wchar_t* AVUTIL_DLL = L"avutil-60.dll";
constexpr const wchar_t* SWRESAMPLE_DLL = L"swresample-6.dll";

// All filesystem paths use wide chars: install dirs / WDY_FFMPEG_DIR may hold
// characters outside the active ANSI code page (review P2).
bool path_exists(const std::wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}
bool is_directory(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

// Normalize to an absolute path so LoadLibraryEx doesn't depend on CWD.
std::wstring absolute_path(const std::wstring& p) {
    if (p.empty()) return p;
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetFullPathNameW(p.c_str(), MAX_PATH, buf, nullptr);
    if (n == 0 || n >= MAX_PATH) return p;
    return buf;
}

std::wstring join_path(const std::wstring& dir, const wchar_t* name) {
    std::wstring p = dir;
    if (!p.empty() && p.back() != L'\\' && p.back() != L'/') p += L'\\';
    return p + name;
}

std::wstring dirname_of(const std::wstring& file) {
    std::wstring r = file;
    size_t pos = r.find_last_of(L"\\/");
    if (pos != std::wstring::npos) r.erase(pos);
    return r;
}

void push_unique(std::vector<std::wstring>& out, const std::wstring& raw) {
    if (raw.empty()) return;
    std::wstring p = absolute_path(raw);
    for (const auto& e : out) if (e == p) return;
    out.push_back(p);
}

std::wstring exe_dir() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return n > 0 ? dirname_of(buf) : std::wstring();
}

std::wstring cwd() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetCurrentDirectoryW(MAX_PATH, buf);
    return n > 0 ? std::wstring(buf) : std::wstring();
}

void add_ancestors(std::vector<std::wstring>& roots, std::wstring start) {
    for (int i = 0; i < 10 && !start.empty(); ++i) {
        push_unique(roots, start);
        size_t pos = start.find_last_of(L"\\/");
        if (pos == std::wstring::npos) break;
        if (pos == 0 || (pos == 2 && start[1] == L':')) { // drive root
            if (pos == 2) push_unique(roots, start.substr(0, 3));
            break;
        }
        start = start.substr(0, pos);
    }
}

std::string narrow(const std::wstring& s) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), out.data(), n, nullptr, nullptr);
    return out;
}

bool has_all_dlls(const std::wstring& dir) {
    return path_exists(join_path(dir, AVFORMAT_DLL)) &&
           path_exists(join_path(dir, AVCODEC_DLL)) &&
           path_exists(join_path(dir, AVUTIL_DLL)) &&
           path_exists(join_path(dir, SWRESAMPLE_DLL));
}

// RAII guard for a single DLL handle during load(). Frees on any failure;
// released (leaked on purpose) only after total success.
struct ScopedLibrary {
    HMODULE h = nullptr;
    ~ScopedLibrary() { if (h) FreeLibrary(h); }
    HMODULE release() { HMODULE t = h; h = nullptr; return t; }
};

} // namespace

std::wstring Ffmpeg::discover_directory() {
    std::vector<std::wstring> candidates;

    // WDY_FFMPEG_DIR may name either the DLL directory or one of the DLL files.
    // Distinguish file from directory (review P1): a real directory must NOT be
    // mistaken for a file and have its parent pushed.
    // Win32 read: the host may set this at runtime (CRT _wgetenv would miss it).
    std::wstring env_value = env_utf16("WDY_FFMPEG_DIR");
    const wchar_t* env = env_value.empty() ? nullptr : env_value.c_str();
    if (env && *env) {
        std::wstring p(env);
        if (path_exists(p)) {
            if (!is_directory(p)) p = dirname_of(p); // a file -> parent dir
            push_unique(candidates, p);
        } else {
            push_unique(candidates, p); // let has_all_dlls report it as missing
        }
    }

    std::wstring exedir = exe_dir();
    if (!exedir.empty()) {
        push_unique(candidates, exedir);
        // 随包副本：native/ffmpeg/win-x64 被拷到输出根下的 ffmpeg/
        push_unique(candidates, exedir + L"\\ffmpeg");
        push_unique(candidates, exedir + L"\\runtimes\\win-x64\\native");
        push_unique(candidates, exedir + L"\\native");
    }
    push_unique(candidates, cwd());

    std::vector<std::wstring> roots;
    if (!exedir.empty()) add_ancestors(roots, exedir);
    if (!cwd().empty()) add_ancestors(roots, cwd());
    for (const auto& root : roots) {
        // 开发树：<repo>/native/ffmpeg/win-x64；旧的 WinDouYin.Mpv 位置留作回退
        push_unique(candidates, root + L"\\native\\ffmpeg\\win-x64");
        push_unique(candidates, root + L"\\WinDouYin.Mpv\\native\\win-x64");
        push_unique(candidates, root + L"\\WinDouYin.Mpv\\native");
        push_unique(candidates, root + L"\\runtimes\\win-x64\\native");
        push_unique(candidates, root);
    }

    std::wostringstream tried;
    for (const auto& dir : candidates) {
        if (!has_all_dlls(dir)) {
            tried << L"  " << dir << L" (missing FFmpeg DLLs)\n";
            continue;
        }
        return dir; // absolute (push_unique normalized it)
    }
    throw FfmpegError("FFmpeg DLLs not found. Tried:\n" + narrow(tried.str()));
}

void* Ffmpeg::Library::symbol(const char* name, const char* lib_name) const {
    if (!handle) throw FfmpegError(std::string("library not loaded: ") + lib_name);
    void* p = reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle), name));
    if (!p) throw FfmpegError(std::string("missing symbol ") + name + " in " + lib_name);
    return p;
}

Ffmpeg& Ffmpeg::ensure_loaded() {
    // Leaked singleton on purpose (review P2): no Library destructor runs
    // FreeLibrary during DllMain(PROCESS_DETACH) -> no loader-lock deadlock.
    // One process-wide instance lives until OS teardown.
    static Ffmpeg* instance = [] {
        Ffmpeg* p = new Ffmpeg();
        p->load();
        return p;
    }();
    return *instance;
}

void Ffmpeg::load() {
    std::wstring dir = discover_directory();
    directory_ = narrow(dir);

    // DLL_LOAD_DIR makes each DLL's dependencies (libwinpthread-1.dll, etc.)
    // resolve from its own directory, not the host exe's directory.
    constexpr DWORD flags = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS;

    // Local RAII handles: any failure below frees everything. Publish to the
    // instance members only after symbol binding AND the ABI guard pass (P2).
    ScopedLibrary avutil, avcodec, avformat, swresample;
    auto load_one = [&](ScopedLibrary& slot, const wchar_t* name) {
        slot.h = LoadLibraryExW(join_path(dir, name).c_str(), nullptr, flags);
        if (!slot.h) {
            DWORD err = GetLastError(); // capture immediately, before other calls
            throw FfmpegError(std::string("failed to load ") + narrow(name) +
                              " (GetLastError=" + std::to_string(err) + ") from " + directory_);
        }
    };
    load_one(avutil, AVUTIL_DLL);
    load_one(avcodec, AVCODEC_DLL);
    load_one(avformat, AVFORMAT_DLL);
    load_one(swresample, SWRESAMPLE_DLL);

    // Build into a local table; publish only on total success.
    FfmpegApi api{};
#define BIND(field, lib, name) \
    api.field = reinterpret_cast<decltype(api.field)>( \
        GetProcAddress(lib.h, name)); \
    if (!api.field) throw FfmpegError(std::string("missing symbol ") + name + " in " #lib)
    BIND(avutil_version, avutil, "avutil_version");
    BIND(av_version_info, avutil, "av_version_info");
    BIND(av_strerror, avutil, "av_strerror");
    BIND(av_opt_set_int, avutil, "av_opt_set_int");
    BIND(av_frame_alloc, avutil, "av_frame_alloc");
    BIND(av_frame_free, avutil, "av_frame_free");
    BIND(av_frame_unref, avutil, "av_frame_unref");
    BIND(av_buffer_ref, avutil, "av_buffer_ref");
    BIND(av_buffer_unref, avutil, "av_buffer_unref");
    BIND(av_dict_set, avutil, "av_dict_set");
    BIND(av_dict_free, avutil, "av_dict_free");
    BIND(av_hwdevice_ctx_create, avutil, "av_hwdevice_ctx_create");
    BIND(av_hwdevice_ctx_alloc, avutil, "av_hwdevice_ctx_alloc");
    BIND(av_hwdevice_ctx_init, avutil, "av_hwdevice_ctx_init");
    BIND(av_hwframe_ctx_init, avutil, "av_hwframe_ctx_init");
    BIND(av_hwframe_transfer_data, avutil, "av_hwframe_transfer_data");
    BIND(av_get_pix_fmt_name, avutil, "av_get_pix_fmt_name");
    BIND(av_get_pix_fmt, avutil, "av_get_pix_fmt");
    BIND(av_channel_layout_default, avutil, "av_channel_layout_default");

    BIND(swr_alloc_set_opts2, swresample, "swr_alloc_set_opts2");
    BIND(swr_init, swresample, "swr_init");
    BIND(swr_convert, swresample, "swr_convert");
    BIND(swr_get_out_samples, swresample, "swr_get_out_samples");
    BIND(swr_free, swresample, "swr_free");

    BIND(avformat_version, avformat, "avformat_version");
    BIND(avformat_alloc_context, avformat, "avformat_alloc_context");
    BIND(avformat_free_context, avformat, "avformat_free_context");
    BIND(avio_open2, avformat, "avio_open2");
    BIND(avio_context_free, avformat, "avio_context_free");
    BIND(avio_closep, avformat, "avio_closep");
    BIND(avio_alloc_context, avformat, "avio_alloc_context");
    BIND(avio_read, avformat, "avio_read");
    BIND(avio_seek, avformat, "avio_seek");
    BIND(avio_size, avformat, "avio_size");
    BIND(av_malloc, avutil, "av_malloc");
    BIND(av_free, avutil, "av_free");
    BIND(avformat_open_input, avformat, "avformat_open_input");
    BIND(avformat_find_stream_info, avformat, "avformat_find_stream_info");
    BIND(avformat_close_input, avformat, "avformat_close_input");
    BIND(avformat_network_init, avformat, "avformat_network_init");
    BIND(av_find_best_stream, avformat, "av_find_best_stream");
    BIND(av_read_frame, avformat, "av_read_frame");
    BIND(avformat_seek_file, avformat, "avformat_seek_file");
    BIND(avformat_flush, avformat, "avformat_flush");
    BIND(av_guess_frame_rate, avformat, "av_guess_frame_rate");

    BIND(avcodec_version, avcodec, "avcodec_version");
    BIND(avcodec_find_decoder, avcodec, "avcodec_find_decoder");
    BIND(avcodec_alloc_context3, avcodec, "avcodec_alloc_context3");
    BIND(avcodec_free_context, avcodec, "avcodec_free_context");
    BIND(avcodec_parameters_to_context, avcodec, "avcodec_parameters_to_context");
    BIND(avcodec_open2, avcodec, "avcodec_open2");
    BIND(avcodec_default_get_format, avcodec, "avcodec_default_get_format");
    BIND(avcodec_get_hw_frames_parameters, avcodec, "avcodec_get_hw_frames_parameters");
    BIND(avcodec_send_packet, avcodec, "avcodec_send_packet");
    BIND(avcodec_receive_frame, avcodec, "avcodec_receive_frame");
    BIND(avcodec_flush_buffers, avcodec, "avcodec_flush_buffers");
    BIND(avcodec_get_name, avcodec, "avcodec_get_name");
    BIND(av_packet_alloc, avcodec, "av_packet_alloc");
    BIND(av_packet_free, avcodec, "av_packet_free");
    BIND(av_packet_unref, avcodec, "av_packet_unref");
    BIND(av_packet_clone, avcodec, "av_packet_clone");
#undef BIND

    // ABI guard: reject a system FFmpeg 9 sneaking in via WDY_FFMPEG_DIR.
    auto v = Versions{api.avformat_version(), api.avcodec_version(), api.avutil_version()};
    if (v.avformat >> 16 != 62 || v.avcodec >> 16 != 62 || v.avutil >> 16 != 60) {
        std::ostringstream ss;
        ss << "expected avformat 62 / avcodec 62 / avutil 60, got "
           << (v.avformat >> 16) << '.' << (v.avcodec >> 16) << '.' << (v.avutil >> 16)
           << " from " << directory_;
        throw FfmpegError(ss.str());
    }

    // Total success: release handles from RAII guards (deliberate leak) + publish.
    avutil_.handle = avutil.release();
    avcodec_.handle = avcodec.release();
    avformat_.handle = avformat.release();
    swresample_.handle = swresample.release();
    api_ = api;
}

Versions Ffmpeg::versions() const {
    return {api_.avformat_version(), api_.avcodec_version(), api_.avutil_version()};
}

c_int Ffmpeg::check(const char* operation, c_int code) const {
    if (code >= 0) return 0;
    throw FfmpegError(std::string(operation) + " failed: " + error_string(code));
}

std::string Ffmpeg::error_string(c_int code) const {
    char buf[512]{};
    if (api_.av_strerror(code, buf, sizeof(buf)) < 0)
        return "unknown FFmpeg error " + std::to_string(code);
    return buf;
}

} // namespace wdy

#include "env_util.h"

#include <windows.h>

#include <cstdint>

namespace wdy {
namespace {
std::wstring read_wide(const char* name) {
    wchar_t wname[64];
    if (MultiByteToWideChar(CP_UTF8, 0, name, -1, wname, 64) <= 0) return {};
    wchar_t buf[1024];
    DWORD n = GetEnvironmentVariableW(wname, buf, 1024);
    if (n == 0 || n >= 1024) return {};
    return std::wstring(buf, n);
}
} // namespace

std::string env_utf8(const char* name) {
    std::wstring w = read_wide(name);
    if (w.empty()) return {};
    char out[1024];
    int m = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), out,
                                (int)sizeof(out) - 1, nullptr, nullptr);
    if (m <= 0) return {};
    out[m] = 0;
    return std::string(out);
}

std::wstring env_utf16(const char* name) { return read_wide(name); }

} // namespace wdy

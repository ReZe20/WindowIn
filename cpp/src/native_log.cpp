#include "native_log.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <mutex>
#include <string>

namespace wdy {
namespace {
std::mutex g_mu;

const char* log_path() {
    static std::string path;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        const char* local = std::getenv("LOCALAPPDATA");
        if (local && *local) path = std::string(local) + "\\WinDouYin\\native.log";
    }
    return path.empty() ? nullptr : path.c_str();
}
} // namespace

void native_log(const char* fmt, ...) {
    const char* path = log_path();
    if (!path) return;
    char body[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(body, sizeof(body), fmt, ap);
    va_end(ap);

    std::lock_guard<std::mutex> lk(g_mu);
    std::FILE* f = std::fopen(path, "a");
    if (!f) return;
    std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &now);
    std::fprintf(f, "%02d:%02d:%02d.%03d native: %s\n",
                 tm.tm_hour, tm.tm_min, tm.tm_sec, 0, body);
    std::fclose(f);
}

} // namespace wdy

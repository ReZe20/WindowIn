// Lightweight process-wide live-object counters for memory diagnostics.
// Header-only: the inline function-local static is shared by every TU that
// includes this header inside one binary (COMDAT), so all layers see the same
// counters. Nothing here allocates; safe to touch from any thread.
#pragma once

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>

namespace wdy {

struct NativeStats {
    std::atomic<long long> players{0};          // live wdy_player handles
    std::atomic<long long> players_peak{0};
    std::atomic<long long> sources{0};          // open Player::State (demux+decode+renderer+audio)
    std::atomic<long long> sources_peak{0};
    std::atomic<long long> decoders{0};         // live D3D11VA decoders
    std::atomic<long long> decoders_peak{0};
    std::atomic<long long> renderers{0};        // live D3D11 renderers (swap chain owners)
    std::atomic<long long> demux_threads{0};
    std::atomic<long long> decode_threads{0};
    std::atomic<long long> sinks{0};            // live WASAPI sinks
    std::atomic<long long> devices{0};          // live D3D11 devices
    std::atomic<long long> devices_peak{0};
    std::atomic<long long> surface_bytes{0};    // estimated D3D11VA surface pool bytes
    std::atomic<long long> sources_created{0};
    std::atomic<long long> decoders_created{0};
    std::atomic<long long> devices_created{0};
};

inline NativeStats& stats() {
    static NativeStats s;
    return s;
}

inline long long bump_counter(std::atomic<long long>& counter,
                              std::atomic<long long>& peak, long long delta) {
    long long now = counter.fetch_add(delta) + delta;
    if (delta > 0) {
        long long p = peak.load();
        while (now > p && !peak.compare_exchange_weak(p, now)) {}
    }
    return now;
}

// RAII token: +1 on construction, -1 on destruction; movable so containing
// objects keep counting correctly through moves.
struct CounterToken {
    std::atomic<long long>* counter = nullptr;
    CounterToken() = default;
    explicit CounterToken(std::atomic<long long>* c) : counter(c) {
        if (counter) counter->fetch_add(1);
    }
    ~CounterToken() {
        if (counter) counter->fetch_sub(1);
    }
    CounterToken(const CounterToken&) = delete;
    CounterToken& operator=(const CounterToken&) = delete;
    CounterToken(CounterToken&& o) noexcept : counter(o.counter) { o.counter = nullptr; }
    CounterToken& operator=(CounterToken&& o) noexcept {
        if (this != &o) {
            if (counter) counter->fetch_sub(1);
            counter = o.counter;
            o.counter = nullptr;
        }
        return *this;
    }
};

inline std::string stats_line() {
    const NativeStats& s = stats();
    char buf[640];
    std::snprintf(
        buf, sizeof(buf),
        "players=%lld(peak=%lld) sources=%lld(peak=%lld) decoders=%lld(peak=%lld) "
        "renderers=%lld demux_th=%lld decode_th=%lld sinks=%lld "
        "devices=%lld(peak=%lld) surf=%lldMB created{src=%lld dec=%lld dev=%lld}",
        (long long)s.players.load(), (long long)s.players_peak.load(),
        (long long)s.sources.load(), (long long)s.sources_peak.load(),
        (long long)s.decoders.load(), (long long)s.decoders_peak.load(),
        (long long)s.renderers.load(),
        (long long)s.demux_threads.load(), (long long)s.decode_threads.load(),
        (long long)s.sinks.load(),
        (long long)s.devices.load(), (long long)s.devices_peak.load(),
        (long long)(s.surface_bytes.load() / (1024 * 1024)),
        (long long)s.sources_created.load(), (long long)s.decoders_created.load(),
        (long long)s.devices_created.load());
    return buf;
}

} // namespace wdy

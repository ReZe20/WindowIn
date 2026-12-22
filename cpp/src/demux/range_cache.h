// Read-through range cache (C++ port of rust demux/range_cache.rs).
// Demux network reads go through a custom AVIOContext whose read/seek call
// into RangeReader. Low-latency reads serve slices while a block fills.
// Only complete blocks are ever cached.
#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "cache/block_store.h"
#include "ffmpeg/ffmpeg.h"

namespace wdy {

// FFmpeg avio.h: seek callback receives whence==AVSEEK_SIZE to ask for size.
constexpr int WDY_AVSEEK_SIZE = 0x10000;

// Derives a stable cache identity from a Douyin playback URL.
// Recognises /video/tos/<object>?video_id=..&ratio=.. and
// /aweme/v1/play/?video_id=..[&ratio=..]; returns false otherwise.
bool cache_key_from_url(const std::string& url, CacheKey& out);

class RangeReader {
public:
    static void set_high_performance(bool enabled) { high_performance_ = enabled; }
    static bool high_performance() { return high_performance_.load(); }

    struct Stats {
        uint64_t disk_hits = 0;
        uint64_t misses = 0;
        uint64_t disk_bytes = 0;
        uint64_t network_bytes = 0;
    };

    RangeReader(CacheKey key, uint64_t total, AVIOContext* network,
                const FfmpegApi& api, BlockStore* store);

    // FFmpeg seek semantics; logical position only, the network is repositioned
    // lazily when a missing block is actually read.
    int64_t seek(int64_t offset, int whence);
    int read_into(uint8_t* buf, int size);
    const Stats& stats() const { return stats_; }

private:
    bool fill_block(uint64_t block, std::vector<uint8_t>& out);
    int read_network_direct(uint8_t* buf, int want);
    void network_seek_to(uint64_t target);

    CacheKey key_;
    uint64_t total_ = 0;
    BlockStore* store_ = nullptr;
    AVIOContext* network_ = nullptr;
    const FfmpegApi& api_;
    uint64_t pos_ = 0;
    uint64_t network_pos_ = 0;
    bool network_pos_known_ = false;
    Stats stats_;
    // A non-aligned seek can leave a hole before the downloaded data.
    // Only [begin,end) is readable, even when the allocation is reused.
    struct Window {
        uint64_t block = UINT64_MAX;
        size_t begin = 0;
        size_t end = 0;
        std::vector<uint8_t> bytes;
    };
    inline static std::atomic<bool> high_performance_{false};
    uint64_t scratch_epoch_ = 0;
    std::array<Window, 4> windows_{}; // normal mode only allocates the first
    bool streaming_ = false;
};

// Builds the read-through AVIO for `network` (an avio_open2 context still owned
// by the caller). Returns nullptr when caching is unavailable or the URL is not
// recognised, in which case the caller keeps reading the network directly.
// On success the caller owns both objects; release with destroy_range_avio.
AVIOContext* create_range_avio(const std::string& url, AVIOContext* network,
                               const FfmpegApi& api, RangeReader*& out_reader);
void destroy_range_avio(AVIOContext*& ctx, RangeReader*& reader, const FfmpegApi& api);

} // namespace wdy

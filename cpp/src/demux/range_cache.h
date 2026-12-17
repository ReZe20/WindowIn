// Read-through range cache (C++ port of rust demux/range_cache.rs).
// Demux network reads go through a custom AVIOContext whose read/seek call
// into RangeReader: block hits are served from BlockStore on disk, misses pull
// one whole block from the network, publish it, then serve the caller's slice.
// Only complete blocks are ever cached.
#pragma once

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
    // Reusable read scratch: BlockStore::get fills a whole block (<=1MB);
    // a fresh vector per FFmpeg read call churned big allocations per open.
    std::vector<uint8_t> scratch_;
};

// Builds the read-through AVIO for `network` (an avio_open2 context still owned
// by the caller). Returns nullptr when caching is unavailable or the URL is not
// recognised, in which case the caller keeps reading the network directly.
// On success the caller owns both objects; release with destroy_range_avio.
AVIOContext* create_range_avio(const std::string& url, AVIOContext* network,
                               const FfmpegApi& api, RangeReader*& out_reader);
void destroy_range_avio(AVIOContext*& ctx, RangeReader*& reader, const FfmpegApi& api);

} // namespace wdy

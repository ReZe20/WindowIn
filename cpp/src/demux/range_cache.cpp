#include "demux/range_cache.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace wdy {
namespace {

std::string sanitize(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-' || c == '_';
        out.push_back(ok ? c : '_');
    }
    return out;
}

bool query_value(const std::string& url, const char* name, std::string& out) {
    auto q = url.find('?');
    if (q == std::string::npos) return false;
    size_t pos = q + 1;
    const size_t name_len = std::strlen(name);
    while (pos <= url.size()) {
        size_t amp = url.find('&', pos);
        size_t end = (amp == std::string::npos) ? url.size() : amp;
        if (end - pos > name_len && url.compare(pos, name_len, name) == 0 &&
            url[pos + name_len] == '=') {
            out = url.substr(pos + name_len + 1, end - pos - name_len - 1);
            return true;
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return false;
}

int range_read_cb(void* opaque, uint8_t* buf, int size) {
    if (!opaque || !buf || size <= 0) return -1;
    return static_cast<RangeReader*>(opaque)->read_into(buf, size);
}

int64_t range_seek_cb(void* opaque, int64_t offset, int whence) {
    if (!opaque) return -1;
    return static_cast<RangeReader*>(opaque)->seek(offset, whence);
}

} // namespace

bool cache_key_from_url(const std::string& url, CacheKey& out) {
    if (auto at = url.find("/video/tos/"); at != std::string::npos) {
        std::string rest = url.substr(at);
        auto q = rest.find('?');
        if (q != std::string::npos) rest.resize(q);
        std::string object_id = sanitize(rest);
        if (object_id.empty()) return false;
        std::string video_id, quality;
        if (!query_value(url, "video_id", video_id)) video_id = object_id;
        else video_id = sanitize(video_id);
        if (query_value(url, "ratio", quality)) quality = sanitize(quality);
        else quality = "url";
        out = CacheKey{std::move(video_id), std::move(quality), std::move(object_id)};
        return true;
    }
    if (url.find("/aweme/v1/play/") != std::string::npos) {
        std::string video_id;
        if (!query_value(url, "video_id", video_id)) return false;
        video_id = sanitize(video_id);
        // The main play URL normally carries no ratio: video_id alone already
        // identifies the stream, ratio only shows up for derived shadows.
        std::string ratio;
        if (query_value(url, "ratio", ratio)) {
            ratio = sanitize(ratio);
            out = CacheKey{video_id, ratio, "play_" + video_id + "_" + ratio};
        } else {
            out = CacheKey{video_id, "url", "play_" + video_id};
        }
        return true;
    }
    return false;
}

RangeReader::RangeReader(CacheKey key, uint64_t total, AVIOContext* network,
                         const FfmpegApi& api, BlockStore* store)
    : key_(std::move(key)), total_(total), store_(store), network_(network), api_(api) {}

int64_t RangeReader::seek(int64_t offset, int whence) {
    if ((whence & WDY_AVSEEK_SIZE) != 0) return (int64_t)total_;
    int64_t base = 0;
    switch (whence & 0xff) {
        case 0: base = 0; break;                 // SEEK_SET
        case 1: base = (int64_t)pos_; break;     // SEEK_CUR
        case 2: base = (int64_t)total_; break;   // SEEK_END
        default: return -1;
    }
    int64_t target = base + offset;
    if (target < 0) return -1;
    pos_ = (uint64_t)target;
    return target;
}

void RangeReader::network_seek_to(uint64_t target) {
    if (network_pos_known_ && network_pos_ == target) return;
    int64_t r = api_.avio_seek(network_, (int64_t)target, 0);
    if (r < 0) {
        network_pos_known_ = false;
        return;
    }
    network_pos_ = (uint64_t)r;
    network_pos_known_ = true;
}

bool RangeReader::fill_block(uint64_t block, std::vector<uint8_t>& out) {
    bool valid = false;
    uint64_t len = expected_block_len(total_, block, &valid);
    if (!valid || len == 0) return false;
    uint64_t start = block * BLOCK_SIZE;
    network_seek_to(start);
    if (!network_pos_known_) return false;
    out.resize((size_t)len);
    size_t got = 0;
    while (got < out.size()) {
        int n = api_.avio_read(network_, out.data() + got, (int)(out.size() - got));
        if (n <= 0) return false;  // short read: never publish a partial block
        got += (size_t)n;
        network_pos_ += (uint64_t)n;
    }
    return true;
}

int RangeReader::read_network_direct(uint8_t* buf, int want) {
    network_seek_to(pos_);
    if (!network_pos_known_) return -1;
    int n = api_.avio_read(network_, buf, want);
    if (n > 0) {
        network_pos_ += (uint64_t)n;
        pos_ += (uint64_t)n;
        stats_.network_bytes += (uint64_t)n;
    }
    return n;
}

int RangeReader::read_into(uint8_t* buf, int size) {
    if (!buf || size <= 0 || pos_ >= total_) return 0;
    uint64_t block = pos_ / BLOCK_SIZE;
    size_t offset = (size_t)(pos_ % BLOCK_SIZE);
    bool valid = false;
    uint64_t block_len = expected_block_len(total_, block, &valid);
    if (!valid) return 0;
    size_t want = std::min((size_t)size, (size_t)(block_len - offset));
    if (want == 0) return 0;

    std::vector<uint8_t>& bytes = scratch_;
    if (store_ && store_->get(key_, block, bytes) && bytes.size() >= offset + want) {
        std::memcpy(buf, bytes.data() + offset, want);
        pos_ += want;
        stats_.disk_hits++;
        stats_.disk_bytes += want;
        return (int)want;
    }

    stats_.misses++;
    if (fill_block(block, bytes)) {
        // A failed put only means the next read misses again; the data in hand
        // is still good, so always hand it to FFmpeg.
        if (store_) store_->put(key_, total_, block, bytes.data(), bytes.size(), EntryHint{2, false});
        std::memcpy(buf, bytes.data() + offset, want);
        pos_ += want;
        stats_.network_bytes += bytes.size();
        return (int)want;
    }
    return read_network_direct(buf, (int)want);
}

AVIOContext* create_range_avio(const std::string& url, AVIOContext* network,
                               const FfmpegApi& api, RangeReader*& out_reader) {
    out_reader = nullptr;
    if (std::getenv("WDY_DIAG_NO_RANGE")) return nullptr;
    BlockStore* store = BlockStore::shared();
    if (!store) return nullptr;
    CacheKey key;
    if (!cache_key_from_url(url, key)) return nullptr;
    int64_t size = api.avio_size(network);
    if (size <= 0) return nullptr;

    auto* reader = new RangeReader(std::move(key), (uint64_t)size, network, api, store);
    constexpr int kBufSize = 32 * 1024;
    auto* buffer = static_cast<uint8_t*>(api.av_malloc(kBufSize));
    if (!buffer) {
        delete reader;
        return nullptr;
    }
    AVIOContext* ctx = api.avio_alloc_context(buffer, kBufSize, 0, reader,
                                              &range_read_cb, nullptr, &range_seek_cb);
    if (!ctx) {
        api.av_free(buffer);
        delete reader;
        return nullptr;
    }
    std::fprintf(stderr, "range-cache: enabled total=%lld url=%.120s\n",
                 (long long)size, url.c_str());
    out_reader = reader;
    return ctx;
}

void destroy_range_avio(AVIOContext*& ctx, RangeReader*& reader, const FfmpegApi& api) {
    if (ctx) {
        // avio_context_free only frees the AVIOContext struct. The internal
        // buffer is caller-owned, and FFmpeg's probe path reallocs it larger
        // (up to ~1MB) while opening; read the CURRENT pointer from the
        // context and free that (the pre-realloc pointer is already gone).
        uint8_t** buffer_slot = avio_buffer_slot(ctx);
        if (buffer_slot && *buffer_slot) {
            api.av_free(*buffer_slot);
            *buffer_slot = nullptr;
        }
        api.avio_context_free(&ctx);
        ctx = nullptr;
    }
    delete reader;
    reader = nullptr;
}

} // namespace wdy

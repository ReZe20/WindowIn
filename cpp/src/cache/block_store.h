// Range block store (C++ port of rust cache/block_store.rs, core subset).
// 1 MiB blocks under %LOCALAPPDATA%\WinDouYin\video-cache-native.
// Index is a simple line format (C++ build; not byte-compatible with the
// Rust serde_json index -- a Rust<->C++ switch just rebuilds the index).
#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace wdy {

constexpr uint64_t BLOCK_SIZE = 1024 * 1024;
constexpr uint64_t DEFAULT_BUDGET_BYTES = 256ull * 1024 * 1024;
constexpr uint64_t DEFAULT_PER_VIDEO_BYTES = 64ull * 1024 * 1024;

struct CacheKey {
    std::string video_id, quality_key, object_id;
    std::string hash() const;          // FNV-1a 64 over "id\x1fquality\x1fobject"
    bool operator==(const CacheKey& o) const {
        return video_id == o.video_id && quality_key == o.quality_key && object_id == o.object_id;
    }
};

struct EntryHint { uint8_t priority = 0; bool pinned = false; };

class BlockStore {
public:
    // Opens/creates the store; throws on filesystem errors.
    static std::unique_ptr<BlockStore> open(const std::filesystem::path& root,
                                            uint64_t budget = DEFAULT_BUDGET_BYTES,
                                            uint64_t per_video_cap = DEFAULT_PER_VIDEO_BYTES);

    // Writes one block. Returns false on invalid length / IO error.
    bool put(const CacheKey& key, uint64_t total_len, uint64_t block,
             const uint8_t* data, size_t len, EntryHint hint, uint64_t epoch = UINT64_MAX);
    bool has(const CacheKey& key, uint64_t block) const;
    // Reads one cached block into `out` (verifies the stored length).
    bool get(const CacheKey& key, uint64_t block, std::vector<uint8_t>& out);
    uint64_t used_bytes() const;

    // Process-wide shared store (C ABI cache_put/cache_has share one instance).
    static BlockStore* shared();
    static bool enabled() { return enabled_.load(); }
    static void set_enabled(bool enabled);
    void clear();
    uint64_t epoch() const { return epoch_.load(); }

private:
    struct Entry {
        CacheKey key;
        uint64_t total_len = 0;
        uint64_t last_used = 0;
        uint8_t priority = 0;
        bool pinned = false;
        std::unordered_map<uint64_t, uint64_t> blocks; // block -> size
    };
    BlockStore() = default;
    void load_index();
    void reconcile();
    void clean_orphans();
    void enforce_budget();
    uint64_t used_bytes_locked() const;
    void save_index();
    std::filesystem::path object_dir(const std::string& hash) const;
    std::filesystem::path block_path(const std::string& hash, uint64_t block) const;

    std::filesystem::path root_;
    uint64_t budget_ = DEFAULT_BUDGET_BYTES;
    uint64_t per_video_cap_ = DEFAULT_PER_VIDEO_BYTES;
    uint64_t clock_ = 0;
    // Rust's SharedBlockStore is Arc<Mutex<BlockStore>>; keep the same
    // serialisation here because the demux range-reader and the C# prefetcher
    // (capi cache_put/cache_has) touch the same process-wide instance.
    inline static std::atomic<bool> enabled_{true};
    std::atomic<uint64_t> epoch_{0};
    mutable std::mutex mu_;
    std::unordered_map<std::string, Entry> entries_;
};

// Expected byte length of `block` for an object of `total_len` bytes.
uint64_t expected_block_len(uint64_t total_len, uint64_t block, bool* valid);

} // namespace wdy

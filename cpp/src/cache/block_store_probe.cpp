// L5b probe: BlockStore put/has/used_bytes/eviction/pinned/persistence.
#include "cache/block_store.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;
static int fails = 0;
#define EXPECT(c,m) do{ if(!(c)){ printf("  FAIL: %s\n",m); ++fails;} }while(0)

int main() {
    try {
        fs::path root = fs::temp_directory_path() / "wdy_blockstore_probe";
        fs::remove_all(root);
        // Tiny store: budget 3 blocks, per-video cap 2 blocks.
        auto store = wdy::BlockStore::open(root, 3 * wdy::BLOCK_SIZE, 2 * wdy::BLOCK_SIZE);
        wdy::CacheKey key{"vid1", "1080p", "obj1"};
        std::vector<uint8_t> one(wdy::BLOCK_SIZE, 0xAB);
        std::vector<uint8_t> tail(1000, 0xCD);

        EXPECT(!store->has(key, 0), "empty store has nothing");
        EXPECT(store->put(key, wdy::BLOCK_SIZE + 1000, 0, one.data(), one.size(), {5, false}), "put block 0");
        EXPECT(store->put(key, wdy::BLOCK_SIZE + 1000, 1, tail.data(), tail.size(), {5, false}), "put tail block");
        EXPECT(store->has(key, 0) && store->has(key, 1), "has both blocks");
        EXPECT(store->used_bytes() == wdy::BLOCK_SIZE + 1000, "used_bytes matches");
        printf("used=%llu\n", (unsigned long long)store->used_bytes());

        // Wrong length rejected.
        EXPECT(!store->put(key, wdy::BLOCK_SIZE + 1000, 2, one.data(), one.size(), {5, false}), "bad block index rejected");
        EXPECT(!store->put(key, wdy::BLOCK_SIZE + 1000, 0, one.data(), 5, {5, false}), "bad length rejected");

        // Per-video cap (2 blocks): third block evicts oldest of THIS object.
        wdy::CacheKey key2{"vid2", "720p", "obj2"};
        std::vector<uint8_t> blk(wdy::BLOCK_SIZE, 0xEE);
        EXPECT(store->put(key2, 2 * wdy::BLOCK_SIZE, 0, blk.data(), blk.size(), {5, false}), "put 2-block object blk0");
        EXPECT(store->put(key2, 2 * wdy::BLOCK_SIZE, 1, blk.data(), blk.size(), {5, false}), "put 2-block object blk1");
        EXPECT(store->used_bytes() <= 3 * wdy::BLOCK_SIZE, "budget respected");

        // Persistence: reopen sees the index and blocks.
        auto before = store->used_bytes();
        store.reset();
        auto reopened = wdy::BlockStore::open(root, 3 * wdy::BLOCK_SIZE, 2 * wdy::BLOCK_SIZE);
        EXPECT(reopened->used_bytes() == before, "used_bytes survives reopen");
        printf("reopened used=%llu\n", (unsigned long long)reopened->used_bytes());

        // At equal priority a real playback hit protects the older object.
        reopened->clear();
        auto put_one = [&](const wdy::CacheKey& k) {
            return reopened->put(k, one.size(), 0, one.data(), one.size(), {2, false});
        };
        wdy::CacheKey third{"vid3", "q", "o"}, fourth{"vid4", "q", "o"};
        EXPECT(put_one(key) && put_one(key2) && put_one(third), "fill budget");
        std::vector<uint8_t> bytes;
        EXPECT(reopened->get(key, 0, bytes), "play older object");
        EXPECT(put_one(fourth) && reopened->has(key, 0) && !reopened->has(key2, 0), "evict least recently read");
        reopened->clear();
        for (uint64_t block : { 8, 9, 1, 2 })
            EXPECT(reopened->put(key, 10 * one.size(), block, one.data(), one.size(), {}), "seek across long video");
        EXPECT(reopened->has(key, 1) && reopened->has(key, 2), "keep nearby blocks after rewind");
        EXPECT(reopened->used_bytes() == 2 * one.size(), "per-video budget");
        reopened.reset();
        auto orphan = root / "range" / key.hash();
        fs::remove(root / "range-index.txt");
        std::ofstream(orphan / "3.part") << "incomplete";
        fs::create_directories(root / "range" / "unrelated");
        reopened = wdy::BlockStore::open(root);
        EXPECT(!fs::exists(orphan) && reopened->used_bytes() == 0, "recover unindexed blocks");
        EXPECT(fs::exists(root / "range" / "unrelated"), "leave unrelated directories alone");

        // pinned survives budget eviction.
        fs::remove_all(root);
        auto pinned_store = wdy::BlockStore::open(root, 1 * wdy::BLOCK_SIZE, 1 * wdy::BLOCK_SIZE);
        wdy::CacheKey pin{"pin", "q", "o"};
        EXPECT(pinned_store->put(pin, wdy::BLOCK_SIZE, 0, one.data(), one.size(), {9, true}), "put pinned");
        wdy::CacheKey other{"other", "q", "o"};
        // Adding another block over budget must not evict the pinned entry only.
        pinned_store->put(other, wdy::BLOCK_SIZE, 0, one.data(), one.size(), {0, false});
        EXPECT(pinned_store->has(pin, 0), "pinned block survives eviction");
        printf("pinned survives, used=%llu\n", (unsigned long long)pinned_store->used_bytes());

        fs::remove_all(root);
    } catch (const std::exception& e) {
        printf("EXCEPTION: %s\n", e.what()); ++fails;
    }
    printf("L5b BLOCKSTORE PROBE: %s (%d failures)\n", fails==0?"PASS":"FAIL", fails);
    return fails==0?0:1;
}

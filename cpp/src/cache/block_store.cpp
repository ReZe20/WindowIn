// Block store implementation. Keep comments ASCII.
#include "cache/block_store.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace wdy {
namespace {
constexpr const char* INDEX_NAME = "range-index.txt";
constexpr const char* RANGE_DIR = "range";
constexpr uint32_t INDEX_VERSION = 1;

uint64_t fnv1a(const std::string& text) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (unsigned char b : text) { h ^= b; h *= 0x100000001b3ull; }
    return h;
}
std::string hex16(uint64_t v) {
    char buf[17]; std::snprintf(buf, sizeof(buf), "%016llx", (unsigned long long)v);
    return buf;
}
} // namespace

uint64_t expected_block_len(uint64_t total_len, uint64_t block, bool* valid) {
    if (total_len == 0) { if (valid) *valid = false; return 0; }
    uint64_t count = (total_len - 1) / BLOCK_SIZE + 1;
    if (block >= count) { if (valid) *valid = false; return 0; }
    uint64_t start = block * BLOCK_SIZE;
    uint64_t remain = total_len - start;
    if (valid) *valid = true;
    return remain < BLOCK_SIZE ? remain : BLOCK_SIZE;
}

std::string CacheKey::hash() const {
    std::string text = video_id;
    text.push_back('\x1f');
    text += quality_key;
    text.push_back('\x1f');
    text += object_id;
    return hex16(fnv1a(text));
}

std::unique_ptr<BlockStore> BlockStore::open(const fs::path& root, uint64_t budget, uint64_t per_video_cap) {
    auto store = std::unique_ptr<BlockStore>(new BlockStore());
    store->root_ = root;
    store->budget_ = budget;
    store->per_video_cap_ = per_video_cap;
    fs::create_directories(root / RANGE_DIR);
    store->load_index();
    store->reconcile();
    store->clean_pending();
    store->enforce_budget();
    store->save_index();
    return store;
}

fs::path BlockStore::object_dir(const std::string& hash) const { return root_ / RANGE_DIR / hash; }
fs::path BlockStore::block_path(const std::string& hash, uint64_t block) const {
    char name[16]; std::snprintf(name, sizeof(name), "%06llu.bin", (unsigned long long)block);
    return object_dir(hash) / name;
}

void BlockStore::load_index() {
    std::ifstream in(root_ / INDEX_NAME, std::ios::binary);
    if (!in) return;
    std::string header;
    if (!std::getline(in, header)) return;
    if (header != "v" + std::to_string(INDEX_VERSION)) return; // unknown -> rebuild
    std::string line;
    while (std::getline(in, line)) {
        // hash \t video \t quality \t object \t total \t last_used \t priority \t pinned
        std::vector<std::string> f;
        std::string cur;
        std::istringstream ss(line);
        while (std::getline(ss, cur, '\t')) f.push_back(cur);
        if (f.size() != 8) continue;
        Entry e;
        e.key.video_id = f[1]; e.key.quality_key = f[2]; e.key.object_id = f[3];
        e.total_len = std::strtoull(f[4].c_str(), nullptr, 10);
        e.last_used = std::strtoull(f[5].c_str(), nullptr, 10);
        e.priority = (uint8_t)std::strtoul(f[6].c_str(), nullptr, 10);
        e.pinned = f[7] == "1";
        clock_ = std::max(clock_, e.last_used);
        entries_[f[0]] = std::move(e);
    }
}

void BlockStore::reconcile() {
    std::unordered_map<std::string, Entry> kept;
    for (auto& [hash, entry] : entries_) {
        fs::path dir = object_dir(hash);
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) continue;
        std::unordered_map<uint64_t, uint64_t> blocks;
        for (auto& item : fs::directory_iterator(dir, ec)) {
            if (ec) break;
            if (!item.is_regular_file()) continue;
            std::string name = item.path().filename().string();
            if (name.size() < 4 || name.substr(name.size() - 4) != ".bin") continue;
            uint64_t idx = std::strtoull(name.substr(0, name.size() - 4).c_str(), nullptr, 10);
            bool valid = false;
            uint64_t want = expected_block_len(entry.total_len, idx, &valid);
            uint64_t size = (uint64_t)item.file_size(ec);
            if (valid && !ec && size == want) blocks[idx] = size;
            else fs::remove(item.path(), ec);
        }
        if (blocks.empty()) { fs::remove_all(dir, ec); continue; }
        entry.blocks = std::move(blocks);
        kept[hash] = std::move(entry);
    }
    entries_ = std::move(kept);
}

void BlockStore::clean_pending() {
    std::error_code ec;
    for (auto& item : fs::recursive_directory_iterator(root_ / RANGE_DIR, ec)) {
        if (ec) break;
        if (item.is_regular_file() && item.path().extension() == ".part") fs::remove(item.path(), ec);
    }
}

void BlockStore::enforce_budget() {
    uint64_t total = used_bytes_locked();
    if (total <= budget_) return;
    struct Victim { std::string hash; uint8_t prio; uint64_t last; uint64_t bytes; bool pinned; };
    std::vector<Victim> victims;
    for (auto& [hash, e] : entries_) {
        uint64_t bytes = 0; for (auto& [_, sz] : e.blocks) bytes += sz;
        victims.push_back({hash, e.priority, e.last_used, bytes, e.pinned});
    }
    std::sort(victims.begin(), victims.end(), [](const Victim& a, const Victim& b) {
        if (a.prio != b.prio) return a.prio < b.prio;
        return a.last < b.last;
    });
    std::error_code ec;
    for (auto& v : victims) {
        if (total <= budget_) break;
        if (v.pinned) continue;
        fs::remove_all(object_dir(v.hash), ec);
        entries_.erase(v.hash);
        total = total > v.bytes ? total - v.bytes : 0;
    }
}

void BlockStore::save_index() {
    fs::path temp = root_ / (std::string(INDEX_NAME) + ".tmp");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return;
        out << "v" << INDEX_VERSION << "\n";
        for (auto& [hash, e] : entries_) {
            out << hash << '\t' << e.key.video_id << '\t' << e.key.quality_key << '\t'
                << e.key.object_id << '\t' << e.total_len << '\t' << e.last_used << '\t'
                << (unsigned)e.priority << '\t' << (e.pinned ? '1' : '0') << '\n';
        }
    }
    std::error_code ec;
    fs::rename(temp, root_ / INDEX_NAME, ec);
    if (ec) { fs::remove(root_ / INDEX_NAME, ec); fs::rename(temp, root_ / INDEX_NAME, ec); }
}

uint64_t BlockStore::used_bytes() const {
    std::lock_guard<std::mutex> lk(mu_);
    return used_bytes_locked();
}

uint64_t BlockStore::used_bytes_locked() const {
    uint64_t total = 0;
    for (auto& [_, e] : entries_) for (auto& [__, sz] : e.blocks) total += sz;
    return total;
}

bool BlockStore::has(const CacheKey& key, uint64_t block) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(key.hash());
    return it != entries_.end() && it->second.key == key && it->second.blocks.count(block) > 0;
}

bool BlockStore::get(const CacheKey& key, uint64_t block, std::vector<uint8_t>& out) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(key.hash());
    if (it == entries_.end() || !(it->second.key == key)) return false;
    auto bit = it->second.blocks.find(block);
    if (bit == it->second.blocks.end()) return false;
    std::ifstream in(block_path(key.hash(), block), std::ios::binary);
    if (!in) return false;
    out.resize((size_t)bit->second);
    in.read(reinterpret_cast<char*>(out.data()), (std::streamsize)bit->second);
    if (in.gcount() != (std::streamsize)bit->second) { out.clear(); return false; }
    return true;
}

bool BlockStore::put(const CacheKey& key, uint64_t total_len, uint64_t block,
                     const uint8_t* data, size_t len, EntryHint hint) {
    std::lock_guard<std::mutex> lk(mu_);
    bool valid = false;
    uint64_t want = expected_block_len(total_len, block, &valid);
    if (!valid || len != want) return false;
    std::string hash = key.hash();
    std::error_code ec;

    // Identity or total length changed: invalidate the whole object dir.
    auto existing = entries_.find(hash);
    if (existing != entries_.end() &&
        (existing->second.total_len != total_len || !(existing->second.key == key))) {
        fs::remove_all(object_dir(hash), ec);
        entries_.erase(existing);
    }

    clock_++;
    Entry& entry = entries_[hash];
    entry.key = key; entry.total_len = total_len; entry.last_used = clock_;
    entry.priority = hint.priority; entry.pinned = hint.pinned;

    // Per-video cap: evict this object's oldest blocks first.
    if (!entry.pinned) {
        uint64_t bytes = 0; for (auto& [_, sz] : entry.blocks) bytes += sz;
        if (bytes + want > per_video_cap_) {
            std::vector<uint64_t> order;
            for (auto& [idx, _] : entry.blocks) order.push_back(idx);
            std::sort(order.begin(), order.end());
            for (uint64_t old : order) {
                if (bytes + want <= per_video_cap_) break;
                fs::remove(block_path(hash, old), ec);
                bytes -= entry.blocks[old];
                entry.blocks.erase(old);
            }
        }
    }

    fs::path dir = object_dir(hash);
    fs::create_directories(dir, ec);
    fs::path temp = dir / (std::to_string(block) + ".part");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(data), (std::streamsize)len);
        if (!out.good()) return false;
        out.flush();
    }
    fs::rename(temp, block_path(hash, block), ec);
    if (ec) { fs::remove(temp, ec); return false; }
    entry.blocks[block] = want;
    enforce_budget();
    save_index();
    return true;
}

BlockStore* BlockStore::shared() {
    static std::once_flag once;
    static BlockStore* store = nullptr;
    std::call_once(once, [] {
        const char* local = std::getenv("LOCALAPPDATA");
        if (!local) return;
        // Keep the C++ store in its own subtree. The Rust worker
        // (blackbar_max_probe.exe) uses video-cache-native/range/<hash>/ with
        // the SAME fnv1a hash and "NNNNNN.bin" naming but a different index
        // format; sharing the tree let each side evict/overwrite blocks the
        // other side still pointed at, which corrupted scan reads
        // (AVERROR_INVALIDDATA / "Invalid NAL unit size").
        fs::path root = fs::path(local) / "WinDouYin" / "video-cache-native" / "cpp";
        try { store = open(root).release(); } catch (...) { store = nullptr; }
    });
    return store;
}

} // namespace wdy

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
    store->clean_orphans();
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
        if (e.key.hash() != f[0]) continue;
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
            if (valid && !ec && size == want && item.path() == block_path(hash, idx)) blocks[idx] = size;
            else fs::remove(item.path(), ec);
        }
        if (blocks.empty()) { fs::remove_all(dir, ec); continue; }
        entry.blocks = std::move(blocks);
        kept[hash] = std::move(entry);
    }
    entries_ = std::move(kept);
}

void BlockStore::clean_orphans() {
    // A crash between publishing a block and replacing the index can leave
    // whole objects outside the budget. Only collect our own cache files.
    std::error_code ec;
    for (auto& dir : fs::directory_iterator(root_ / RANGE_DIR, ec)) {
        if (dir.is_symlink(ec) || !dir.is_directory(ec)) continue;
        auto hash = dir.path().filename().string();
        if (hash.size() != 16 || hash.find_first_not_of("0123456789abcdef") != std::string::npos) continue;
        bool orphan = !entries_.contains(hash);
        for (auto& item : fs::directory_iterator(dir.path(), ec)) {
            auto ext = item.path().extension();
            if (item.is_regular_file(ec) && (ext == ".part" || (orphan && ext == ".bin")))
                fs::remove(item.path(), ec);
        }
        if (orphan) fs::remove(dir.path(), ec);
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
        if (ec) continue;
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
    if (!enabled()) return false;
    auto it = entries_.find(key.hash());
    return it != entries_.end() && it->second.key == key && it->second.blocks.count(block) > 0;
}

bool BlockStore::get(const CacheKey& key, uint64_t block, std::vector<uint8_t>& out) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!enabled()) return false;
    auto it = entries_.find(key.hash());
    if (it == entries_.end() || !(it->second.key == key)) return false;
    auto bit = it->second.blocks.find(block);
    if (bit == it->second.blocks.end()) return false;
    std::ifstream in(block_path(key.hash(), block), std::ios::binary);
    if (!in) return false;
    out.resize((size_t)bit->second);
    in.read(reinterpret_cast<char*>(out.data()), (std::streamsize)bit->second);
    if (in.gcount() != (std::streamsize)bit->second) { out.clear(); return false; }
    it->second.last_used = ++clock_;
    return true;
}

bool BlockStore::put(const CacheKey& key, uint64_t total_len, uint64_t block,
                     const uint8_t* data, size_t len, EntryHint hint, uint64_t epoch) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!enabled() || (epoch != UINT64_MAX && epoch != epoch_)) return false;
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
        if (ec) return false;
        entries_.erase(existing);
    }

    // Prefetch and foreground reads can finish the same immutable range together.
    Entry& entry = entries_[hash];
    if (entry.blocks.contains(block)) {
        if (fs::file_size(block_path(hash, block), ec) == want && !ec) return true;
        entry.blocks.erase(block);
    }
    clock_++;
    entry.key = key; entry.total_len = total_len; entry.last_used = clock_;
    entry.priority = hint.priority; entry.pinned = hint.pinned;

    // Keep the neighbourhood of the new block, including on backwards seeks.
    if (!entry.pinned) {
        uint64_t bytes = 0; for (auto& [_, sz] : entry.blocks) bytes += sz;
        if (bytes + want > per_video_cap_) {
            std::vector<uint64_t> order;
            for (auto& [idx, _] : entry.blocks) order.push_back(idx);
            auto distance = [block](uint64_t i) { return i > block ? i - block : block - i; };
            std::sort(order.begin(), order.end(), [&](uint64_t a, uint64_t b) {
                return distance(a) > distance(b);
            });
            for (uint64_t old : order) {
                if (bytes + want <= per_video_cap_) break;
                fs::remove(block_path(hash, old), ec);
                if (ec) continue;
                bytes -= entry.blocks[old];
                entry.blocks.erase(old);
            }
            if (bytes + want > per_video_cap_) return false;
        }
    }

    fs::path dir = object_dir(hash);
    fs::create_directories(dir, ec);
    fs::path temp = dir / (std::to_string(block) + ".part");
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out.write(reinterpret_cast<const char*>(data), (std::streamsize)len);
        out.close();
        if (!out.good()) { fs::remove(temp, ec); return false; }
    }
    fs::rename(temp, block_path(hash, block), ec);
    if (ec) { fs::remove(temp, ec); return false; }
    entry.blocks[block] = want;
    enforce_budget();
    save_index();
    return true;
}

namespace {
std::mutex shared_gate;
std::unique_ptr<BlockStore> shared_store;
}

void BlockStore::set_enabled(bool value) {
    std::lock_guard<std::mutex> guard(shared_gate);
    if (shared_store) {
        std::lock_guard<std::mutex> lock(shared_store->mu_);
        if (enabled_.exchange(value) != value) ++shared_store->epoch_;
    } else {
        enabled_ = value;
    }
}

void BlockStore::clear() {
    std::lock_guard<std::mutex> lock(mu_);
    ++epoch_;
    fs::remove_all(root_ / RANGE_DIR);
    entries_.clear();
    fs::remove(root_ / INDEX_NAME);
    fs::remove(root_ / "range-index.txt.tmp");
}

BlockStore* BlockStore::shared() {
    std::lock_guard<std::mutex> guard(shared_gate);
    if (!shared_store) {
        const wchar_t* local = _wgetenv(L"LOCALAPPDATA");
        if (!local || !*local) return nullptr;
        // Keep the C++ store in its own subtree. The Rust worker
        // (blackbar_max_probe.exe) uses video-cache-native/range/<hash>/ with
        // the SAME fnv1a hash and "NNNNNN.bin" naming but a different index
        // format; sharing the tree let each side evict/overwrite blocks the
        // other side still pointed at, which corrupted scan reads
        // (AVERROR_INVALIDDATA / "Invalid NAL unit size").
        fs::path root = fs::path(local) / "WinDouYin" / "video-cache-native" / "cpp";
        try { shared_store = open(root); } catch (...) { return nullptr; }
    }
    return shared_store.get();
}

} // namespace wdy

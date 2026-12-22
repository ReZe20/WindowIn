// L2c probe: range read-through cache.
//  1. cache_key_from_url parsing (video/tos, aweme play with/without ratio, unknown)
//  2. end-to-end against an in-probe HTTP server: first open pulls blocks from
//     the network and publishes them into BlockStore; a second open of the same
//     URL is served from disk (server sees far fewer body bytes).
// Usage: range_cache_probe [video-file]
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>

#include "cache/block_store.h"
#include "demux/demux.h"
#include "demux/range_cache.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

static std::vector<uint8_t> g_file;
static std::atomic<int> g_requests{0};
static std::atomic<long long> g_body_bytes{0};
static SOCKET g_listen = INVALID_SOCKET;

static void serve_client(SOCKET c) {
    std::string req;
    char buf[2048];
    while (req.find("\r\n\r\n") == std::string::npos) {
        int n = recv(c, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, (size_t)n);
    }
    if (req.empty()) { closesocket(c); return; }
    ++g_requests;

    long long total = (long long)g_file.size();
    long long start = 0, end = total - 1;
    bool has_range = false;
    if (auto r = req.find("Range: bytes="); r != std::string::npos) {
        has_range = true;
        long long s = 0, e = -1;
        int got = sscanf(req.c_str() + r + 13, "%lld-%lld", &s, &e);
        if (got >= 1) start = s;
        if (got >= 2 && e >= 0) end = e;
    }
    if (start < 0) start = 0;
    if (end >= total) end = total - 1;
    if (end < start) end = start;
    long long len = end - start + 1;

    char hdr[512];
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %s\r\n"
        "Content-Type: video/mp4\r\n"
        "Accept-Ranges: bytes\r\n"
        "Content-Range: bytes %lld-%lld/%lld\r\n"
        "Content-Length: %lld\r\n"
        "Connection: close\r\n\r\n",
        has_range ? "206 Partial Content" : "200 OK",
        start, end, total, len);
    send(c, hdr, hlen, 0);
    long long off = 0;
    while (off < len) {
        int chunk = (int)((len - off) > 65536 ? 65536 : (len - off));
        int sent = send(c, (const char*)g_file.data() + start + off, chunk, 0);
        if (sent <= 0) break;
        off += sent;
        g_body_bytes += sent;
    }
    closesocket(c);
}

static void server_loop() {
    // FFmpeg opens the next Range before closing the previous connection.
    std::vector<std::thread> clients;
    for (;;) {
        SOCKET c = accept(g_listen, nullptr, nullptr);
        if (c == INVALID_SOCKET) break;
        clients.emplace_back(serve_client, c);
    }
    for (auto& client : clients) client.join();
}

static int read_packets(wdy::Demuxer& d, int max_packets) {
    auto* pkt = d.api().av_packet_alloc();
    int n = 0;
    for (int i = 0; i < max_packets; ++i) {
        auto r = d.read_packet(pkt);
        if (r == wdy::PacketRead::Eof) break;
        if (r == wdy::PacketRead::Packet) ++n;
        d.api().av_packet_unref(pkt);
    }
    d.api().av_packet_free(&pkt);
    return n;
}

int main(int argc, char** argv) {
    int fails = 0;
#define EXPECT(c, m) do { if (!(c)) { std::printf("  FAIL: %s\n", m); ++fails; } } while (0)

    // --- 1. URL -> CacheKey parsing ---
    wdy::CacheKey k;
    EXPECT(wdy::cache_key_from_url("https://v.douyin.com/video/tos/cn/obj123/?video_id=vt1&ratio=1080p", k) &&
           k.video_id == "vt1" && k.quality_key == "1080p", "video/tos key with ratio");
    EXPECT(wdy::cache_key_from_url("https://www.douyin.com/aweme/v1/play/?video_id=v0300abc", k) &&
           k.video_id == "v0300abc" && k.quality_key == "url" && k.object_id == "play_v0300abc",
           "aweme play key without ratio");
    EXPECT(wdy::cache_key_from_url("https://www.douyin.com/aweme/v1/play/?video_id=v0300abc&ratio=540p", k) &&
           k.video_id == "v0300abc" && k.quality_key == "540p" && k.object_id == "play_v0300abc_540p",
           "aweme play key with ratio");
    EXPECT(!wdy::cache_key_from_url("https://example.com/foo.mp4", k), "unknown URL rejected");

    // --- 2. e2e read-through ---
    if (argc < 2) { std::puts("usage: range_cache_probe <clip>"); return 2; }
    std::string path = argv[1];
    {
        std::ifstream in(path, std::ios::binary);
        if (!in) { std::printf("cannot open %s\n", path.c_str()); return 2; }
        g_file.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    EXPECT(g_file.size() > 10000, "test clip loaded");
    // Keep the probe's shared store out of the signed-in user's cache.
    auto sandbox = std::filesystem::temp_directory_path() /
        ("wdy-range-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(GetTickCount64()));
    if (!std::filesystem::create_directory(sandbox) || _wputenv_s(L"LOCALAPPDATA", sandbox.c_str()) != 0)
        return 2;
    EXPECT(wdy::BlockStore::shared() != nullptr, "shared BlockStore available");

    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    g_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    EXPECT(g_listen != INVALID_SOCKET, "server socket");
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    EXPECT(bind(g_listen, (sockaddr*)&addr, sizeof(addr)) == 0, "bind loopback");
    EXPECT(listen(g_listen, 8) == 0, "listen");
    int alen = sizeof(addr);
    getsockname(g_listen, (sockaddr*)&addr, &alen);
    int port = ntohs(addr.sin_port);

    std::thread server(server_loop);

    // Unique video_id per run so the test never collides with real cache entries.
    long long tick = std::chrono::steady_clock::now().time_since_epoch().count();
    char vid[96];
    snprintf(vid, sizeof(vid), "rcprobe_%lld", tick);
    std::string url = "http://127.0.0.1:" + std::to_string(port) +
                      "/aweme/v1/play/?video_id=" + vid;
    wdy::CacheKey probe_key{vid, "url", std::string("play_") + vid};

    // At capacity, publishing the same block twice must not evict a neighbour.
    if (g_file.size() >= 2 * wdy::BLOCK_SIZE) {
        auto root = sandbox / vid;
        auto store = wdy::BlockStore::open(root, wdy::DEFAULT_BUDGET_BYTES, 2 * wdy::BLOCK_SIZE);
        for (uint64_t block : {0, 1, 1}) {
            EXPECT(store->put(probe_key, g_file.size(), block, g_file.data() + block * wdy::BLOCK_SIZE,
                              wdy::BLOCK_SIZE, {}), "publish range");
        }
        EXPECT(store->has(probe_key, 0) && store->has(probe_key, 1), "no duplicate eviction");
        auto epoch = store->epoch();
        wdy::BlockStore::set_enabled(false);
        EXPECT(!store->has(probe_key, 0) && !store->put(probe_key, g_file.size(), 0, g_file.data(),
               wdy::BLOCK_SIZE, {}), "disabled store bypasses reads and writes");
        store->clear();
        wdy::BlockStore::set_enabled(true);
        EXPECT(store->used_bytes() == 0 && !store->has(probe_key, 0), "clear resets index");
        EXPECT(!store->put(probe_key, g_file.size(), 0, g_file.data(), wdy::BLOCK_SIZE, {}, epoch),
               "clear rejects in-flight fill");
        EXPECT(store->put(probe_key, g_file.size(), 0, g_file.data(), wdy::BLOCK_SIZE, {}),
               "store reusable after clearing");

    }

    // --- 3. precise read-through check via RangeReader stats ---
    // (The Demuxer e2e below can't observe hits because the server pushes the
    // whole body on the first GET; drive RangeReader directly like the Rust
    // unit test does and read its stats.)
    const wdy::FfmpegApi& api = wdy::Ffmpeg::ensure_loaded().api();
    api.avformat_network_init();
    auto read_all = [&](wdy::RangeReader& rd, std::vector<uint8_t>& out) {
        out.clear();
        uint8_t buf[4096];
        for (;;) {
            int n = rd.read_into(buf, (int)sizeof(buf));
            if (n <= 0) break;
            out.insert(out.end(), buf, buf + n);
        }
    };

    // Cold: new reader pulls the block from the network and publishes it.
    {
        AVIOContext* net = nullptr;
        int rc = api.avio_open2(&net, url.c_str(), AVIO_FLAG_READ, nullptr, nullptr);
        EXPECT(rc >= 0 && net != nullptr, "avio_open2 for cold reader");
        wdy::RangeReader* rd = nullptr;
        AVIOContext* custom = wdy::create_range_avio(url, net, api, rd);
        EXPECT(custom != nullptr && rd != nullptr, "create_range_avio cold");
        if (custom) {
            (void)custom;  // direct reader test uses rd itself
            std::vector<uint8_t> data;
            read_all(*rd, data);
            std::printf("cold: bytes=%zu hits=%llu misses=%llu net_bytes=%llu\n",
                        data.size(), (unsigned long long)rd->stats().disk_hits,
                        (unsigned long long)rd->stats().misses,
                        (unsigned long long)rd->stats().network_bytes);
            EXPECT(data == g_file, "cold reader returned exact file bytes");
            // First 4KB read misses and publishes the whole block; the rest of
            // the same pass then hits disk, so only misses/network are asserted.
            EXPECT(rd->stats().misses > 0, "cold pass missed at least one block");
            EXPECT(rd->stats().network_bytes >= g_file.size(), "cold pass pulled bytes from network");
            wdy::destroy_range_avio(custom, rd, api);
        }
        if (net) api.avio_closep(&net);
    }
    EXPECT(wdy::BlockStore::shared() && wdy::BlockStore::shared()->has(probe_key, 0),
           "block 0 published to store after cold pass");

    // Warm: a fresh reader for the same URL is served from disk without network.
    {
        AVIOContext* net = nullptr;
        int rc = api.avio_open2(&net, url.c_str(), AVIO_FLAG_READ, nullptr, nullptr);
        EXPECT(rc >= 0 && net != nullptr, "avio_open2 for warm reader");
        wdy::RangeReader* rd = nullptr;
        AVIOContext* custom = wdy::create_range_avio(url, net, api, rd);
        EXPECT(custom != nullptr && rd != nullptr, "create_range_avio warm");
        if (custom) {
            std::vector<uint8_t> data;
            read_all(*rd, data);
            std::printf("warm: bytes=%zu hits=%llu misses=%llu net_bytes=%llu\n",
                        data.size(), (unsigned long long)rd->stats().disk_hits,
                        (unsigned long long)rd->stats().misses,
                        (unsigned long long)rd->stats().network_bytes);
            EXPECT(data == g_file, "warm reader returned exact file bytes");
            EXPECT(rd->stats().disk_hits == (g_file.size() + wdy::BLOCK_SIZE - 1) / wdy::BLOCK_SIZE,
                   "warm pass reads each file once");
            EXPECT(rd->stats().disk_bytes == g_file.size(), "no read amplification");
            for (size_t offset : {size_t(0), g_file.size() - 1, size_t(1)}) {
                uint8_t value = 0;
                EXPECT(rd->seek(offset, SEEK_SET) == (int64_t)offset &&
                       rd->read_into(&value, 1) == 1 && value == g_file[offset], "seek across blocks");
            }
            EXPECT(rd->stats().network_bytes == 0, "warm pass touched no network bytes");
            wdy::destroy_range_avio(custom, rd, api);
        }
        if (net) api.avio_closep(&net);
    }

    // FFmpeg can grow the AVIO buffer after probing. A cold seek must not
    // turn its first large read into a blocking download of the whole block.
    if (g_file.size() >= 2 * wdy::BLOCK_SIZE) {
        AVIOContext* net = nullptr;
        int rc = api.avio_open2(&net, url.c_str(), AVIO_FLAG_READ, nullptr, nullptr);
        EXPECT(rc >= 0 && net, "open streaming reader");
        if (net) {
            auto* store = wdy::BlockStore::shared();
            store->clear();
            wdy::RangeReader::set_high_performance(true);
            wdy::RangeReader reader(probe_key, g_file.size(), net, api, store);
            std::vector<uint8_t> buf(wdy::BLOCK_SIZE);
            auto check_slice = [&](size_t offset) {
                EXPECT(reader.seek(offset, SEEK_SET) == (int64_t)offset, "seek to partial block");
                int n = reader.read_into(buf.data(), (int)buf.size());
                EXPECT(n == 32768 && std::memcmp(buf.data(), g_file.data() + offset, n) == 0,
                       "serve only the requested start of a cold range");
            };
            check_slice(12345);
            check_slice(wdy::BLOCK_SIZE);
            check_slice(12345);
            EXPECT(reader.stats().network_bytes == 65536, "revisit partial range without downloading");
            EXPECT(!store->has(probe_key, 0) && !store->has(probe_key, 1), "no partial block published");

            reader.seek(0, SEEK_SET);
            std::vector<uint8_t> bytes;
            read_all(reader, bytes);
            EXPECT(bytes == g_file && store->has(probe_key, 0), "sequential reads fill complete blocks");
            store->clear();
            auto before = reader.stats().network_bytes;
            check_slice(0);
            EXPECT(reader.stats().network_bytes > before, "clear invalidates memory windows");
            wdy::RangeReader::set_high_performance(false);
            reader.seek(0, SEEK_SET);
            EXPECT(reader.read_into(buf.data(), (int)buf.size()) == (int)buf.size() &&
                   std::memcmp(buf.data(), g_file.data(), buf.size()) == 0, "normal reads after mode change");
            api.avio_closep(&net);
        }
    }

    // --- 4. Demuxer e2e over the same URL (read-through AVIO attached) ---
    int n1 = 0;
    {
        auto d = wdy::Demuxer::open(url);
        n1 = read_packets(d, 400);
    }
    std::printf("demux e2e: packets=%d\n", n1);
    EXPECT(n1 > 0, "demuxer read packets through read-through AVIO");

    closesocket(g_listen);
    server.join();
    g_listen = INVALID_SOCKET;
    WSACleanup();
    std::filesystem::remove_all(sandbox);

    std::printf("L2c RANGE CACHE PROBE: %s (%d failures)\n", fails == 0 ? "PASS" : "FAIL", fails);
    return fails == 0 ? 0 : 1;
}

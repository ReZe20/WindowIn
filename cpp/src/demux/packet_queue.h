// Bounded packet queue + demux thread (C++ port of rust demux/queue.rs).
#pragma once

#include "demux/demux.h"
#include "ffmpeg/ffmpeg.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace wdy {

// One queued packet. RAII: frees the AVPacket on destruction. Ownership moves
// demux thread -> decode thread.
class PacketItem {
public:
    PacketItem() = default; // empty item (for command slots)
    PacketItem(AVPacket* packet, uint64_t generation, const Ffmpeg* ff);
    ~PacketItem();
    PacketItem(PacketItem&& o) noexcept;
    PacketItem& operator=(PacketItem&& o) noexcept;
    PacketItem(const PacketItem&) = delete;
    PacketItem& operator=(const PacketItem&) = delete;

    PacketItem clone() const { return PacketItem(ffmpeg_->api().av_packet_clone(packet_), generation_, ffmpeg_); }
    AVPacket* packet() const { return packet_; }
    uint64_t generation() const { return generation_; }
    size_t size() const { return size_; }
    bool is_keyframe() const { return packet_ && (packet_->flags & 0x0001) != 0; }
    int stream_index() const { return packet_ ? packet_->stream_index : -1; }
    int64_t pts() const { return packet_ ? packet_->pts : 0; }

private:
    AVPacket* packet_ = nullptr;
    uint64_t generation_ = 0;
    size_t size_ = 0;
    const Ffmpeg* ffmpeg_ = nullptr;
};

enum class BufferedSeek { Miss, Replay, Advance };

// Fixed-byte-budget packet queue. Producer blocks when full; consumer uses
// non-blocking try_pop. mark_eof (normal EOS) still permits push_front requeue;
// close (stop/error) does not.
class PacketQueue {
public:
    explicit PacketQueue(size_t max_bytes);
    bool push(PacketItem item);      // blocks for room; false if closed
    void wait_for_preroll();
    bool try_pop(PacketItem& out, bool retain);
    BufferedSeek seek_buffered(uint64_t generation, int video, int64_t target, int64_t current);
    bool push_front(PacketItem item); // decode backpressure requeue
    void clear();
    void close();                     // hard close (stop/error)
    void mark_eof(uint64_t generation); // normal EOS for a specific generation
    bool is_eof() const;
    void reopen();                    // clear closed/eof for a seek
    bool is_closed() const;           // hard closed || eof (any generation)
    // True only if EOS belongs to `generation`: the render loop must use this
    // (not is_closed) to avoid latching EOF from a stale in-flight read after a
    // seek cleared+reopened the queue (review P2).
    bool is_closed_for(uint64_t generation) const;
    size_t len() const;
    bool is_empty() const;

private:
    struct State {
        std::deque<PacketItem> items;
        size_t cursor = 0;
        size_t history_bytes = 0;
        size_t bytes = 0;
        bool closed = false;
        bool eof = false;
        uint64_t eof_generation = 0;
    };
    void trim_history(size_t budget);
    mutable std::mutex mu_;
    std::condition_variable cv_;
    State state_;
    size_t max_bytes_;
};

// Demux command (discriminated union via kind).
struct DemuxCommand {
    enum Kind { Seek, Stop } kind;
    double seconds = 0.0;
    uint64_t generation = 0;
    bool reopen = false;
};

// Unbounded command channel (shared between worker thread and owner).
struct CommandChannel {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<DemuxCommand> q;
    std::string error;
    bool closed = false;
};

// Owns the demux thread and its bounded packet queue.
class DemuxWorker {
public:
    // demuxer is moved into the worker thread. `prefix` items (already-read
    // packets from a standby preload spool) are queued first, in order, before
    // the worker starts reading the demuxer at its current position.
    DemuxWorker() = default; // empty worker (until spawn)
    static DemuxWorker spawn(std::shared_ptr<Demuxer> demuxer, size_t max_packet_bytes, size_t max_queue_bytes,
                             std::vector<PacketItem> prefix = {}, uint64_t initial_generation = 0);
    ~DemuxWorker();
    DemuxWorker(DemuxWorker&&) noexcept;
    DemuxWorker& operator=(DemuxWorker&&) noexcept;
    DemuxWorker(const DemuxWorker&) = delete;
    DemuxWorker& operator=(const DemuxWorker&) = delete;

    void wait_for_preroll() { queue_->wait_for_preroll(); }
    bool try_pop(PacketItem& out, bool retain = false) { return queue_->try_pop(out, retain); }
    BufferedSeek seek_buffered(uint64_t generation, int video, int64_t target, int64_t current) {
        return queue_->seek_buffered(generation, video, target, current);
    }
    bool is_closed() const { return queue_->is_closed(); }
    bool is_closed_for(uint64_t generation) const { return queue_->is_closed_for(generation); }
    bool is_empty() const { return queue_->is_empty(); }
    void clear() { queue_->clear(); }
    bool requeue_front(PacketItem item) { return queue_->push_front(std::move(item)); }
    std::shared_ptr<std::atomic<bool>> cancel_handle() const { return cancel_; }

    // Seeks: clear+reopen immediately so the render loop doesn't latch EOF on
    // an empty queue before the demux thread applies the seek.
    void seek(double seconds, uint64_t generation, bool reopen = false);
    // Take the demuxer back after stop() (parked resume ticket). The worker
    // thread must already be joined; the caller owns the returned handle.
    std::shared_ptr<Demuxer> take_demuxer() { return std::move(demux_); }
    std::string error() const;
    void stop();

private:
    std::shared_ptr<Demuxer> demux_;
    std::shared_ptr<PacketQueue> queue_;
    std::shared_ptr<std::atomic<bool>> cancel_;
    std::shared_ptr<CommandChannel> commands_;
    std::thread thread_;
};

} // namespace wdy

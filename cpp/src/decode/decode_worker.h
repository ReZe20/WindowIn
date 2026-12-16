// Dedicated decode thread + bounded decoded-frame queue (C++ port of rust decode/worker.rs).
#pragma once

#include "decode/d3d11va_decoder.h"
#include "demux/packet_queue.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace wdy {

// Bounded queue of decoded D3D11 textures, tagged by generation. try_pop
// discards stale-generation frames in front before returning the current one.
class FrameQueue {
public:
    explicit FrameQueue(size_t capacity);
    bool push(uint64_t generation, DecodedFrame frame); // blocks when full; false if closed
    bool try_pop(uint64_t generation, DecodedFrame& out);
    bool front_pts(uint64_t generation, int64_t& out);
    void clear();
    void close();
    void reopen();
    bool is_empty() const;

private:
    struct Entry { uint64_t generation; DecodedFrame frame; };
    struct State { std::deque<Entry> frames; bool closed = false; };
    mutable std::mutex mu_;
    std::condition_variable cv_;
    State state_;
    size_t capacity_;
};

struct DecodeCommand {
    enum Kind { Packet, Flush, Drain, Stop } kind;
    uint64_t generation = 0;
    // For Packet commands only: ownership of the packet travels with the command.
    PacketItem item;
    DecodeCommand() : kind(Drain) {}
};

// Bounded (8) command channel shared between decode thread and owner.
struct DecodeCommandChannel {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<DecodeCommand> q;
    bool closed = false;
};

// Owns the D3D11VA decoder on its own thread.
class DecodeWorker {
public:
    DecodeWorker() = default; // empty worker (until spawn)
    static DecodeWorker spawn(D3d11vaDecoder decoder, size_t max_frames);
    ~DecodeWorker();
    DecodeWorker(DecodeWorker&&) noexcept;
    DecodeWorker& operator=(DecodeWorker&&) noexcept;
    DecodeWorker(const DecodeWorker&) = delete;
    DecodeWorker& operator=(const DecodeWorker&) = delete;

    // On success consumes `item` (leaves it empty); on a full/closed command
    // queue returns false and leaves `item` intact for demux requeue.
    bool try_send(PacketItem& item);
    bool try_pop(uint64_t generation, DecodedFrame& out) { return frames_->try_pop(generation, out); }
    bool front_pts(uint64_t generation, int64_t& out) { return frames_->front_pts(generation, out); }
    bool is_empty() const { return frames_->is_empty(); }
    std::string error() const;

    void flush(uint64_t generation);
    bool drain(); // false when command queue full (retry next tick)
    void stop();

private:
    std::shared_ptr<FrameQueue> frames_;
    std::shared_ptr<DecodeCommandChannel> commands_;
    std::shared_ptr<std::mutex> error_mu_;
    std::shared_ptr<std::string> error_;
    std::shared_ptr<std::atomic<bool>> stopped_;
    std::thread thread_;
};

} // namespace wdy

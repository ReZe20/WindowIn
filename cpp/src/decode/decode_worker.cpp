// Dedicated decode thread + bounded frame queue. Keep comments ASCII.
#include "decode/decode_worker.h"
#include "native_stats.h"

#include <cstdio>

namespace wdy {

// ---- FrameQueue ----
FrameQueue::FrameQueue(size_t capacity) : capacity_(capacity > 0 ? capacity : 1) {}
bool FrameQueue::push(uint64_t generation, DecodedFrame frame) {
    std::unique_lock<std::mutex> lk(mu_);
    cv_.wait(lk, [&]{ return state_.closed || state_.frames.size() < capacity_; });
    if (state_.closed) return false;
    state_.frames.push_back(Entry{generation, std::move(frame)});
    cv_.notify_all();
    return true;
}
// Drops stale-generation frames sitting at the front, then pops one current
// frame. Mirrors rust try_pop: a frame of another generation is never returned.
bool FrameQueue::try_pop(uint64_t generation, DecodedFrame& out) {
    std::lock_guard<std::mutex> lk(mu_);
    // Wake a producer blocked in push() whenever we free a slot, including
    // stale-generation frames we discard here (review P1: otherwise the decode
    // thread can sleep forever on a full queue after a seek).
    bool freed = false;
    while (!state_.frames.empty() && state_.frames.front().generation != generation) {
        state_.frames.pop_front();
        freed = true;
    }
    if (state_.frames.empty()) { if (freed) cv_.notify_all(); return false; }
    Entry e = std::move(state_.frames.front());
    state_.frames.pop_front();
    cv_.notify_all();
    if (e.generation != generation) return false;
    out = std::move(e.frame);
    return true;
}
bool FrameQueue::front_pts(uint64_t generation, int64_t& out) {
    std::lock_guard<std::mutex> lk(mu_);
    bool freed = false;
    while (!state_.frames.empty() && state_.frames.front().generation != generation) {
        state_.frames.pop_front();
        freed = true;
    }
    if (freed) cv_.notify_all();
    if (state_.frames.empty()) return false;
    out = state_.frames.front().frame.pts();
    return true;
}
void FrameQueue::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    state_.frames.clear();
    cv_.notify_all();
}
void FrameQueue::close() {
    std::lock_guard<std::mutex> lk(mu_);
    state_.closed = true;
    cv_.notify_all();
}
void FrameQueue::reopen() {
    std::lock_guard<std::mutex> lk(mu_);
    state_.closed = false;
    cv_.notify_all();
}
bool FrameQueue::is_empty() const {
    std::lock_guard<std::mutex> lk(mu_);
    return state_.frames.empty();
}

// ---- decode thread ----
static void set_error(const std::shared_ptr<std::mutex>& mu,
                      const std::shared_ptr<std::string>& err, const std::string& msg) {
    std::lock_guard<std::mutex> lk(*mu);
    *err = msg;
}

// Drains decoder-delayed frames into the frame queue after a packet flush.
static bool drain_frames(D3d11vaDecoder& decoder, FrameQueue& frames, uint64_t generation,
                         const std::shared_ptr<std::mutex>& error_mu,
                         const std::shared_ptr<std::string>& err) {
    try { decoder.flush(); }
    catch (const std::exception& e) { set_error(error_mu, err, e.what()); return false; }
    for (;;) {
        try {
            auto frame = decoder.receive_frame();
            if (!frames.push(generation, std::move(frame))) break;
        } catch (const D3d11vaDecoder::FrameUnavailable&) { break; }
          catch (const std::exception& e) { set_error(error_mu, err, e.what()); return false; }
    }
    return true;
}

static void run_decode(D3d11vaDecoder decoder,
                       std::shared_ptr<DecodeCommandChannel> commands,
                       std::shared_ptr<FrameQueue> frames,
                       std::shared_ptr<std::mutex> error_mu,
                       std::shared_ptr<std::string> err,
                       std::shared_ptr<std::atomic<bool>> stopped) {
    CounterToken thread_token(&stats().decode_threads);
    uint64_t generation = 0;
    int consecutive_failures = 0;
    for (;;) {
        DecodeCommand cmd;
        {
            std::unique_lock<std::mutex> lk(commands->mu);
            commands->cv.wait(lk, [&]{ return !commands->q.empty() || commands->closed; });
            if (commands->q.empty() && commands->closed) break;
            cmd = std::move(commands->q.front());
            commands->q.pop_front();
        }
        if (stopped->load()) break;
        switch (cmd.kind) {
            case DecodeCommand::Stop: goto done;
            case DecodeCommand::Flush:
                generation = cmd.generation;
                decoder.flush_buffers();
                frames->clear();
                frames->reopen();
                break;
            case DecodeCommand::Drain:
                if (!drain_frames(decoder, *frames, generation, error_mu, err)) goto done;
                break;
            case DecodeCommand::Packet: {
                if (cmd.item.generation() != generation) break; // stale packet from old seek
                // Tolerate a corrupt/undecodable packet: rust aborts the whole
                // tick on one bad packet, freezing the picture forever (seen in
                // the field: avcodec_send_packet -> AVERROR_INVALIDDATA). Skip
                // and reset; only a long run of failures is fatal.
                try {
                    decoder.send_packet(cmd.item.packet());
                    consecutive_failures = 0;
                } catch (const std::exception& e) {
                    if (++consecutive_failures >= 30) {
                        set_error(error_mu, err, e.what());
                        frames->close();
                        goto done;
                    }
                    std::fprintf(stderr, "decode: skipping bad packet (%s)\n", e.what());
                    try { decoder.flush_buffers(); } catch (...) {}
                    break;
                }
                for (;;) {
                    try {
                        auto frame = decoder.receive_frame();
                        if (!frames->push(generation, std::move(frame))) break;
                    } catch (const D3d11vaDecoder::FrameUnavailable&) { break; }
                      catch (const std::exception& e) { set_error(error_mu, err, e.what()); frames->close(); goto done; }
                }
                break;
            }
        }
    }
done:
    frames->close();
}

DecodeWorker DecodeWorker::spawn(D3d11vaDecoder decoder, size_t max_frames) {
    DecodeWorker w;
    w.frames_ = std::make_shared<FrameQueue>(max_frames);
    w.error_mu_ = std::make_shared<std::mutex>();
    w.error_ = std::make_shared<std::string>();
    w.stopped_ = std::make_shared<std::atomic<bool>>(false);
    w.commands_ = std::make_shared<DecodeCommandChannel>();
    w.thread_ = std::thread(run_decode, std::move(decoder), w.commands_, w.frames_,
                            w.error_mu_, w.error_, w.stopped_);
    return w;
}
DecodeWorker::~DecodeWorker() { stop(); }
DecodeWorker::DecodeWorker(DecodeWorker&& o) noexcept
    : frames_(std::move(o.frames_)), commands_(std::move(o.commands_)), error_mu_(std::move(o.error_mu_)),
      error_(std::move(o.error_)), stopped_(std::move(o.stopped_)), thread_(std::move(o.thread_)) {}
DecodeWorker& DecodeWorker::operator=(DecodeWorker&& o) noexcept {
    if (this != &o) {
        stop();
        frames_ = std::move(o.frames_); commands_ = std::move(o.commands_);
        error_mu_ = std::move(o.error_mu_); error_ = std::move(o.error_);
        stopped_ = std::move(o.stopped_); thread_ = std::move(o.thread_);
    }
    return *this;
}
bool DecodeWorker::try_send(PacketItem& item) {
    std::lock_guard<std::mutex> lk(commands_->mu);
    if (commands_->q.size() >= 8 || commands_->closed) return false; // leave item intact
    DecodeCommand cmd;
    cmd.kind = DecodeCommand::Packet;
    cmd.item = std::move(item); // consume item on success
    commands_->q.push_back(std::move(cmd));
    commands_->cv.notify_all();
    return true;
}
std::string DecodeWorker::error() const {
    std::lock_guard<std::mutex> lk(*error_mu_);
    return *error_;
}
void DecodeWorker::flush(uint64_t generation) {
    frames_->clear();
    frames_->close();
    std::lock_guard<std::mutex> lk(commands_->mu);
    if (!commands_->closed) {
        DecodeCommand cmd; cmd.kind = DecodeCommand::Flush; cmd.generation = generation;
        commands_->q.push_back(std::move(cmd));
    }
    commands_->cv.notify_all();
}
bool DecodeWorker::drain() {
    std::lock_guard<std::mutex> lk(commands_->mu);
    if (commands_->q.size() >= 8 || commands_->closed) return false;
    DecodeCommand cmd; cmd.kind = DecodeCommand::Drain;
    commands_->q.push_back(std::move(cmd));
    commands_->cv.notify_all();
    return true;
}
void DecodeWorker::stop() {
    if (!commands_ || commands_->closed) return;
    stopped_->store(true);
    frames_->close();
    {
        std::lock_guard<std::mutex> lk(commands_->mu);
        DecodeCommand cmd; cmd.kind = DecodeCommand::Stop;
        commands_->q.push_back(std::move(cmd));
        commands_->closed = true;
    }
    commands_->cv.notify_all();
    if (thread_.joinable()) thread_.join();
    // Drop decoded frames still queued: each AVFrame pins a slice of the
    // D3D11VA texture array, which keeps the whole decoder pool alive.
    if (frames_) frames_->clear();
}

} // namespace wdy

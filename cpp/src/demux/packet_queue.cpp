// Bounded packet queue + demux thread. Keep comments ASCII.
#include "demux/packet_queue.h"
#include "native_stats.h"

#include <chrono>

namespace wdy {

// ---- PacketItem ----
PacketItem::PacketItem(AVPacket* packet, uint64_t generation, const Ffmpeg* ff)
    : packet_(packet), generation_(generation),
      size_(packet ? (packet->size > 0 ? (size_t)packet->size : 0) : 0), ffmpeg_(ff) {}
PacketItem::~PacketItem() {
    if (packet_) ffmpeg_->api().av_packet_free(&packet_);
}
PacketItem::PacketItem(PacketItem&& o) noexcept
    : packet_(o.packet_), generation_(o.generation_), size_(o.size_), ffmpeg_(o.ffmpeg_) {
    o.packet_ = nullptr;
}
PacketItem& PacketItem::operator=(PacketItem&& o) noexcept {
    if (this != &o) {
        if (packet_) ffmpeg_->api().av_packet_free(&packet_);
        packet_ = o.packet_; generation_ = o.generation_; size_ = o.size_; ffmpeg_ = o.ffmpeg_;
        o.packet_ = nullptr;
    }
    return *this;
}

// ---- PacketQueue ----
constexpr size_t history_budget = 24 * 1024 * 1024;
PacketQueue::PacketQueue(size_t max_bytes) : max_bytes_(max_bytes > 1024*1024 ? max_bytes : 1024*1024) {}
bool PacketQueue::push(PacketItem item) {
    size_t size = item.size();
    std::unique_lock<std::mutex> lk(mu_);
    cv_.wait(lk, [&]{
        return state_.closed || state_.cursor == state_.items.size() || state_.bytes + size <= max_bytes_;
    });
    if (state_.closed) return false;
    state_.bytes += size;
    state_.items.push_back(std::move(item));
    cv_.notify_all();
    return true;
}
void PacketQueue::wait_for_preroll() {
    std::unique_lock<std::mutex> lock(mu_);
    cv_.wait_for(lock, std::chrono::milliseconds(2), [&] {
        return state_.closed || state_.eof || state_.items.size() - state_.cursor >= 64;
    });
}
// The cursor separates retained compressed packets from the unread queue.
// av_packet_clone shares the payload. Neither history nor replay pins GPU frames.
void PacketQueue::trim_history(size_t budget) {
    while (state_.cursor && (!budget || state_.history_bytes > budget || state_.cursor > 4096)) {
        state_.history_bytes -= state_.items.front().size();
        --state_.cursor;
        state_.items.pop_front();
    }
}

bool PacketQueue::try_pop(PacketItem& out, bool retain) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!retain) trim_history(0);
    if (state_.cursor == state_.items.size()) return false;
    if (retain) {
        out = state_.items[state_.cursor].clone();
        if (!out.packet()) trim_history(0);
    }
    if (retain && out.packet()) {
        state_.history_bytes += out.size();
        ++state_.cursor;
        trim_history(history_budget);
    } else {
        out = std::move(state_.items.front());
        state_.items.pop_front();
    }
    state_.bytes -= out.size();
    cv_.notify_all();
    return true;
}
bool PacketQueue::push_front(PacketItem item) {
    std::lock_guard<std::mutex> lk(mu_);
    if (state_.closed) return false;
    state_.bytes += item.size();
    if (state_.cursor) {
        --state_.cursor;
        state_.history_bytes -= item.size();
    } else {
        state_.items.push_front(std::move(item));
    }
    cv_.notify_all();
    return true;
}

BufferedSeek PacketQueue::seek_buffered(uint64_t generation, int video, int64_t target, int64_t current) {
    std::lock_guard<std::mutex> lk(mu_);
    if (state_.closed) return BufferedSeek::Miss;
    size_t key = state_.items.size();
    bool covered = state_.eof && state_.eof_generation == generation;
    for (size_t i = 0; i < state_.items.size(); ++i) {
        const auto& packet = state_.items[i];
        if (packet.generation() != generation) return BufferedSeek::Miss;
        if (packet.stream_index() != video || packet.pts() == AV_NOPTS_VALUE) continue;
        if (packet.is_keyframe() && packet.pts() <= target) key = i;
        if (packet.pts() >= target) {
            covered = true;
            break;
        }
    }
    if (!covered) return BufferedSeek::Miss;

    // The live decoder still holds references even after a large 4K GOP
    // has pushed its keyframe out of the compressed history.
    if (current != AV_NOPTS_VALUE && (key == state_.items.size() || state_.items[key].pts() <= current))
        return BufferedSeek::Advance;
    if (key == state_.items.size()) return BufferedSeek::Miss;

    const size_t total = state_.bytes + state_.history_bytes;
    while (state_.cursor < key) state_.history_bytes += state_.items[state_.cursor++].size();
    while (state_.cursor > key) state_.history_bytes -= state_.items[--state_.cursor].size();
    state_.bytes = total - state_.history_bytes;
    trim_history(history_budget);
    cv_.notify_all();
    return BufferedSeek::Replay;
}

void PacketQueue::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    state_.items.clear();
    state_.cursor = state_.history_bytes = 0;
    state_.bytes = 0;
    cv_.notify_all();
}
void PacketQueue::close() {
    std::lock_guard<std::mutex> lk(mu_);
    state_.closed = true;
    cv_.notify_all();
}
void PacketQueue::mark_eof(uint64_t generation) {
    std::lock_guard<std::mutex> lk(mu_);
    state_.eof = true;
    state_.eof_generation = generation;
    cv_.notify_all();
}
bool PacketQueue::is_eof() const {
    std::lock_guard<std::mutex> lk(mu_);
    return state_.eof;
}
void PacketQueue::reopen() {
    std::lock_guard<std::mutex> lk(mu_);
    state_.closed = false;
    state_.eof = false;
    state_.eof_generation = 0;
    cv_.notify_all();
}
bool PacketQueue::is_closed() const {
    std::lock_guard<std::mutex> lk(mu_);
    return state_.closed || state_.eof;
}
bool PacketQueue::is_closed_for(uint64_t generation) const {
    std::lock_guard<std::mutex> lk(mu_);
    return state_.closed || (state_.eof && state_.eof_generation == generation);
}
size_t PacketQueue::len() const {
    std::lock_guard<std::mutex> lk(mu_);
    return state_.items.size() - state_.cursor;
}
bool PacketQueue::is_empty() const { return len() == 0; }

// ---- DemuxWorker ----
static void run_demux(std::shared_ptr<Demuxer> demuxer,
                      std::shared_ptr<PacketQueue> queue,
                      std::shared_ptr<std::atomic<bool>> cancel,
                      std::shared_ptr<CommandChannel> commands,
                      uint64_t generation,
                      size_t max_packet_bytes) {
    CounterToken thread_token(&stats().demux_threads);
    auto set_error = [&](const std::string& msg) {
        std::lock_guard<std::mutex> lk(commands->mu);
        // A newer seek already superseded this read. Its command will reopen
        // the failed connection even when the old error is never published.
        if (commands->q.empty()) commands->error = msg;
    };
    const Ffmpeg* ffmpeg = nullptr;
    try { ffmpeg = &Ffmpeg::ensure_loaded(); }
    catch (const std::exception& e) { set_error(std::string("FFmpeg load failed: ") + e.what()); queue->close(); return; }

    bool at_eof = false;
    bool failed = false;
    for (;;) {
        // Poll commands non-blocking.
        DemuxCommand cmd{DemuxCommand::Stop, 0, 0};
        bool have_cmd = false;
        {
            std::unique_lock<std::mutex> lk(commands->mu);
            if (at_eof || failed) {
                commands->cv.wait(lk, [&]{ return commands->closed || !commands->q.empty(); });
            }
            if (!commands->q.empty()) { cmd = commands->q.front(); commands->q.pop_front(); have_cmd = true; }
            else if (commands->closed) { break; }
        }
        if (have_cmd) {
            if (cmd.kind == DemuxCommand::Stop) break;
            try {
                if (failed || cmd.reopen) demuxer->reopen_at(cmd.seconds);
                else demuxer->seek(cmd.seconds);
            } catch (const std::exception& e) {
                failed = true;
                set_error(e.what());
                continue;
            }
            failed = false;
            generation = cmd.generation;
            queue->clear();
            at_eof = false;
        }
        if (cancel->load()) break;

        AVPacket* pkt = ffmpeg->api().av_packet_alloc();
        if (!pkt) { set_error("av_packet_alloc returned null"); queue->close(); break; }
        PacketRead r;
        try { r = demuxer->read_packet(pkt); }
        catch (const std::exception& e) {
            ffmpeg->api().av_packet_free(&pkt);
            failed = true;
            set_error(e.what());
            continue;
        }
        if (r == PacketRead::Packet) {
            size_t size = pkt->size > 0 ? (size_t)pkt->size : 0;
            PacketItem item(pkt, generation, ffmpeg);
            if (size > max_packet_bytes || !queue->push(std::move(item))) {
                if (queue->is_closed()) break;
            }
        } else if (r == PacketRead::Again) {
            ffmpeg->api().av_packet_free(&pkt);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } else { // Eof
            ffmpeg->api().av_packet_free(&pkt);
            queue->mark_eof(generation);
            at_eof = true;
        }
    }
    queue->close();
}

DemuxWorker DemuxWorker::spawn(std::shared_ptr<Demuxer> demuxer, size_t max_packet_bytes, size_t max_queue_bytes,
                               std::vector<PacketItem> prefix, uint64_t initial_generation) {
    DemuxWorker w;
    w.queue_ = std::make_shared<PacketQueue>(max_queue_bytes);
    for (auto& item : prefix) {
        if (!w.queue_->push(std::move(item))) break;
    }
    w.cancel_ = demuxer->cancel_handle();
    w.commands_ = std::make_shared<CommandChannel>();
    w.demux_ = std::move(demuxer);
    std::shared_ptr<Demuxer> thread_demux = w.demux_;
    w.thread_ = std::thread(run_demux, std::move(thread_demux), w.queue_, w.cancel_, w.commands_,
                            initial_generation, max_packet_bytes);
    return w;
}
DemuxWorker::~DemuxWorker() { stop(); }
DemuxWorker::DemuxWorker(DemuxWorker&& o) noexcept
    : demux_(std::move(o.demux_)), queue_(std::move(o.queue_)), cancel_(std::move(o.cancel_)), commands_(std::move(o.commands_)),
      thread_(std::move(o.thread_)) {}
DemuxWorker& DemuxWorker::operator=(DemuxWorker&& o) noexcept {
    if (this != &o) {
        stop();
        demux_ = std::move(o.demux_);
        queue_ = std::move(o.queue_); cancel_ = std::move(o.cancel_); commands_ = std::move(o.commands_);
        thread_ = std::move(o.thread_);
    }
    return *this;
}
void DemuxWorker::seek(double seconds, uint64_t generation, bool reopen) {
    std::lock_guard<std::mutex> lk(commands_->mu);
    if (commands_->closed) return;
    commands_->error.clear();
    commands_->q.clear();
    commands_->q.push_back(DemuxCommand{DemuxCommand::Seek, seconds, generation, reopen});
    queue_->clear();
    queue_->reopen();
    commands_->cv.notify_all();
}
std::string DemuxWorker::error() const {
    std::lock_guard<std::mutex> lk(commands_->mu);
    return commands_->error;
}
void DemuxWorker::stop() {
    if (!commands_ || commands_->closed) return;
    {
        std::lock_guard<std::mutex> lk(commands_->mu);
        commands_->q.push_back(DemuxCommand{DemuxCommand::Stop, 0, 0});
        commands_->closed = true;
    }
    commands_->cv.notify_all();
    cancel_->store(true);
    if (queue_) queue_->close();
    if (thread_.joinable()) thread_.join();
}

} // namespace wdy

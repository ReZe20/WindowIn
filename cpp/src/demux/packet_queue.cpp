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
PacketQueue::PacketQueue(size_t max_bytes) : max_bytes_(max_bytes > 1024*1024 ? max_bytes : 1024*1024) {}
bool PacketQueue::push(PacketItem item) {
    size_t size = item.size();
    std::unique_lock<std::mutex> lk(mu_);
    cv_.wait(lk, [&]{
        return state_.closed || state_.items.empty() || state_.bytes + size <= max_bytes_;
    });
    if (state_.closed) return false;
    state_.bytes += size;
    state_.items.push_back(std::move(item));
    cv_.notify_all();
    return true;
}
bool PacketQueue::try_pop(PacketItem& out) {
    std::lock_guard<std::mutex> lk(mu_);
    if (state_.items.empty()) return false;
    out = std::move(state_.items.front());
    state_.items.pop_front();
    state_.bytes -= out.size();
    cv_.notify_all();
    return true;
}
bool PacketQueue::push_front(PacketItem item) {
    std::lock_guard<std::mutex> lk(mu_);
    if (state_.closed) return false;
    state_.bytes += item.size();
    state_.items.push_front(std::move(item));
    cv_.notify_all();
    return true;
}
void PacketQueue::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    state_.items.clear();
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
    return state_.items.size();
}
bool PacketQueue::is_empty() const { return len() == 0; }

// ---- DemuxWorker ----
static void run_demux(std::shared_ptr<Demuxer> demuxer,
                      std::shared_ptr<PacketQueue> queue,
                      std::shared_ptr<std::atomic<bool>> cancel,
                      std::shared_ptr<CommandChannel> commands,
                      std::shared_ptr<std::mutex> error_mu,
                      std::shared_ptr<std::string> error,
                      std::shared_ptr<std::atomic<uint64_t>> generation,
                      size_t max_packet_bytes) {
    CounterToken thread_token(&stats().demux_threads);
    auto set_error = [&](const std::string& msg) {
        std::lock_guard<std::mutex> lk(*error_mu);
        *error = msg;
    };
    const Ffmpeg* ffmpeg = nullptr;
    try { ffmpeg = &Ffmpeg::ensure_loaded(); }
    catch (const std::exception& e) { set_error(std::string("FFmpeg load failed: ") + e.what()); queue->close(); return; }

    bool at_eof = false;
    for (;;) {
        // Poll commands non-blocking.
        DemuxCommand cmd{DemuxCommand::Stop, 0, 0};
        bool have_cmd = false;
        {
            std::lock_guard<std::mutex> lk(commands->mu);
            if (!commands->q.empty()) { cmd = commands->q.front(); commands->q.pop_front(); have_cmd = true; }
            else if (commands->closed) { break; }
        }
        if (have_cmd) {
            if (cmd.kind == DemuxCommand::Stop) break;
            if (!cmd.skip_seek) {
                try { demuxer->seek(cmd.seconds); }
                catch (const std::exception& e) { set_error(e.what()); queue->close(); break; }
            }
            generation->store(cmd.generation);
            queue->clear();
            queue->reopen();
            at_eof = false;
        }
        if (cancel->load()) break;
        if (at_eof) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); continue; }

        AVPacket* pkt = ffmpeg->api().av_packet_alloc();
        if (!pkt) { set_error("av_packet_alloc returned null"); queue->close(); break; }
        PacketRead r;
        try { r = demuxer->read_packet(pkt); }
        catch (const std::exception& e) {
            ffmpeg->api().av_packet_free(&pkt);
            set_error(e.what()); queue->close(); break;
        }
        if (r == PacketRead::Packet) {
            size_t size = pkt->size > 0 ? (size_t)pkt->size : 0;
            PacketItem item(pkt, generation->load(), ffmpeg);
            if (size > max_packet_bytes || !queue->push(std::move(item))) {
                if (queue->is_closed()) break;
            }
        } else if (r == PacketRead::Again) {
            ffmpeg->api().av_packet_free(&pkt);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } else { // Eof
            ffmpeg->api().av_packet_free(&pkt);
            queue->mark_eof(generation->load());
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
    auto generation = std::make_shared<std::atomic<uint64_t>>(initial_generation);
    w.error_mu_ = std::make_shared<std::mutex>();
    w.error_ = std::make_shared<std::string>();
    w.commands_ = std::make_shared<CommandChannel>();
    w.demux_ = std::move(demuxer);
    std::shared_ptr<Demuxer> thread_demux = w.demux_;
    w.thread_ = std::thread(run_demux, std::move(thread_demux), w.queue_, w.cancel_, w.commands_,
                            w.error_mu_, w.error_, generation, max_packet_bytes);
    return w;
}
DemuxWorker::~DemuxWorker() { stop(); }
DemuxWorker::DemuxWorker(DemuxWorker&& o) noexcept
    : demux_(std::move(o.demux_)), queue_(std::move(o.queue_)), cancel_(std::move(o.cancel_)), commands_(std::move(o.commands_)),
      error_mu_(std::move(o.error_mu_)), error_(std::move(o.error_)), thread_(std::move(o.thread_)) {}
DemuxWorker& DemuxWorker::operator=(DemuxWorker&& o) noexcept {
    if (this != &o) {
        stop();
        demux_ = std::move(o.demux_);
        queue_ = std::move(o.queue_); cancel_ = std::move(o.cancel_); commands_ = std::move(o.commands_);
        error_mu_ = std::move(o.error_mu_); error_ = std::move(o.error_); thread_ = std::move(o.thread_);
    }
    return *this;
}
void DemuxWorker::seek(double seconds, uint64_t generation) {
    queue_->clear();
    queue_->reopen();
    std::lock_guard<std::mutex> lk(commands_->mu);
    if (!commands_->closed) commands_->q.push_back(DemuxCommand{DemuxCommand::Seek, seconds, generation});
    commands_->cv.notify_all();
}
std::string DemuxWorker::error() const {
    std::lock_guard<std::mutex> lk(*error_mu_);
    return *error_;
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

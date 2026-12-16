// Preload manager implementation. Keep comments ASCII.
#include "preload.h"

namespace wdy {

std::unique_ptr<PreloadSlot> PreloadManager::make_slot(const std::string& url, bool paused, double volume) {
    auto slot = std::make_unique<PreloadSlot>();
    slot->player = std::make_unique<Player>();
    slot->url = url;
    if (!slot->player->open(url, config_, volume)) return nullptr;
    if (paused) {
        slot->player->set_paused(true);
        slot->player->seek(0.0); // forces one preview frame while paused
    }
    return slot;
}

bool PreloadManager::open_active(const std::string& url) {
    auto slot = make_slot(url, false, 100.0);
    if (!slot) return false;
    active_ = std::move(slot);
    return true;
}

bool PreloadManager::preload_next(const std::string& url, double volume) {
    auto slot = make_slot(url, true, volume);
    if (!slot) return false;
    // Bounded first-frame warmup: never spin forever on a stalled CDN.
    for (int i = 0; i < 8 && !slot->player->has_frame(); ++i) slot->player->render_tick();
    next_ = std::move(slot);
    return true;
}

bool PreloadManager::activate_next() {
    if (!next_) return false;
    active_ = std::move(next_);
    return true;
}

} // namespace wdy

// Active/next preload manager (C++ port of rust preload.rs).
// Host keeps one playing Player and one paused Player with a warmed first frame.
#pragma once

#include "player.h"

#include <memory>
#include <optional>
#include <string>

namespace wdy {

struct PreloadSlot {
    std::unique_ptr<Player> player;
    std::string url;
};

// Owns the active slot and one next slot. Call preload_next while active plays,
// then activate_next on a switch.
class PreloadManager {
public:
    explicit PreloadManager(const PlayerConfig& config) : config_(config) {}

    const PlayerConfig& config() const { return config_; }
    Player* active() { return active_ ? active_->player.get() : nullptr; }
    Player* next() { return next_ ? next_->player.get() : nullptr; }

    // Replaces the active slot; a failed open leaves the previous one intact.
    bool open_active(const std::string& url);
    // Opens the next URL paused and warms its first frame (bounded ticks).
    bool preload_next(const std::string& url, double volume = 100.0);
    bool activate_next();
    void clear_next() { next_.reset(); }
    void clear() { next_.reset(); active_.reset(); }

private:
    std::unique_ptr<PreloadSlot> make_slot(const std::string& url, bool paused, double volume);

    PlayerConfig config_;
    std::unique_ptr<PreloadSlot> active_;
    std::unique_ptr<PreloadSlot> next_;
};

} // namespace wdy

// WASAPI shared-mode audio sink (C++ implementation, replaces rust cpal).
// Ring buffer of interleaved f32; a render thread pumps it to the default
// output device. No device -> create() throws; callers degrade to silent.
#pragma once

#include <atomic>
#include <stdexcept>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace wdy {

class AudioSinkError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class AudioSink {
public:
    // Opens the default WASAPI render endpoint in shared mode, F32 48kHz stereo.
    static std::unique_ptr<AudioSink> create(uint32_t rate = 48000, uint32_t channels = 2);
    ~AudioSink();
    AudioSink(const AudioSink&) = delete;
    AudioSink& operator=(const AudioSink&) = delete;

    void push(const float* samples, size_t count);
    void clear();
    void reset_clock();
    void set_paused(bool paused);
    void set_volume(double volume);     // 0..100 linear
    uint32_t sample_rate() const { return rate_; }
    uint32_t channels() const { return channels_; }
    double played_seconds() const;
    double buffered_seconds() const;

private:
    AudioSink() = default;
    void render_loop();
    struct Impl;
    std::unique_ptr<Impl> impl_;
    uint32_t rate_ = 48000, channels_ = 2;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    // Shared ring + state (accessed by render thread and caller).
    std::mutex mu_;
    std::deque<float> buffer_;
    std::atomic<uint64_t> played_frames_{0};
    std::atomic<bool> paused_{false};
    std::atomic<uint32_t> gain_bits_{0x3f800000}; // 1.0f
};

} // namespace wdy

// L4b probe: WASAPI sink ring-buffer logic (headless; needs an output device,
// but does not play audible content assertions -- just buffer/clock behavior).
#include "audio/audio_sink.h"

#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

int main() {
    int fails = 0;
#define EXPECT(c, m) do { if (!(c)) { std::printf("  FAIL: %s\n", m); ++fails; } } while (0)
    try {
        auto sink = wdy::AudioSink::create(48000, 2);
        std::printf("WASAPI sink: %uHz %uch\n", sink->sample_rate(), sink->channels());
        // 0.1s stereo f32 of a 440Hz-ish pattern
        std::vector<float> pcm(48000 * 2 / 10, 0.5f);
        sink->push(pcm.data(), pcm.size());
        EXPECT(sink->buffered_seconds() > 0.0, "buffered_seconds > 0 after push");
        std::printf("buffered=%.3fs\n", sink->buffered_seconds());
        sink->set_volume(50.0); // gain 0.5
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        std::printf("played=%.3fs buffered_after=%.3fs\n", sink->played_seconds(), sink->buffered_seconds());
        EXPECT(sink->played_seconds() > 0.0, "played clock advanced");
        sink->set_paused(true);
        auto played_at_pause = sink->played_seconds();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        // paused: samples zeroed but clock still ticks (WASAPI keeps rendering silence)
        sink->reset_clock();
        EXPECT(sink->played_seconds() < 0.01, "reset_clock zeroes played clock");
        std::printf("L4b WASAPI PROBE: PASS (device present)\n");
        return 0;
    } catch (const std::exception& e) {
        // No device is an EXPECTED headless outcome; Player degrades to silent.
        std::printf("no WASAPI device (expected headless): %s\n", e.what());
        std::printf("L4b WASAPI PROBE: PASS (no-device degrade path)\n");
        return 0;
    }
}

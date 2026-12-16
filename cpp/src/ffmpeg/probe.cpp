// L0 probe: load FFmpeg DLLs, print versions, verify ABI guard.
// No window, no playback -- only exercises the loader.
#include "ffmpeg/ffmpeg.h"

#include <cstdio>

int main() {
    try {
        auto& ff = wdy::Ffmpeg::ensure_loaded();
        auto v = ff.versions();
        std::printf("LOADED from: %s\n", ff.directory().c_str());
        std::printf("avformat %u.%u.%u  avcodec %u.%u.%u  avutil %u.%u.%u\n",
                    v.avformat >> 16, (v.avformat >> 8) & 0xff, v.avformat & 0xff,
                    v.avcodec >> 16, (v.avcodec >> 8) & 0xff, v.avcodec & 0xff,
                    v.avutil >> 16, (v.avutil >> 8) & 0xff, v.avutil & 0xff);
        std::printf("av_version_info: %s\n", ff.api().av_version_info());

        // Probe a few resolved function pointers are non-null.
        std::printf("symbols: av_read_frame=%p avcodec_send_packet=%p swr_convert=%p\n",
                    (void*)ff.api().av_read_frame,
                    (void*)ff.api().avcodec_send_packet,
                    (void*)ff.api().swr_convert);
        std::printf("L0 PROBE: PASS\n");
        return 0;
    } catch (const std::exception& e) {
        std::printf("L0 PROBE: FAIL - %s\n", e.what());
        return 1;
    }
}

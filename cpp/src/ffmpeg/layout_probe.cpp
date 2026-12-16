// Compile-time probe: pulls in the FFmpeg type header so every static_assert
// about struct offsets is evaluated by clang-cl. No DLL needed.
#include "ffmpeg/ffmpeg_types.h"

int ffmpeg_layout_probe() {
    return static_cast<int>(sizeof(AVCodecParameters));
}

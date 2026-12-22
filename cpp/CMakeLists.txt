# Toolchain smoke test + L0 (FFmpeg binding layer).
cmake_minimum_required(VERSION 3.20)
project(wdy_player LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Keep MSVC ABI: clang-cl uses the MSVC CRT and linker from vcvars64.
add_compile_options(/EHsc /W4 /utf-8 /Zc:__cplusplus)
add_compile_definitions(_CRT_SECURE_NO_WARNINGS)

# The player DLL: full pipeline (L0-L4). Self-contained: FFmpeg loaded at
# runtime; all our own layers compiled in. Exports checked against NativePlayer.cs.
add_library(windouyin_player SHARED
    src/capi.cpp
    src/player.cpp
    src/ffmpeg/ffmpeg.cpp
    src/demux/demux.cpp
        src/demux/range_cache.cpp
    src/demux/packet_queue.cpp
    src/decode/d3d11_context.cpp
    src/env_util.cpp
    src/decode/d3d11va_decoder.cpp
    src/decode/decode_worker.cpp
    src/audio/audio_decoder.cpp
    src/audio/audio_sink.cpp
    src/render/shader_pipeline.cpp
    src/render/d3d11_renderer.cpp
    src/render/blit_pipeline.cpp
    src/native_log.cpp
    src/blackbar/blackbar.cpp
    src/cache/block_store.cpp
    src/render/fsr_pipeline.cpp
    src/render/anime4k_chain.cpp
    src/preload.cpp
)
target_include_directories(windouyin_player PRIVATE src)
target_link_libraries(windouyin_player PRIVATE d3d11 dxgi d3dcompiler ole32 mmdevapi psapi)

# L0 probe: runtime FFmpeg loader, prints versions and verifies ABI guard.
add_executable(ffmpeg_probe
    src/ffmpeg/probe.cpp
    src/ffmpeg/ffmpeg.cpp
    src/env_util.cpp
)
target_include_directories(ffmpeg_probe PRIVATE src)
target_link_libraries(ffmpeg_probe PRIVATE shlwapi)

# L0 demux probe: open a local file, find stream info, read one packet.
add_executable(demux_probe
    src/ffmpeg/demux_probe.cpp
    src/ffmpeg/ffmpeg.cpp
    src/env_util.cpp
)
target_include_directories(demux_probe PRIVATE src)

# L2a probe: exercise the C++ Demuxer wrapper (open/info/read/seek/cancel).
add_executable(demuxer_probe
    src/demux/demuxer_probe.cpp
    src/demux/demux.cpp
    src/native_log.cpp
        src/demux/range_cache.cpp
        src/cache/block_store.cpp
    src/ffmpeg/ffmpeg.cpp
    src/env_util.cpp
)
target_include_directories(demuxer_probe PRIVATE src)

# L2c probe: range read-through cache (URL key parsing + local HTTP e2e).
add_executable(range_cache_probe
    src/demux/range_cache_probe.cpp
    src/demux/demux.cpp
    src/native_log.cpp
    src/demux/range_cache.cpp
    src/cache/block_store.cpp
    src/ffmpeg/ffmpeg.cpp
    src/env_util.cpp
)
target_include_directories(range_cache_probe PRIVATE src)
target_link_libraries(range_cache_probe PRIVATE ws2_32)

# L2b probe: headless D3D11 device creation (video support).
add_executable(d3d11_probe
    src/decode/d3d11_probe.cpp
    src/decode/d3d11_context.cpp
    src/env_util.cpp
)
target_include_directories(d3d11_probe PRIVATE src)
target_link_libraries(d3d11_probe PRIVATE d3d11 dxgi)

# L2d probe: runtime SetEnvironmentVariable(WDY_DECODE_ADAPTER) must be honored.
add_executable(adapter_env_probe
    src/decode/adapter_env_probe.cpp
    src/decode/d3d11_context.cpp
    src/env_util.cpp
)
target_include_directories(adapter_env_probe PRIVATE src)
target_link_libraries(adapter_env_probe PRIVATE d3d11 dxgi)

# L2b decode probe: demux -> D3D11VA decode -> first frame has a texture.
add_executable(decode_probe
    src/decode/decode_probe.cpp
    src/decode/d3d11va_decoder.cpp
    src/decode/d3d11_context.cpp
    src/env_util.cpp
    src/demux/demux.cpp
    src/native_log.cpp
        src/demux/range_cache.cpp
        src/cache/block_store.cpp
    src/ffmpeg/ffmpeg.cpp
)
target_include_directories(decode_probe PRIVATE src)
target_link_libraries(decode_probe PRIVATE d3d11 dxgi)

# L2c pipeline probe: DemuxWorker -> DecodeWorker -> frames, seek, stop.
add_executable(pipeline_probe
    src/pipeline_probe.cpp
    src/demux/packet_queue.cpp
    src/demux/demux.cpp
    src/native_log.cpp
        src/demux/range_cache.cpp
        src/cache/block_store.cpp
    src/decode/decode_worker.cpp
    src/decode/d3d11va_decoder.cpp
    src/decode/d3d11_context.cpp
    src/env_util.cpp
    src/ffmpeg/ffmpeg.cpp
)
target_include_directories(pipeline_probe PRIVATE src)
target_link_libraries(pipeline_probe PRIVATE d3d11 dxgi)

# Review-fix probe: software frames must not be tagged as D3D11 textures.
add_executable(soft_frame_probe
    src/soft_frame_probe.cpp
    src/decode/d3d11va_decoder.cpp
    src/decode/d3d11_context.cpp
    src/env_util.cpp
    src/demux/demux.cpp
    src/native_log.cpp
        src/demux/range_cache.cpp
        src/cache/block_store.cpp
    src/ffmpeg/ffmpeg.cpp
)
target_include_directories(soft_frame_probe PRIVATE src)
target_link_libraries(soft_frame_probe PRIVATE d3d11 dxgi)

# Pipeline leak probe: demux + decode worker open/stop cycles.
add_executable(pipeline_leak_probe src/pipeline_leak_probe.cpp
    src/demux/packet_queue.cpp src/demux/demux.cpp
    src/demux/range_cache.cpp src/cache/block_store.cpp
    src/decode/decode_worker.cpp src/decode/d3d11va_decoder.cpp
    src/decode/d3d11_context.cpp src/env_util.cpp
    src/ffmpeg/ffmpeg.cpp src/native_log.cpp)
target_include_directories(pipeline_leak_probe PRIVATE src)
target_link_libraries(pipeline_leak_probe PRIVATE d3d11 dxgi psapi)

# L6a probe: PreloadManager active/next slot + warmup (links full player).
add_executable(preload_probe
    src/preload_probe.cpp
    src/preload.cpp
    src/player.cpp
    src/ffmpeg/ffmpeg.cpp
    src/demux/demux.cpp
        src/demux/range_cache.cpp
    src/demux/packet_queue.cpp
    src/decode/d3d11_context.cpp
    src/env_util.cpp
    src/decode/d3d11va_decoder.cpp
    src/decode/decode_worker.cpp
    src/audio/audio_decoder.cpp
    src/audio/audio_sink.cpp
    src/render/shader_pipeline.cpp
    src/render/fsr_pipeline.cpp
    src/render/anime4k_chain.cpp
    src/render/d3d11_renderer.cpp
    src/render/blit_pipeline.cpp
    src/native_log.cpp
    src/blackbar/blackbar.cpp
    src/cache/block_store.cpp
)
target_include_directories(preload_probe PRIVATE src)
target_link_libraries(preload_probe PRIVATE d3d11 dxgi d3dcompiler ole32 mmdevapi)

# L6c probe: Anime4K chain compile (all 53 passes) + render one frame.
add_executable(anime4k_probe
    src/render/anime4k_probe.cpp
    src/render/anime4k_chain.cpp
    src/render/shader_pipeline.cpp
    src/decode/d3d11_context.cpp
    src/env_util.cpp
)
target_include_directories(anime4k_probe PRIVATE src)
target_link_libraries(anime4k_probe PRIVATE d3d11 dxgi d3dcompiler)

# L6b probe: FSR EASU + RCAS offscreen render + readback.
add_executable(fsr_probe
    src/render/fsr_probe.cpp
    src/render/fsr_pipeline.cpp
    src/render/shader_pipeline.cpp
    src/decode/d3d11_context.cpp
    src/env_util.cpp
)
target_include_directories(fsr_probe PRIVATE src)
target_link_libraries(fsr_probe PRIVATE d3d11 dxgi d3dcompiler)

# L5b probe: BlockStore put/has/eviction/pinned/persistence.
add_executable(block_store_probe
    src/cache/block_store_probe.cpp
    src/cache/block_store.cpp
)
target_include_directories(block_store_probe PRIVATE src)

# L5a probe: B2-Lite + luma tightening unit tests (mirrors rust blackbar tests).
add_executable(blackbar_probe
    src/blackbar/blackbar_probe.cpp
    src/blackbar/blackbar.cpp
)
target_include_directories(blackbar_probe PRIVATE src)

# L4 end-to-end probe: full C ABI drive (create/open/render/seek/pause/stop).
add_executable(e2e_probe src/e2e_probe.cpp)

# Leak probe: repeated create/open/stop/destroy cycles vs private bytes/handles.
add_executable(player_leak_probe src/player_leak_probe.cpp)
target_link_libraries(player_leak_probe PRIVATE psapi)

# Leak probe: D3D11 device / composition swapchain create-release loop.
add_executable(dxgi_leak_probe src/dxgi_leak_probe.cpp src/decode/d3d11_context.cpp src/env_util.cpp)
target_include_directories(dxgi_leak_probe PRIVATE src)
target_link_libraries(dxgi_leak_probe PRIVATE d3d11 dxgi psapi)

# L4b probe: WASAPI sink ring buffer / clock / no-device degrade.
add_executable(audio_sink_probe
    src/audio/audio_sink_probe.cpp
    src/audio/audio_sink.cpp
)
target_include_directories(audio_sink_probe PRIVATE src)
target_link_libraries(audio_sink_probe PRIVATE ole32 mmdevapi)

# L4a probe: FFmpeg audio decode -> swresample -> interleaved f32.
add_executable(audio_probe
    src/audio/audio_probe.cpp
    src/audio/audio_decoder.cpp
    src/demux/demux.cpp
    src/native_log.cpp
        src/demux/range_cache.cpp
        src/cache/block_store.cpp
    src/ffmpeg/ffmpeg.cpp
    src/env_util.cpp
)
target_include_directories(audio_probe PRIVATE src)

# L3a probe: offscreen NV12 shader render + pixel readback (BT.709 check).
add_executable(shader_probe
    src/render/shader_probe.cpp
    src/render/shader_pipeline.cpp
    src/decode/d3d11_context.cpp
    src/env_util.cpp
)
target_include_directories(shader_probe PRIVATE src)
target_link_libraries(shader_probe PRIVATE d3d11 dxgi d3dcompiler)

# L3b probe: composition swapchain renderer headless smoke.
add_executable(renderer_probe
    src/render/renderer_probe.cpp
    src/render/d3d11_renderer.cpp
    src/render/blit_pipeline.cpp
    src/native_log.cpp
    src/render/shader_pipeline.cpp
    src/render/fsr_pipeline.cpp
    src/render/anime4k_chain.cpp
    src/decode/d3d11_context.cpp
    src/env_util.cpp
)
target_include_directories(renderer_probe PRIVATE src)
target_link_libraries(renderer_probe PRIVATE d3d11 dxgi d3dcompiler)

# L3c probe: vendor VSR extension (NVIDIA RTX VSR / Intel VSR) + degradation.
add_executable(vsr_probe
    src/render/vsr_probe.cpp
    src/render/d3d11_renderer.cpp
    src/render/blit_pipeline.cpp
    src/native_log.cpp
    src/render/shader_pipeline.cpp
    src/render/fsr_pipeline.cpp
    src/render/anime4k_chain.cpp
    src/decode/d3d11_context.cpp
    src/env_util.cpp
)
target_include_directories(vsr_probe PRIVATE src)
target_link_libraries(vsr_probe PRIVATE d3d11 dxgi d3dcompiler)

# L3d probe: VSR acceptance matrix over input resolutions.
add_executable(vsr_matrix_probe
    src/render/vsr_matrix_probe.cpp
    src/render/d3d11_renderer.cpp
    src/render/blit_pipeline.cpp
    src/native_log.cpp
    src/render/shader_pipeline.cpp
    src/render/fsr_pipeline.cpp
    src/render/anime4k_chain.cpp
    src/decode/d3d11_context.cpp
    src/env_util.cpp
)
target_include_directories(vsr_matrix_probe PRIVATE src)
target_link_libraries(vsr_matrix_probe PRIVATE d3d11 dxgi d3dcompiler)

# Review-fix probe: repeated HTTP open/close must not leak connections.
add_executable(net_leak_probe
    src/net_leak_probe.cpp
    src/demux/demux.cpp
    src/native_log.cpp
        src/demux/range_cache.cpp
        src/cache/block_store.cpp
    src/ffmpeg/ffmpeg.cpp
    src/env_util.cpp
)
target_include_directories(net_leak_probe PRIVATE src)

# L1 probe: load THIS build's DLL by absolute path, call all 28 exports,
# assert return contracts and last_error length/NUL behavior.
add_executable(capi_probe src/capi_probe.cpp)

# Preload-ticket smoke probe: open_preload -> promote -> play -> suspend -> resume.
add_executable(preload_promote_probe src/preload_promote_probe.cpp)
target_link_libraries(preload_promote_probe PRIVATE psapi)

# Preload-ticket cycle probe (per-switch leak isolation).
add_executable(preload_cycle_probe src/preload_cycle_probe.cpp)
target_link_libraries(preload_cycle_probe PRIVATE psapi)

# D3D11VA-like pool release probe: when does a texture array's commit return?
add_executable(pool_release_probe src/pool_release_probe.cpp)
target_link_libraries(pool_release_probe PRIVATE d3d11 dxgi psapi)

# Decoder pool release probe: FFmpeg D3D11VA decoder alone, release + Trim.
add_executable(decoder_pool_probe
    src/decoder_pool_probe.cpp
    src/decode/d3d11va_decoder.cpp
    src/decode/d3d11_context.cpp
    src/demux/demux.cpp
    src/demux/range_cache.cpp
    src/cache/block_store.cpp
    src/native_log.cpp
    src/ffmpeg/ffmpeg.cpp
    src/env_util.cpp
)
target_include_directories(decoder_pool_probe PRIVATE src)
target_link_libraries(decoder_pool_probe PRIVATE d3d11 dxgi psapi)

# Two-page preload simulation probe (front full + back mini candidate).
add_executable(preload_twopage_probe src/preload_twopage_probe.cpp)
target_link_libraries(preload_twopage_probe PRIVATE psapi)

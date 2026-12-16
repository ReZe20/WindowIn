# windouyin-player → C++ 移植方案（L0 已完成并经 review 修正，L1 同）

基准：master 016e733，worktree `feat/player-cpp`，分支 `feat/player-cpp`。
工具链：clang-cl 22.1.3（MSVC ABI）+ VS 自带 CMake/Ninja，已实测编出 undecorated C 符号 DLL（见 `cpp/` 骨架）。

## 独立 review 修正（2026-12-14，review 会话 local-50eca347...）

一次独立审查发现 L0/L1 的 5 个问题，已全部修复并重新实测：
1. **[P1] `WDY_FFMPEG_DIR` 指向目录被当文件取了父目录** → 全路径改宽字符（`GetFileAttributesW` 区分文件/目录）+ `GetFullPathNameW` 规范绝对路径。实测目录形、DLL 文件形两种 env 都 PASS。
2. **[P1] L1 探针只解析 28 符号、只调 12 个、退出码不验返回值、用裸 DLL 名加载** → 改为绝对路径加载本次产物、28 个全调、逐项断言 Rust fallback 值、验证 `last_error` 长度查询 + NUL 截断；`EXPECT` 累计失败数决定退出码。实测 `0 contract failures`。
3. **[P2] 初始化失败不回滚、GetLastError 读太晚** → 局部 `ScopedLibrary` RAII 持句柄，失败即释放；每次 `LoadLibraryExW` 失败当场取 `GetLastError`；符号绑定 + ABI 校验全过才发布到成员。
4. **[P2] 静态析构里 `FreeLibrary`（DllMain loader-lock 风险）+ `avformat_flush` 签名 void→int + AVFormatContext/AVStream/AVIOInterruptCB 只有前置声明** → 单例故意泄漏（无析构）；签名改 int；补齐 3 个结构定义 + 12 条 `static_assert`。
5. **[P2] `last_error` 从未写入** → 每个失败桩写 "L1 stub: ... not ported yet" 文本。
6. 提交前清理：`cpp/.gitignore` 忽略 `build/`（原 23 个产物暴露）；`git status` 现只剩源码。

新增 `cpp/src/ffmpeg/demux_probe.cpp`：真正 `avformat_open_input` + `find_stream_info` + `av_read_frame` 读本地文件出一包，实测 320x240 测试片读出 75 个视频包（review 指出原 ffmpeg_probe 只查版本不算 demux 验收）。
**[x] C# P/Invoke 封送验收已补（2026-12-16，commit 609cdcd）**：`cpp/tools/pinvoke_probe`（C# console + `SetDllImportResolver`，声明与宿主 NativePlayer.cs 逐字一致）——28 个导出真实调用，覆盖 UTF-8 字符串/数组/out 参数/nuint/ulong/float/double 封送、last_error 三段语义、content-rect 往返、b2lite、cache；`L1b PINVOKE PROBE: PASS (35 checks)`。

## 第二次独立 review 修正（2026-12-14 晚，review 会话 local-50eca347...）

第二次审查实测抓出 5 个 P1/P2 + 2 个小问题，全部修复并实测：
1. **[P1] 网络连接泄漏**：`avio_open2` 的 IO 用 `avio_context_free` 释放不关底层连接 → 全改 `avio_closep`（ffmpeg.h/cpp 新增绑定 60 符号）。环回 HTTP 实测：修复前 12 次 open/close 后 12 条连接仍 ESTABLISHED；修复后 ESTABLISHED=0（只剩 TIME_WAIT 正常回收）。`net_leak_probe` 可复现。
2. **[P1] 软解帧误认成 D3D11 纹理**：`d3d11_texture()` 只查 data[0] 非空 → 加 `av_get_pix_fmt_name()=="d3d11"` 校验。FFV1/yuv420p 软解实测 3 帧、falsely tagged=0，`soft_frame_probe` 可复现。
3. **[P1] FrameQueue 淘汰旧代帧不唤醒生产者**：try_pop/front_pts 淘汰旧帧后 `cv_.notify_all()`，否则满队列生产者卡死。
4. **[P1] reopen_at 悬空 cancel 指针**：FFmpeg 在 avio_open2 时按值复制 interrupt callback+opaque；原代码打开后才换 cancel flag → 悬空。改 open_impl 加 `shared_cancel` 参数，打开前就传共享 flag。
5. **[P2] EOF 不带代次**：PacketQueue 加 eof_generation + `is_closed_for(gen)`，mark_eof(gen)，供 L4 避免旧 EOF 盖新 seek。
6. C# `NativePlayer.cs` LastError 传错 len（传 needed 应传 needed+1，否则截掉最后一字节）——改 worktree 副本（不动主仓）。
7. review 说的"字幕/数据流枚举写反"经核实是误报（media_type_of 2=Subtitle/3=Data 正确）。

## 进度

- [x] 工具链：clang-cl 编出 DLL，`dumpbin /exports` 确认 C 符号无修饰。
- [x] **L0 FFmpeg 绑定层**（`cpp/src/ffmpeg/`）：`ffmpeg_types.h`（结构体前缀 + `static_assert` 偏移锁定）+ `ffmpeg.h/.cpp`（宽字符路径 + LoadLibraryEx + 59 符号函数表 + 62/62/60 ABI 校验 + RAII 回滚）。`ffmpeg_probe` PASS；`demux_probe` 本地读包 PASS。
  - 坑1：仓库 `ffmpeg-include` 是 FFmpeg 63 头，和 DLL 的 FFmpeg 8 不匹配 → 用自己的前缀定义 + 偏移锁定，不用 vendored 头。
  - 坑2：`LoadLibrary` 必须带 `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR`，否则 `libwinpthread-1.dll` 等依赖找不到。
  - 坑3：`av_malloc`/`av_free` 从 **avutil** 取符号，不是 avformat（已和 Rust 版 59 符号逐条比对一致）。
- [x] **L1 C ABI 外壳**（`cpp/src/capi.cpp`）：28 个 `wdy_player_*` 导出（**不是之前说的 25 个，以 capi.rs 代码为准是 28 个**），全部 `extern "C"` + `try/catch(...)` 异常边界（对应 Rust `catch_unwind`）。底层 Player 用桩（返回 Rust fallback 值）。`dumpbin /exports` 确认 28 个符号无修饰且与 Rust 逐个一致；`capi_probe` 用 LoadLibrary+GetProcAddress 解析 28/28 并逐个调用不崩，等价 C# P/Invoke 加载测试 PASS。
- [x] **L2 解复用 + 解码（全部完成）**：
  - L2a Demuxer（`demux/demux.h/.cpp`）：本地+网络 headers、MediaInfo/StreamInfo、open/info/seek/read_packet/cancel。`demuxer_probe` PASS（3s/320x240/h264/30fps、75 包、seek(1.0) 后 75 包）。
  - L2b D3d11Context（`decode/d3d11_context.h/.cpp`）：video support + multithread protect + 可选 adapter。`d3d11_probe` headless PASS（默认 + iGPU 1002:15bf 都 PASS）。
  - L2b D3d11vaDecoder（`decode/d3d11va_decoder.h/.cpp`）：HEVC 172→173 归一、extra_hw_frames 按分辨率、自建模 device 包我们的 device、get_format 钩子改 frame pool、RAII、device gate。`decode_probe` PASS（h264 解出 `fmt=d3d11` 帧、texture 非空）。
  - **L2c 双工作线程**（`demux/packet_queue.h/.cpp` + `decode/decode_worker.h/.cpp`）：PacketItem RAII 传 AVPacket 所有权、PacketQueue 有界字节预算（push 阻塞/try_pop/push_front 回压/mark_eof vs close/reopen）、DemuxWorker（demux 线程 + generation + clear+reopen if seek）、FrameQueue（有界 + generation 过滤旧帧）、DecodeWorker（有界 8 命令队列 + try_send 满则返回给调用方 requeue + flush/drain/stop）。`pipeline_probe` PASS：流水线解出 10 帧、seek 到 gen1 后解出 3 帧无旧帧串入、无错误、干净 stop。
  - 坑：两个 worker 各自定义 `CommandChannel` 同名（decode include 了 demux 的）→ 改名 `DecodeCommandChannel`；`DecodeCommand` 含 move-only PacketItem 需 PacketItem 默认构造；探针里过早 break（EOF 时 decode 还没出帧）导致假 FAIL，非产品 bug。
- [x] **L3 D3D11 渲染（完成，出画正确性离屏验证，XAML 呈现待 F5）**：
  - L3a `render/shader_pipeline.h/.cpp`：NV12→BGRA pixel shader（HLSL 内嵌 + D3DCompile 运行时编译、Y=R8/UV=R8G8 plane views direct/shadow 两路、crop cbuffer、BT.709 limited→full）。`shader_probe` 离屏读回像素 PASS（白=255/黑=0/红=R255），证明像素转换正确。
  - L3b `render/d3d11_renderer.h/.cpp`：完整 D3d11Renderer（composition/HWND swapchain、video device/context、processor/enumerator、vendor 决策[默认全 vendor shader、`WDY_RENDER_PATH=vp` 回退]、shader 路径集成、VideoProcessor 回退、resize 重建 processor+output view+重放 source rect、aspect_dest_rect、set_matrix_transform、source/dest rect、present、SR 开关桩）。**共享 gate**：D3d11Context::gate 改 `shared_ptr<mutex>`，decode 和 renderer 用同一把锁串行化 immediate context。`renderer_probe` headless PASS：composition swapchain 无窗口创建、resize 800x600、full+cropped 离屏渲染无 D3D11 错误。
  - 坑：Windows `max/min` 宏 → renderer.cpp 加 `NOMINMAX`；`D3d11Renderer` 含 unique_ptr 需显式移动构造；FSR/Anime4K 暂为 stub（L6 填）。
  - **边界**：出画到 XAML `SwapChainPanel` 的最终呈现无法无窗口验证，需 C# F5 实测。
- [x] **L4 音频 + Player 主状态机（完成，端到端 DLL 真播放验证）**：
  - L4a `audio/audio_decoder.h/.cpp`：FFmpeg 音频解码 + swresample → interleaved f32（48kHz stereo）。`audio_probe` PASS（AAC 44.1k mono → 98048 样本 ≈1.02s）。
  - L4b `audio/audio_sink.h/.cpp`：**WASAPI 原生**（用户要求，非 cpal）——`IAudioClient` shared-mode F32 + `IAudioRenderClient` + 后台 render 线程泵 ring buffer，带 gain/pause/reset_clock/played_frames。`audio_sink_probe` PASS（设备存在，played 时钟推进）。无设备时 create 抛异常 → Player 优雅降级为静音（对齐 Rust）。
  - L4c `player.h/.cpp`：完整状态机（DemuxWorker+DecodeWorker+D3d11Renderer+AudioDecoder+AudioSink 装配、墙钟主时钟、seek 合并+关键帧等待+时钟锚首帧、EOF drain、held_frames 防回收、pause/resume、B2Lite accept-ignore）。`D3d11Context::clone()` 共享 device+gate 给 decoder/renderer。
  - `capi.cpp` 28 个导出从桩接上真 Player；`capi_probe` 断言更新为真语义，`e2e_probe` 端到端 PASS：LoadLibrary + 函数指针 → create/open/render_tick（6 tick 解出首帧、position 推进）/seek（position 2.12）/pause/stop/destroy。
  - 坑：Windows `max/min` 宏要 NOMINMAX；chrono time_point 减 double duration 要 time_point_cast；DemuxWorker/DecodeWorker 默认构造要 public（State 聚合）。B2Lite 裁剪聚合（L5）暂 accept-ignore；cache_* 暂桩。
- [x] **L5 黑边 + 缓存（blackbar + 块存储完成；range_cache 读穿层未接）**：
  - L5a `blackbar/blackbar.h/.cpp`：ContentRect（full/union/scale_to）+ B2LiteAccumulator（create/from_activity/from_counts/accept_frame/row_activity_pct/column_activity_pct/content_rect，16x16 网格、阈值 5%、min_frames）+ LumaPlane/tighten_content_rect/detect_content_rect_luma_max（只 union 不缩小）。`blackbar_probe` 复现 Rust 原版 9 个单测 + 1 个网格错配用例，全部 PASS。`player.cpp` 的 set_b2lite_activity/with_luma/counts 接真聚合（shadow→video 分辨率映射、luma union），C ABI 两个 accept-ignore 改为真调用；`e2e_probe` 实测 C ABI `b2lite rc=0 rect=320x80+0+80`（预期中段 band）。
  - L5b `cache/block_store.h/.cpp`：1MiB 块、256MiB 预算、64MiB/视频、FNV-1a key、LRU+priority+pinned 淘汰、`.part`→rename 原子写、行式索引持久化、reconcile/clean_pending。`block_store_probe` PASS（put/has/used_bytes/长度校验/2-block 对象/重开持久化/pinned 存活）。C ABI `cache_put/cache_has/cache_used_bytes` 接真 BlockStore（root=`%LOCALAPPDATA%\WinDouYin\video-cache-native`）。
  - [x] `demux/range_cache.rs` 的读穿 AVIO（2026-12-15 晚，commit 1f20972）：自定义 AVIOContext 回调先查 BlockStore 再网络读并回写，`range_cache_probe` L2c 冷热 e2e 通过。
- [x] **L6 Anime4K/FSR + preload（完成）**：
  - L6a `preload.h/.cpp`：PreloadManager（active/next 槽、open_active/preload_next[暂停+seek(0)+8 tick 预热首帧]/activate_next/clear）。`preload_probe` PASS（next 预热 has_frame=1）。
  - L6b `render/fsr_pipeline.h/.cpp`：FSR 1.0 EASU+RCAS（HLSL 逐字抄 Rust，D3DCompile 编译 vs/easu/rcas + sampler）。`fsr_probe` 离屏读回 PASS（EASU/RCAS 白→255）。
  - L6c `render/anime4k_shaders.h`（脚本从 anime4k_shaders.rs 生成 415KB，EFFICIENCY 13 + QUALITY 40 pass 表）+ `render/anime4k_chain.h/.cpp`（Anime4KChain 编排：NV12→RGBA、pass 循环、named binds、save/pingpong、eval_size 后缀表达式、final blit、WDY_A4K_STOP/SKIP_CLAMP/SHOW 调试门）。`anime4k_probe` PASS：53 pass 全编译 + 链渲染白→(254,253,254)。
  - Renderer 接线：`d3d11_renderer` 加 fsr_/anime4k_ 成员 + set_super_resolution（mode 0 off/1 FSR/2-3 VSR→FSR 回退/4 efficiency/5 quality）+ render_with_present 顺序 anime4k→fsr→shader→VP + render_sr（EASU→target→RCAS→swapchain rect）/render_anime4k；fsr_buffer_ 常量缓冲。
  - 全部 17 个探针绿灯。**已做（2026-12-15 晚，commit 1f20972）range_cache 读穿 AVIO**（BlockStore::get+mutex，RangeReader/create_range_avio，demux 网络接线，range_cache_probe L2c 冷热 e2e：warm hits / net_bytes=0）；**VSR 厂商扩展已做（2026-12-15 晚，commit 267e002）**：NVIDIA RTX VSR (stream ext GUID d43ce1b3…, {1,2,1}) / Intel VSR (VPE output+stream ext GUID edd1d4b9…, fn 1/0x20/0x37)、错厂商降级 FSR、vendor VSR 关 shader 走 VP、resize 重挂、vsr_probe L3c 本机 NVIDIA 实测驱动接受。**代码功能缺口已清零**（剩余：C# P/Invoke 封送回归探针 + 实测场景）。
- [x] **黑边裁剪实测 bug 修复（2026-12-15 晚，用户 F5 反馈"开启后无法播放 + CPU 高"）**：
  - 期间发现**之前所有实测跑的都是 worktree 的 Rust DLL**：worktree csproj 每次构建 `cargo build` + 拷 `rust/target/debug/windouyin_player.dll` 到输出，覆盖 C++ DLL；worker 的 Copy target 因 worktree 缺源 exe 跳过 → `d3d11-max: worker 未找到`。
  - 永久修法：csproj 加 C++ 优先逻辑（`BuildRustPlayer`/`CopyRustPlayer` 条件加 `!Exists('../cpp/build/windouyin_player.dll')`，新增 `CopyCppPlayer`）；worker 放到既有 Copy target 源位置（`tools/nvdec-worker/`、`rust/target/debug/examples/`）。
  - C++ `set_source_rect`/`set_dest_rect` 缺 D3D11 gate 锁（Rust 有）→ 加锁 + rect clamp + 相同 rect 去重。
  - **用户实测：视频/音频/黑边裁剪正常**（C++ DLL + worker，`d3d11-max` 出 rect、`tick frame True` 持续、无错误行）。

## 工作量实测（src/ 下 26 个文件，16,414 行）

| 文件 | 行数 | unsafe | 说明 / 移植难度 |
|---|---:|---:|---|
| render/anime4k_shaders.rs | 4538 | 0 | **生成的 HLSL 字符串表**，纯数据，可用脚本转成 C++ 头文件，几乎无脑力成本 |
| render/d3d11.rs | 1510 | 38 | D3D11VA 解码 + VideoProcessor/shader 出画，核心渲染，**高** |
| blackbar/d3d11_max.rs | 939 | 36 | D3D11 compute 行/列归约黑边检测，**高** |
| ffmpeg/mod.rs | 927 | 139 | 运行时加载 4 个 DLL + 函数指针表（124 处 `extern "C"`），**中高**（C++ 里最自然，几乎是逐字段翻译） |
| cache/block_store.rs | 825 | 0 | 1MiB 块存储 + LRU + 索引持久化，**中**（纯逻辑，Rust 所有权→C++ 手写内存管理） |
| demux/mod.rs | 822 | 48 | AVFormatContext 解复用 + 网络 AVIO + seek，**高** |
| player.rs | 791 | 6 | 主状态机：三线程、时钟、seek 合并、播放/暂停/换源，**最高** |
| demux/range_cache.rs | 672 | 17 | 读穿 AVIO 的 range cache，**中高** |
| render/anime4k.rs | 567 | 13 | Anime4K pass 编排，**中** |
| capi.rs | 549 | 55 | 25 个 C ABI 导出 + catch_unwind，**中**（签名直译，异常边界要重做） |
| decode/mod.rs | 546 | 53 | D3D11VA 解码器封装，**高** |
| audio/mod.rs | 481 | 30 | AAC + swresample + cpal 音频与时钟，**中高**（CPAL→WASAPI 要换） |
| demux/queue.rs | 474 | 13 | 有界 PacketQueue，**中** |
| blackbar/b2lite.rs | 438 | 0 | B2-Lite 统计累计，**中**（纯逻辑） |
| ffmpeg/types.rs | 416 | 17 | FFmpeg 结构体偏移定义，**中高**（最易出错：字段偏移写错即崩） |
| render/fsr.rs | 363 | 7 | FSR 超分，**中** |
| render/shader.rs | 332 | 10 | NV12 shader 出画，**中高** |
| decode/worker.rs | 329 | 1 | 解码线程 + FrameQueue，**中高** |
| blackbar/luma.rs | 285 | 0 | luma 收紧，**低**（纯逻辑） |
| cache/policy.rs | 223 | 0 | 缓存策略，**低** |
| context.rs | 169 | 5 | D3D11 device/context 创建 + 多线程保护，**中** |
| preload.rs | 123 | 0 | 预载槽，**低** |
| lib.rs / mod.rs ×3 | 95 | 0 | 模块声明，**可忽略** |

去掉可脚本生成的 4538 行 HLSL 和 ~95 行模块声明，**实际要手写的约 11,780 行**。

## 依赖关系（自底向上）

```
ffmpeg/types.rs (结构体偏移)
      ↓
ffmpeg/mod.rs (DLL 加载 + 函数表)
      ↓
context.rs (D3D11 device)  ──→ decode/mod.rs + decode/worker.rs (D3D11VA 解码)
      ↓                                    ↓
      ├→ demux/{queue,range_cache,mod}.rs (解复用 + 块缓存 + AVIO)
      ├→ audio/mod.rs (AAC + 时钟)
      ├→ render/{d3d11,shader,fsr,anime4k}.rs (出画)
      ├→ blackbar/{b2lite,luma,d3d11_max}.rs + cache/{block_store,policy}.rs
      ↓
player.rs (主状态机，串起以上全部)
      ↓
capi.rs (25 个 C ABI 导出) → C# NativePlayer.cs (不动)
```

## 移植难点（按风险排序）

1. **Rust 所有权/并发 → C++ 手动管理**：`Arc<Mutex<T>>`、通道、RAII 跨线程移交（PacketQueue/FrameQueue 的所有权转移）是最容易引入 use-after-free 的地方。建议 C++ 侧用 `std::shared_ptr` + `std::mutex` 一一对应，不用裸指针传所有权，先保证正确再谈性能。
2. **FFmpeg 结构体偏移**（`ffmpeg/types.rs` 416 行）：Rust 手写字段偏移访问 AVFrame/AVCodecContext/AVPacket，**任何版本错配都直接崩**。C++ 可以直接 `#include` FFmpeg 头（仓里 `ffmpeg-include/` 有），这反而是 C++ 相对 Rust 的优势——但头版本必须和 DLL 对齐（已知坑：`AV_CODEC_ID_HEVC` 头 172 vs DLL 173）。
3. **D3D11 渲染链**（`d3d11.rs` + `shader.rs` + `fsr.rs` + `anime4k.rs`，约 2772 行）：windows-rs 的 COM 调用翻成 C++ 原生 COM，代码量相当但 API 更直接。动态裁剪的 source rect、BT.709 矩阵、swapchain resize 逻辑要逐条对齐。
4. **黑边检测**（`d3d11_max.rs` 939 行）：D3D11 compute shader + 异步回读，涉及 GPU 资源生命周期，需要保留"独立 worker"的分层，不要塞进渲染器。
5. **C ABI 异常边界**：Rust 用 `catch_unwind` 保证不跨 ABI 抛异常；C++ 侧要在 25 个导出函数每个都包 `try/catch(...)`，把错误写进 `last_error`，否则 C# P/Invoke 直接崩进程。
6. **CPAL → WASAPI**：`audio/mod.rs` 的 cpal 依赖在 C++ 侧没有对应物，要换成 WASAPI（或维持一个独立的轻量音频线程），这是唯一没有直接对照的一层。

## 建议的分层顺序（每层可编译可验证）

| 层 | 内容 | 验证方式 | 预估 |
|---|---|---|---|
| L0 | FFmpeg 绑定层：`types.rs` + `ffmpeg/mod.rs` | 命令行探针加载 DLL、读版本号、demux 一个本地文件出包 | ~1340 行 |
| L1 | C ABI 外壳：25 个函数签名 + 桩 + `last_error` | C# 侧加载 DLL、逐个调用不崩 | ~550 行 |
| L2 | 解复用 + 队列 + 解码：demux/* + decode/* + context | 无窗口探针解出帧、打印 PTS/尺寸 | ~2500 行 |
| L3 | D3D11 渲染：render/d3d11 + shader + fsr | 命令行 `render_probe` 风格探针出画到离屏纹理，读回像素校验 | ~2770 行 |
| L4 | 音频 + 主状态机：audio + player | 静音 `player_smoke_probe` 风格探针跑通播放/seek/暂停 | ~1270 行 |
| L5 | 黑边 + 缓存：`blackbar/*` + `cache/*` | 离线探针比对裁剪矩形、缓存命中 | ~2450 行 |
| L6 | anime4k + preload + 收尾 | 脚本转 HLSL 表 + 功能探针 | ~700 行（含 4538 行生成数据） |

**建议从 L0 + L1 一起做**：L0 是所有层的基础且 C++ 有头文件优势（比 Rust 好搬），L1 让 DLL 早点能被 C# 加载，形成可验证的里程碑。L2/L3 是硬骨头，放后面且每层单独验证。

## 待你拍板

- 顺序是否按 L0→L1→L2→L3→L4→L5→L6？
- 音频层：换 WASAPI 原生实现，还是第一版先静音（只出画）把播放链路跑通，音频后补？
- anime4k/FSR 这类增强功能：第一版是否直接砍掉（C# 宿主侧要不要用？），只保留基础出画？

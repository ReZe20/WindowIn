# VLC 4 nightly（手动拉取）

`win-x64/` 不入库（256MB），需要时跑一次本脚本重建。

```powershell
pwsh -File third_party/vlc4/fetch.ps1                 # 默认 20261109-0426
pwsh -File third_party/vlc4/fetch.ps1 -Build 20261101-0424 -Revision <rev>
```

目录列表：<https://artifacts.videolan.org/vlc/nightly-win64/>

## 为什么不在 NuGet 上

`VideoLAN.LibVLC.Windows` 只发到 3.0.x；4.0 目前只有 nightly，且 **LibVLCSharp 3.10 的绑定不能用于 4.0**
（`libvlc_time_t` 毫秒→微秒、插件 ABI 变更、`libvlc_video_set_output_callbacks` 托管侧没有）。
主工程在 3.x 上走 `LibVLCSharp + vmem`；4.0 这条实验路径走 `tools/Vlc4Probe` 里的裸 P/Invoke。

## 和 3.x 的三处 API 差异（都踩过，别再按 3.x 写）

| 函数 | 3.x | 4.0 |
|---|---|---|
| `libvlc_media_new_path` | `(instance, path)` | **`(path)`** —— 不再要 instance；多传一个参数会让 instance 指针被当成路径读，MRL 变乱码 |
| `libvlc_media_player_new` | `(instance)` | **`(instance, cbs, cbs_opaque)`** —— 少传会让 `cbs` 拿到栈上垃圾值，`assert(cbs->version <= 0)` 当场 0xC0000005 |
| `libvlc_media_player_stop` | 有 | **没有导出**，改用 `libvlc_media_player_stop_async` |

另外 `libvlc_video_output_cfg_t` 首字段是 union（最大成员两个指针 = 16 字节），
按 4 字节 int 排会让后面整片错位，VLC 读垃圾后直接崩。

## 已验证的结论（2026-11-10，20261109-0426）

`tools/Vlc4Probe` 用 `libvlc_video_engine_d3d11` 挂输出回调播一条 720x1280：

```
set_output_callbacks(d3d11) → 1
play → 0
setup: hardware_decoding=True · 设备已建
window_cb：上报 720x1280
update_output: 720x1280 bit8 → 建纹理 BGRA8
[8s] plane 217 · current 435 · swap 217 · 中心像素 256/256 非零
```

即：VLC 把画面渲染进**我们自己 `CreateTexture2D` 的纹理**，零拷贝，纹理生命周期归应用。
`window_cb` 里不上报尺寸的话，VLC 不会建 vout（回调全零、state 停在 Paused）。

## 换台对照实验（2026-11-10）

7 条本地片（720x1280 / 960x544 / 1920x1080 混）循环，每拍播到出 8 帧就换下一条，
口径与主工程 §94 的 `vq:` 分桶一致（`<64K / 64K~1M / 1~8M / ≥8M`）。

### 模式一：每次销毁重建 player（推荐）

```
 1 | 私有 232MB · 1~8M 62MB/32 · >=8M 155MB/5
10 | 私有 316MB · 1~8M 61MB/20 · >=8M 226MB/8
20 | 私有 471MB · 1~8M 118MB/38 · >=8M 329MB/11
30 | 私有 341MB · 1~8M 113MB/31 · >=8M 197MB/9
40 | 私有 465MB · 1~8M 166MB/66 · >=8M 273MB/11
55 | 私有 487MB · 1~8M 129MB/41 · >=8M 324MB/11
```

**没有单调上移**：私有在 316~487MB 之间来回，`1~8M` 61~166MB 上下波动。
对照 MF 那边 50 条是 `1~8M` 68→271MB（单调）、私有下限 449→532（单调）——那条曲线是涨的，这条不是。

换台首帧（play → 第一帧 swap）：**平均 159ms · 中位 97ms · 最大 316ms**（本地文件，20 样本）。
比主工程「单管线」档的 400~900ms 还快。

### 模式二：复用 player 只换 media（不可用）

```
 1 | 私有 232MB · >=8M 154MB/5
10 | 私有 428MB · >=8M 384MB/12
20 | 私有 599MB · >=8M 530MB/18
30 | 私有 528MB · >=8M 436MB/16
```

`>=8M` 从 154MB 一路涨到 530MB，私有到 599MB。**复用 player 会让旧解码会话的表面留在里面**，
所以换源必须 `stop_async` + `release` 重建，不能图省事只 `set_media`。

### 结论

1. VLC 4 的输出回调路径下，反复换台**不产生 MF 那种「每换一条 +2~3MB」的单调累积**——
   我们自己的目标纹理按尺寸复用，全程只有一张；剩下的波动来自 VLC 内部解码池的进出。
2. 代价是换源必须重建 player；实测中位首帧 97ms，不是瓶颈。
3. 量级没有明显下降（316~490MB vs MF 的 440~530MB），**改变的是曲线形状而不是高度**。
   对「刷久了越占越多」这个原始诉求，这才是关键差异。


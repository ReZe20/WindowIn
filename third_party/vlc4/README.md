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

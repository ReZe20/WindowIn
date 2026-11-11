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

## 真实缓存片复验（2026-11-10，去掉「本地样片」这个前提）

上一次用的是 `~/Videos` 里那几条本地片，且输出写死 720x1280。这次换成**抖音真实片子**，
并且输出尺寸跟着每条片的真实分辨率走（`--native`），把「所有源都缩到同一尺寸」这个有利条件也去掉。

### 语料怎么来（可复现）

1. 主工程带 `WDY_AUTO_SWIPE=50` 跑一轮，`mf.log` 里 `app: Play <url>` 就是真实播放地址（`/aweme/v1/play/?video_id=…`）。
2. `curl -L -A "<浏览器 UA>" -e https://www.douyin.com/ -o rN.mp4 "<url>"`，**默认档给的是 720p**
   （16 条里 13 条 1280x720，另有 1462x720 / 720x1280 / 720x1080）。
3. 想要 1080p 就追加 `&ratio=1080p&line=0`（8 条得到 1920x1080 ×6、1080x1920、1080x1620）。
4. `python tools/Vlc4Probe/mp4size.py <目录>` 读 `tkhd` 取出真实分辨率并改名为 `<name>_WxH.mp4`，
   `--native` 就是从文件名抠这个尺寸上报给 VLC。

### 三组，各 100 次换台

| 组 | 语料 | 上报尺寸 | 私有 | `1~8M` | `≥8M` |
|---|---|---|---|---|---|
| R1 | 16 条真实片（720p 档） | 各条原生 | 141 → 320（第 35 拍起 315~325） | 48 → 71（37~78 波动） | 78 → 225/9 块后**纹丝不动** |
| R3 | 同上 | 固定 720x1280 | 140 → 305（294~309） | 47 → 62 | 77 → 222/9 |
| R2 | 8 条 `ratio=1080p` | 各条原生 | 262 → 558（435~648 波动） | 37 → 143（缓爬到 ~150） | 209 → 380（209~449 大起大落） |

**R1 vs R3 几乎一模一样** → 上次「写死 720x1280」并不是有利条件，可以把这个怀疑划掉。

### 拉长到 200 次，看会不会继续爬

| 组 | 私有 | `1~8M` | `≥8M` | 换台首帧 |
|---|---|---|---|---|
| 720p ×200 | 140 → 326，**第 35 拍之后再没上移过**（318~329 走了 165 拍） | 46 → 71，稳定 61~79 | 227~229MB / 9 块**恒定 165 拍** | 平均 103ms · 中位 95ms |
| 1080p ×200 | 433~648 来回，**无单调上移** | 38 → 203（到 145 拍后停在 180~200） | 440 → 218（**掉了 220MB**） | 平均 301ms · 中位 323ms |

1080p 那组的 `1~8M` 确实在慢慢涨（+165MB / 160 拍），但同一段里 `≥8M` **掉了 220MB**——
两块此消彼长，**私有总量是平的**。这就是「同一个池子在换尺寸档」，不是越攒越多。

### 所以真实片上的结论

1. **不涨**：200 次换台，720p 组从第 35 拍起完全平；1080p 组总量平。
   42 条唯一片跑 3 轮，**第 2、3 轮的终点只差 2MB**（见下一节）。
   对照主工程 MF（§94，433 拍）是**下限单调上移 449→532、约 0.24MB/拍**，没有平过。
2. **高度也没降**：VLC 探针 320MB（720p）/ 440~560MB（1080p），和主工程省内存档的 315~335MB 同一档。
   想靠换 VLC 4 把 300MB 变 150MB 是不成立的。
3. **换台代价**：720p 中位 95ms、1080p 中位 323ms（都是本地文件，不含网络）。
   主工程现在单管线档是 400~900ms——但那是「拆台 + 重新下载首块」，两者不可直接比。

### 两条必须说清的局限

- **这是控制台探针，不是主工程**：没有 XAML/合成层、没有封面/评论/弹幕，所以绝对数字不能和 `vq:` 直接对齐，
  能比的只有**曲线形状**（平 vs 单调爬）。
- **本地文件不是网络流**：首帧里不含下载时间，真实场景要加上首块 RTT（主工程实测 234~453ms）。

### 一条顺带的发现（与内存无关，但影响判断）

用不带 cookie 的 curl 拉 `/aweme/v1/play/?video_id=…`，16 条里 13 条是 **1280x720**。
也就是说主工程日常播的多半就是 720p 流，`mf.log` 里 `索引 … · 1920x1080` 那个数字是**信息流元数据**，不是实际码流。
真要更高清得显式带 `&ratio=1080p`。这条记在这儿，免得下次又拿元数据当码流分辨率去推解码面大小。

## 42 条唯一片 × 3 轮：饱和之后还涨不涨（2026-11-10）

上一节有个方法论漏洞：16 条片循环 200 次，从第 12 圈起内容就重复了，**「平」可能是内容重复造成的**。
所以又补了 26 条（共 42 条唯一内容，2.4GB），跑 **126 次 = 整 3 轮**，每拍采一行（`--every 1`）。

| 轮 | 私有 起→终（min/max） | `1~8M` 起→终（min/max） | `≥8M` 起→终 |
|---|---|---|---|
| 1 | 12 → 407（12/410） | 7 → 80（7/83） | 0 → 303 |
| 2 | 402 → **379**（179/402） | 74 → **84**（65/99） | 303 → 265 |
| 3 | 363 → **381**（180/411） | 86 → **86**（76/99） | 253 → 268 |

**第 2 轮和第 3 轮几乎完全重合**（终值 379 vs 381、`1~8M` 84 vs 86、`≥8M` 265 vs 268），
每轮峰值也没往上走（410 / 402 / 411）。也就是：**第一轮把池子撑开，之后就定在这条带子上，换多少条都不再涨。**

对照主工程 MF（§94，433 拍、全是新内容）：私有**下限单调上移 449→532**（0.24MB/拍），
一直没平过。这才是两者的真实差别。


---

## 装进主工程试跑（2026-11-10，第 4 套后端 `WDY_VLC4=1`）

分支 `feat/vlc4`。**默认路径一行行为都没变**：不设 `WDY_VLC4=1` 时 VLC4 的 dll 连加载都不加载
（冒烟实测 `vlc4:` 日志 0 行）。打开方式：

```bash
# 还要把「设置 → 程序 → 硬件解码」关掉：SetMode 的 software 分支才选得到第四档
WDY_VLC4=1 WDY_VLC4_DIR=<repo>/third_party/vlc4/win-x64 ./WinDouYin.exe
```

### 落地方式（没有重写舞台）

工程本来就有三套后端（`MediaPlayerElement` / libVLC 3 vmem / MF Source Reader），
`StagePlayer` 是统一门面。所以只加了第四档，业务侧 35 处 `_player.PlaybackSession` 一行未动：

| 新增/改动 | 作用 |
|---|---|
| `Controls/Vlc4/Vlc4Native.cs` | libVLC 4 的 P/Invoke 面 + 运行时定位（从程序目录往上找 `third_party/vlc4/win-x64`） |
| `Controls/Vlc4/Vlc4Playback.cs` | 第四套后端，公共面与 `VlcPlayback` 对齐；状态/时间用 200ms 轮询（4.0 删了 `event_attach`，不碰 cbs ABI） |
| `Controls/Vlc4Presenter.cs` | `SwapChainPanel` + 自建 D3D11 设备/交换链，`ISwapChainPanelNative` 挂载（GUID `63AAD0B8…`） |
| `Controls/StagePlayer.cs` | `PlaybackBackend.Vlc4` + 各 switch 分支 + `WDY_VLC4=1` 选择 |
| `Controls/MfStageControl.xaml(.cs)` | `VideoHost` 里加 `Vlc4Frame`，可见性、幕布双保险同步 |
| `WinDouYin.csproj` | `Vortice.Direct3D11 3.8.2`（纯托管 COM 绑定，无原生负载） |

Uno 档：新增的三个文件都有 `#if HAS_UNO` 空壳，共享的 `StagePlayer` 两边都能过类型检查。

### 实测：真的出画了

`window_cb` 上报 1418×909（窗口 1.25 缩放）→ `update_output` 建 BGRA8 纹理 →
`swap` 回调 5 秒内 47 帧、25 秒 897 帧（`vlc4: raw=… · 帧 N`），抓屏确认 XAML 弹幕/点赞层
正确叠在视频画面上，没有黑屏、没有 Z 序问题。**零拷贝链路在 WinUI 3 里是通的。**

### 卡死：一个真实的死锁，已修

刷到第 24 条时 UI 线程完全冻住（后台 `mem:`/`vq:` 还在写，说明只是 DispatcherQueue 停了）。

根因：换源要重建 player，而 `ClosePlayer()` **在 `lock (_gate)` 里调 `libvlc_media_player_release`**；
release 会等 vout 线程退出，vout 线程此刻正卡在 `OnSwap`/`OnSelectPlane` 的 `lock (_gate)` 上——
UI 等 vout、vout 等 UI，互等。

修法三条，缺一不可：
1. `release` / `set_pause` / `set_time` / `set_rate` / `set_volume` / `play` 全部移到**锁外**（只取句柄快照）；
2. vout 回调改用独立的 `_renderGate`，UI 线程绝不持它；
3. `Open` 里 `play` 也要在锁外（它会启动 vout，回调随时回来）。

修完同样 40 次换台**全部跑完**，无异常。

### 但内存更差了，这才是结论

省内存档、单管线、刷 40 条（与主工程 §94 同口径 `vq:` 分桶）：

| 换台 | 私有 | `1~8M` | `≥8M` |
|---|---|---|---|
| 0 | 134MB | 68MB/21 | 45MB/3 |
| 9 | 602MB | 181MB/62 | 360MB/11 |
| 21 | 613MB | 186MB/65 | 346MB/9 |
| 39 | 665MB | 167MB/62 | 405MB/13 |
| 停手 30s | **505MB** | 164MB/61 | 244MB/8 |

对照 MF（§94，同档 40 条）：私有 **446MB**、`1~8M` 约 100MB、`≥8M` 12 块。
**VLC4 在主工程里反而多占 150~250MB**——VLC 自己的 picture pool + 两枚舞台各一套
D3D11 设备/交换链，把控制台探针那 320MB 的「省」全吃回去还倒贴。

`1~8M` 确实不再单调涨（68→180 后稳住），但**总量更高且波动更大**（586~704MB 来回晃）。
所以这条路在当前架构下**不划算**：为了「不涨」付出 200MB 常驻，不如继续用 MF + 单管线。

### 顺带两条口径

- 主工程换台时那条 `HttpRangeStream` 仍在预取（VLC4 是自己直连取流），等于每条视频下两份；
  真要继续做，得让 VLC4 档跳过 MF 装载链。
- 测试期间会临时把 `UseHardwareDecoding` 改成 `False`（`SetMode` 靠它选软件后端），
  **跑完必须还原**：不还原会让默认启动直接掉进 libVLC 3 CPU 软解，看起来就像「程序卡死」。

---

## 第二轮：砍掉「双份取流」与「两套呈现层」（2026-11-11）

上一轮的结论是「VLC4 在主工程里比 MF 多占 150~250MB」。这一轮把其中两笔**可归因**的开销砍掉，
同参数（省内存档、单管线、`WDY_VLC4=1`、1500ms 一条）重测。

### 改了什么

**① VLC4 档跳过 MF 装载链**（`MfStageControl.LoadAsync`）

以前无论后端都跑 `HttpRangeStream` → `PrimeAsync` → `MediaSource.CreateFromStream`，
而 `StagePlayer.Open` 的 Vlc4 分支只用 url，产出的 `media`/`stream` 全被丢弃——**每条视频下两份**。
现在 `Backend == Vlc4` 时整段跳过：

```
load: VLC4 直通 · 跳过 MF 装载链
load: 源就绪 0ms · VLC4 直连 · https://…
```

`源就绪 0ms` 是副作用收益：原来要等首块（几百毫秒），现在直接把地址交给 libVLC。

**② D3D11 设备上移为进程共享**（`Vlc4Presenter`）

`SharedDevice` / `SharedContext` + `DeviceGate` 静态持有。两枚常驻舞台原来各建一台设备
（日志两行 `D3D11 设备已建`），现在一台。交换链仍各持一份——它必须挂到各自的 `SwapChainPanel`。

**③ 拆台释放舞台独占的交换链与目标纹理**（`Teardown` → `ReleaseTarget()` + `Vlc4Frame.Reset()`）

单管线档幕外页 `Suspend()` 后不再常驻一套交换链（2 张 BGRA8 后缓冲 + 1 张 BGRA8 目标纹理）。
`Reset()` 会记下像素尺寸，回场 `ApplySize()` 按记住的尺寸重建——否则控件折叠时
`ActualWidth == 0`，VLC 会退回 720×1280 兜底，`Present` 尺寸不匹配丢帧。

### 实测（同一窗口 968×909）

| 组 | 峰值 | 静置 60s | 尾 `1~8M` | 尾 `≥8M` | 起播次数 |
|---|---|---|---|---|---|
| 原版 | 722MB | 537MB | 182 / 69 | 247 / 7 | 37 |
| 改进-1 | 532MB | 390MB | 167 / 75 | 134 / 5 | 26 |
| 改进-2 | 614MB | **416MB** | 162 / 65 | 174 / 7 | 39 |

起播次数不同会带内容差异，取与原版最接近的**改进-2**（39 vs 37）：

- **静置 −121MB（−22.5%）**，**峰值 −108MB（−15%）**；
- `1~8M` 桶 −20MB，`≥8M` 桶 −73MB（后者部分来自内容差异，也说明不跑 MF 装载链后
  MF 平台那侧的常驻资源跟着消失）；
- 设备建立 2 次 → 1 次，拆台释放 39 次（每次换台都还一套交换链）。

另跑 150 条（实际重装 106 次，1200ms 一条）：峰值 565MB，**静置稳定在 368MB**，
最后 4 拍完全不动（`1~8M` 119/42、`≥8M` 155/7），没有单调上移。

### 仍然没解决

- `≥8M` 那 150~250MB 解码会话面还在——DPB 与驱动侧分配动不了（§96）；
- 上屏仍是 BGRA8 + `CopyResource`，比 NV12 多一层拷贝；要再降得让 VLC 直接画到交换链后缓冲，
  省掉那张目标纹理与每次全屏拷贝（有丢帧风险，本轮没做）；
- 与 MF 的对比只在「同窗口、同参数」下成立；跨窗口/跨内容的绝对值不可直接比。

---

## 第三轮：VLC 直画交换链后缓冲（2026-11-11）

上一轮末尾留的那一条「有丢帧风险，本轮没做」的刀，这一轮做了。

### 改了什么

**VLC 画进后缓冲，不再画进中间纹理**（`Vlc4Presenter` + `Vlc4Playback`）

以前 `update_output` 里自己 `CreateTexture2D` 一张 BGRA8（968×909 ≈ 3.4MB），
`select_plane` 把它的 RTV 交给 VLC，`swap` 时再 `CopyResource` 到后缓冲 —— **每帧一次全屏拷贝**。

现在 `update_output` 直接 `swapChain.GetBuffer(0)` 拿后缓冲、建 RTV 交出去，
`swap` 只 `Present`。D3D11 翻转模型下 `GetBuffer(0)` 始终是同一个对象，所以按尺寸缓存一次即可：

```
vlc4: 直画目标 = 交换链后缓冲 968x909
vlc4: 直画 968x909
```

三条实现约束（改之前先读）：

1. **交换链只能在 UI 线程建**。`TryAcquireDirectTarget` 跑在 VLC 的 vout 线程上，
   跨线程 `ISwapChainPanelNative::SetSwapChain` 碰的是 XAML 对象的公寓亲和性；
   后缓冲回调里发现交换链不存在时**退回拷贝模式**，不现场造一个。
2. **`ResizeBuffers` 前必须还掉后缓冲与 RTV**（我们这份 + RTV 里那份），否则 DXGI 直接
   `E_INVALIDARG`；若 VLC 还攥着旧 RTV，这次 resize 会失败并记日志，下一次 `update_output` 再试。
3. **Present 前解绑 OM**：后缓冲还挂在 OM 上就 Present，D3D11 会退化成拷贝式提交而不是翻页。
   VLC 每帧自己绑目标（`select_plane` → OM），解开是安全的。

`WDY_VLC4_DIRECT=0` 退回拷贝模式，用于 A/B。

### 怎么证明「真出画、而且在动」

无人值守时抓屏拿不到（锁屏只有 PIN 界面、`PrintWindow` 对 DirectComposition 窗口全黑），
所以加了一枚**后缓冲探针**（`WDY_VLC4_PROBE=1`）：在第 30、150 帧各把中心 160×160
拷到 STAGING 纹理读回来，报平均亮度与方差。

单条播放 20 秒（同一 player）：

```
vlc4: 后缓冲(第30帧)探针  亮度 66.2  · 方差 3634 · 160x160@(404,372)
vlc4: 后缓冲(第150帧)探针 亮度 118.5 · 方差 612  · 160x160@(404,372)
vlc4: raw=2 · 帧 137 · 位置 4.6s     → 帧 299 · 9.9s → 帧 456 · 15.2s（≈31fps）
```

两帧亮度差 52、方差差 3000 —— 不是冻帧；帧号连涨说明 swap 在跑。

### 实测（同窗口 968×909、省内存档、单管线、40 条 × 1500ms）

| 组 | 终点 vq 私有 | `1~8M` | `≥8M` | 目标纹理创建 | 静置 35s |
|---|---|---|---|---|---|
| 拷贝（`WDY_VLC4_DIRECT=0`） | 450MB | 143MB / 60 | 237MB / 8 | 38 次 | 417~445MB |
| 直画（默认） | **438MB** | **121MB / 48** | 242MB / 10 | **0 次** | 426~447MB |

- 直画命中 38/38，零回退、零 `PresentDirect 抛了`、零 `交换链改尺寸`；
- 省下来的就是每舞台一张目标纹理（≈3.4MB × 2 舞台）＋ 每帧一次全屏 `CopyResource`（1080p60 约 500MB/s 显存带宽）；
- 终点差 12MB 里有内容差异成分（两组 feed 不同），静置两段基本重合——
  **换台累积的那笔（`≥8M` 解码面）一点没动**，这轮省的不是它。

### 下一刀

`≥8M` 那 240MB 仍是硬解 DPB/驱动侧分配，改不动。真要再往下压只能
「限制解码分辨率」或「让 VLC 直接吃 NV12 交换链」（`DXGI_FORMAT_NV12` + 视频处理器），
后者会丢掉「RTV 直给」这条最简单的路，收益是每帧再省一次 YUV→BGRA 转换。

### 补记一：播放中改窗口尺寸（直画模式最险的那条路）

直画把「后缓冲的 RTV」交给了 VLC，改窗口要 `ResizeBuffers`，而 DXGI 要求**所有引用先还回来**——
VLC 手里那份如果还攥着，`ResizeBuffers` 会直接 `E_INVALIDARG`。这条路径实测过：

```
16:31:16.616 vlc4: 交换链改尺寸 1058x1104
16:31:16.623 vlc4: 直画目标 = 交换链后缓冲 1058x1104
16:31:19.127 vlc4: 交换链改尺寸 808x904
16:31:19.464 vlc4: 后缓冲(第150帧)探针 亮度 125.8 · 方差 7598
16:31:24.034 vlc4: raw=2 · 帧 288 · 位置 9.5s
```

`SetWindowPos` 在播放中连改 4 次尺寸（1000x800 / 1320x940 / 1120x780 / 1440x1000），
每次都 `ResizeBuffers` 成功、重新取到后缓冲 RTV、帧号继续涨（128 → 288 → 446），
零 `交换链出错`、零 `PresentDirect 抛了`。VLC 在 `update_output` 阶段确实已经放掉了旧视图，
所以「失败只记日志、下次再试」那条兜底没被触发过。

### 补记二：NV12 交换链走不通（有实测，不是猜）

上一节写的「让 VLC 直接吃 NV12 交换链」这条路，**在 SwapChainPanel 上从形态上就不成立**。
`CreateSwapChainForComposition` 只认 DComp 能合成的格式，实测（同一台 RTX 4060 Laptop）：

| 格式 | 结果 |
|---|---|
| `B8G8R8A8_UNorm` | OK |
| `NV12` | `DXGI_ERROR_INVALID_CALL` |
| `P010` | `DXGI_ERROR_INVALID_CALL` |
| `YUY2` | `DXGI_ERROR_INVALID_CALL` |

也就是说：想省「YUV→BGRA」那一步，只能自己开 VideoProcessor 把 NV12 转成 BGRA 再画到后缓冲——
而 VideoProcessor 的 blit 与 VLC 内部那次转换是同一笔钱，**一点没省**。
BGRA8 直画后缓冲，就是这条架构的地板。

### 补记三：150 条长跑（1200ms 一条）

`直画` 命中 118 次、零 `PresentDirect 抛了`、零 `交换链出错`；`1~8M` 80 → 150MB 后在
100 条附近止住，`≥8M` 随内容在 195~287MB 之间摆。换台段终点 529MB，静置 40 秒回到 471~485MB。

注意：**这一轮的绝对值不能和上一轮 150 条的「368MB」直接比**——两次 feed 不同，
`≥8M` 桶相差 124MB（那 7~10 块就是硬解 DPB，跟视频分辨率走）。同内容对比只能用
`Vlc4Probe` 那种「42 条唯一内容跑 3 轮」的口径。

---

## 第四轮：Uno 档能不能推到 VLC 4？——能，vmem 还在（2026-11-11）

Uno 档现在走 **LibVLCSharp（3.10）+ vmem**，Windows 档走**自写 P/Invoke（4.0）+ D3D11 输出回调**，
两套 ABI 不能同源。要统一，第一个问题是：**VLC 4 还认不认老的 vmem 回调**。

### 先看导出表

```
libvlc_video_set_callbacks          导出（1 处）
libvlc_video_set_format_callbacks   导出（1 处）
libvlc_video_set_output_callbacks   导出（1 处）
```

导出不等于能用，所以又写了个 headless 探针（`vmemtest`，不建窗口）跑真片：

```
libvlc 4.0.0-dev Otto Chriek
set_callbacks rc=0 · play rc=0
format: 640x360 chroma=RV32 pitch=2560
  t=1.0s 状态=2 帧=32  …  t=6.0s 状态=2 帧=183
结论：帧=183 尺寸=640x360 pitch=2560
```

**183 帧 / 6 秒 ≈ 30fps，format → lock → unlock → display 全链路通。**
所以 Uno 档不需要 GL 上下文，继续用「CPU 帧 → Skia」那条路就能上 VLC 4。

### 已经落地的地基

`Vlc4Native` 去掉 `#if !HAS_UNO`，改成三个平台共用：

- `EnsureLoaded` 按平台找 `libvlc.dll` / `libvlc.so`（含 soname `libvlc.so.12`）/ `libvlc.dylib`，
  目录认 `third_party/vlc4/{win-x64,linux-x64,linux-arm64,osx-x64,osx-arm64}`；
- `NativeLibrary.SetDllImportResolver` 把已加载的句柄喂给 `DllImport("libvlc")`——
  否则发行包只有 soname，`libvlc.so` 这个名字根本不存在；
- Win32 那三枚（`CoInitializeEx` / `CreateMutexW` / `CloseHandle`）收进 `#if WINDOWS`；
- 补上 vmem 的四枚回调绑定。

两档 `dotnet build` 都是 0 错误，**Windows 行为一行没变**。

### 还没做的（下一步）

Uno 侧的 `Vlc4FrameHost : SKCanvasElement, IFrameHost`。两条路：

1. **把 `Vlc4Playback` 抬成跨平台**（推荐）：它已经有轮询、时间刻度自校准、
   换源重建 player、音量/速率/seek 那一整套；把 `Vlc4Presenter` 换成接口
   （D3D11 直画 / vmem 两个实现），Uno 侧只写一个 vmem sink + SKBitmap。
2. **照着 `VlcFrameHost` 另写一份**：快，但播放控制逻辑要复制一遍，
   以后两边改参数容易对不齐——正是注释里踩过的那类账。

没在 Linux 上实机跑过（本机只有 Windows），所以这一步停在"两档都编得过"。

### 附：vmem 与 D3D11 直画的 CPU 对比（同一条片、同一台机、都开硬解）

探针加了 CPU 列（`TotalProcessorTime` 差分 ÷ 墙钟，100% = 一个核）：

| 路径 | 尺寸/帧率 | 8 秒均值 | 折一个核 |
|---|---|---|---|
| vmem（Uno 档走这条） | 720×1282 @30 | **25.1%** | 0.25 核 |
| D3D11 直画（Windows 档） | 同片 | **7.3%** | 0.07 核 |

差约 18 个百分点（3.4×）。这 18 个点就是 **硬解回读 + YUV→RGBA 转换 + 一次全内存拷贝**，
Windows 那条这三样都不做（帧从来不出显存）。

注意：探针不渲染，Uno 真正跑起来还要加上 Skia 每帧上传纹理与合成，实测只会更高；
像素数翻倍（1080p）大约 ×2.2，4K 大约 ×9——4K30 基本会顶满一个核。

### 附二：让 VLC 出 YUV 能省多少（实测）

同一台机、同一条片（720×1282@30）、同样把帧交给宿主，只改 vmem 的 chroma：

| chroma | 每帧字节 | 8 秒 CPU | 相对 |
|---|---|---|---|
| `RV32`（RGBA，现状） | 3.69MB | **24.4%** | — |
| `I420`（YUV 4:2:0 三平面） | 1.38MB | **11.7%** | **省一半** |
| `NV12`（两平面） | — | **0 帧** | vmem 不认这个 fourcc |

两个结论：

1. **NV12 在 vmem 上走不通**——`libvlc_video_set_format_callbacks` 里写 `NV12`，format 回调
   根本不触发，player 停在 Paused、0 帧。要 YUV 就用 `I420`。
2. 省下来的一半来自两处：每帧少拷 2.3MB，以及 VLC 不再做 YUV→RGBA。
   但**这半份省下来的，Skia 那边得自己花回去**——`SKBitmap` 只吃 RGB，拿到 I420 还得转；
   除非用 `SKRuntimeEffect`（SkSL）写个三平面 YUV→RGB 的着色器直接画，
   否则 CPU 又回到 24% 那一档。

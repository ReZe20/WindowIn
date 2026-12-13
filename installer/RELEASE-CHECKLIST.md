# 发布清单（LGPL 合规）

安装包内的 `licenses\NOTICE.txt` 指向**与本安装包同一个 GitHub Release 页面**的
源码资产，所以每次发版都必须把下面两样挂到该 release 上，缺一不可：

| 资产 | 来源 | 校验 |
|---|---|---|
| `WinDouYin-<版本>-setup-x64.exe` | `installer\output\` | 发布前 `sha256sum` 记进发布说明 |
| `ffmpeg_8.1.2.orig.tar.xz` | 缓存的副本（见下） | `464beb5e7bf0c311e68b45ae2f04e9cc2af88851abb4082231742a74d97b524c` |

## 源码 tarball 的本地副本

文件名与哈希已核对，副本在：

`C:\Users\lijun\AppData\Local\hermes\cache\scratch\ffmpeg_8.1.2.orig.tar.xz`

（11,710,924 B，SHA-256 与上表一致；scratch 会按 24 小时清理，长期留用请
复制到本目录或 release 草稿里。）

上游地址：`https://mirrors.tuna.tsinghua.edu.cn/debian/pool/main/f/ffmpeg/ffmpeg_8.1.2.orig.tar.xz`

## 版本对应规则

- FFmpeg 版本或编译参数一变 → 重新下载对应 tarball、重算哈希、改 NOTICE 两处
  （文件名与哈希），并重编安装包；旧 release 保留，别删旧版源码资产。
- mpv 已从发布包摘除，但 NOTICE 第 4 节仍记了它的源码出处和两份补丁路径；
  若将来 mpv 重新进包，同样要把对应 tarball 挂到 release 上。

## 注意

- NOTICE 的首选链接是公开仓 `ReZe20/WinDouYin` 的 releases，不是私有开发仓；
  安装包面向公众，源码也必须放在公众能到的地方。
- 这一步只是「同站提供源码」；若以后安装包大量从网盘/群等非 GitHub 渠道分发，
  再考虑把 tarball 直接塞进安装包（体积约 41.7 MiB → 53 MiB）。

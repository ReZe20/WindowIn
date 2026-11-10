# 拉 VLC 4 nightly 到 third_party/vlc4/win-x64（该目录不入库，256MB）。
# 目录列表：https://artifacts.videolan.org/vlc/nightly-win64/
param(
    [string]$Build = "20261109-0426",
    [string]$Revision = "978212a4",
    [switch]$KeepZip
)

$ErrorActionPreference = "Stop"

$dest = Join-Path $PSScriptRoot "win-x64"
$zip = Join-Path $env:TEMP "vlc4-$Build.zip"
$url = "https://artifacts.videolan.org/vlc/nightly-win64/$Build/vlc-4.0.0-dev-win64-$Revision.zip"

Write-Host "下载 $url"
Invoke-WebRequest -Uri $url -OutFile $zip -UseBasicParsing

Write-Host "解压到 $dest"
if (Test-Path $dest) { Remove-Item -Recurse -Force $dest }
$tmp = Join-Path $env:TEMP "vlc4-unpack-$Build"
if (Test-Path $tmp) { Remove-Item -Recurse -Force $tmp }
Expand-Archive -Path $zip -DestinationPath $tmp -Force

# 压缩包里是单层目录 vlc-4.0.0-dev/，摊平成 win-x64/
$inner = Get-ChildItem $tmp -Directory | Select-Object -First 1
if (-not $inner) { throw "压缩包里没有目录，结构可能变了" }
Move-Item $inner.FullName $dest

Remove-Item -Recurse -Force $tmp
if (-not $KeepZip) { Remove-Item -Force $zip }

Write-Host "完成：$dest"
Write-Host "验证：dotnet run --project tools/Vlc4Probe -- <视频路径> 8"

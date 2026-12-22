$ErrorActionPreference = 'Stop'
$bindings = Get-Content -Raw -Encoding UTF8 "$PSScriptRoot/../WinDouYin/Controls/NativePlayer.cs"
$required = [regex]::Matches($bindings, '\bextern\s+\w+\s+(wdy_\w+)\s*\(')
$exports = dumpbin.exe /nologo /exports "$PSScriptRoot/build/windouyin_player.dll"
if ($LASTEXITCODE -ne 0 -or !$required.Count) { throw 'Unable to inspect native player ABI' }
$names = [regex]::Matches(($exports -join "\n"), '\bwdy_\w+\b').Value
foreach ($match in $required) {
    $name = $match.Groups[1].Value
    if ($names -cnotcontains $name) { throw "Missing player export $name" }
}
Write-Host "Verified $($required.Count) native player exports"

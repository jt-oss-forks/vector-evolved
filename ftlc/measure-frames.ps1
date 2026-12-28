#requires -Version 7.4
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
Set-Location -LiteralPath $root
. "$PSScriptRoot\clang-env.ps1"
$ft = "$root\out\tools\ftlc-0.5.0\ftlc.exe"
$out = "$root\out\bench\frames"
New-Item -ItemType Directory -Force $out | Out-Null
$common = @('-O3','-std=c++23','-march=native','-Iftlc/compat','-Isrc','ftlc/measure-frames.cpp','src/motion_smoothing.cpp')
& $ft @common -DVE_TEST_FTLC -j 10 -o "$out\ftlc.exe"
if ($LASTEXITCODE) { throw 'FTLC compile failed' }
& clang++ @common -DNOMINMAX -o "$out\clang.exe"
if ($LASTEXITCODE) { throw 'Clang compile failed' }
$hash = $null
$results = foreach ($i in 0..7) {
    $order = 'clang','ftlc'
    if ($i % 2) { [array]::Reverse($order) }
    foreach ($name in $order) {
        $line = & "$out\$name.exe"
        if ($LASTEXITCODE -or $line -notmatch '^(\d+) (\d+)$') { throw "$name failed ($LASTEXITCODE)" }
        if (!$hash) { $hash = $Matches[2] }
        if ($hash -ne $Matches[2]) { throw 'Mismatched draw checksum' }
        if ($i) { [pscustomobject]@{Compiler=$name; Ms=([int64]$Matches[1]/1000); Checksum=$hash} }
    }
}
$results | Export-Csv "$out\frames.csv"
$results | Group-Object Compiler | ForEach-Object {
    Write-Host "$($_.Name) median $(@($_.Group.Ms | Sort-Object)[3]) ms, checksum $hash"
}

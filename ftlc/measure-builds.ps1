#requires -Version 7.4
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
Set-Location -LiteralPath $root
. "$PSScriptRoot\clang-env.ps1"

# Isolate edits and object files. Use the same SDK, compiler and parallelism for both hosts.
$ft = "$root\out\tools\ftlc-0.5.0\ftlc.exe"
$sdk = "$root\sdk\win-amd64" -replace '\\','/'
$work = "$root\out\bench\build-$(Get-Date -Format yyyyMMdd-HHmmssfff)"
$source = "$work\source"
New-Item -ItemType Directory -Path $source | Out-Null
foreach ($file in 'CMakeLists.txt','CMakePresets.json','src','game-code','packaging','third_party','ftlc') {
    Copy-Item -LiteralPath "$root\$file" -Destination $source -Recurse
}
Set-Location -LiteralPath $source
$rows = [Collections.Generic.List[object]]::new()
function Measure-VectorBuild($Variant, $Action, [scriptblock]$Command) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    & $Command *>> "$work\$Variant.log"
    $ms = [math]::Round($clock.Elapsed.TotalMilliseconds, 2)
    if ($LASTEXITCODE) { throw "Build failed, see $work\$Variant.log" }
    $rows.Add([pscustomobject]@{Variant=$Variant; Action=$Action; Milliseconds=$ms})
    $rows | Export-Csv "$work\builds.csv"
    Write-Host "$Variant $Action $ms ms"
}
function New-VectorExecutable([string[]]$Options) {
    & $ft -std=c++23 -O3 -march=native -j 10 @Options -I ftlc/compat -I src ftlc/entry.cpp src/motion_smoothing.cpp -o "$work\ftlc\Release\vector_evolved.exe"
    if ($LASTEXITCODE) { throw 'FTLC failed' }
}
$motion = "$source\src\motion_smoothing.cpp"
$original = [IO.File]::ReadAllText($motion)
foreach ($variant in 'legacy','ftlc') {
    [IO.File]::WriteAllText($motion, $original)
    $isFtlc = $variant -eq 'ftlc'
    $build = "$work\$variant"
    cmake --preset win-amd64 -B $build "-Drexglue_DIR=$sdk/lib/cmake/rexglue" -DCMAKE_CONFIGURATION_TYPES=Release -DCMAKE_DEFAULT_CONFIGS=Release -DCMAKE_DEFAULT_BUILD_TYPE=Release "-DVE_FTLC_HOST=$isFtlc" *> "$work\$variant.log"
    if ($LASTEXITCODE) { throw "Configure failed, see $work\$variant.log" }
    Measure-VectorBuild $variant clean {
        cmake --build $build --target vector_evolved --config Release --parallel 10
        if ($LASTEXITCODE) { throw "CMake build failed, see $build.log" }
        if ($isFtlc) { New-VectorExecutable @('--cache=off') }
    }
    foreach ($i in 1..5) {
        # Vary a real value so no edit is a cache hit from the previous build.
        $edited = $original.Replace('kFarthest = 60.0f', "kFarthest = $($i+60).0f")
        if ($edited -eq $original) { throw 'Motion constant changed upstream' }
        [IO.File]::WriteAllText($motion,$edited)
        Measure-VectorBuild $variant edit {
            if ($isFtlc) { New-VectorExecutable @('--cache=off') }
            else { cmake --build $build --target vector_evolved --config Release --parallel 10 }
        }
    }
}
Measure-VectorBuild ftlc prime { New-VectorExecutable @('--cache') }
foreach ($i in 1..5) {
    [IO.File]::WriteAllText($motion,$original.Replace('kFarthest = 60.0f', "kFarthest = $($i+70).0f"))
    Measure-VectorBuild ftlc cachedEdit { New-VectorExecutable @('--cache') }
    Measure-VectorBuild ftlc unchanged { New-VectorExecutable @('--cache') }
}
Write-Host "Timings in $work\builds.csv"

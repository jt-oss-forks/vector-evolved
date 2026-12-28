#requires -Version 7.4
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
Set-Location -LiteralPath $root
. "$PSScriptRoot\clang-env.ps1"
$build = "$root\out\build\ftlc"
$sdk = "$root\sdk\win-amd64" -replace '\\','/'
cmake --preset win-amd64 -B $build "-Drexglue_DIR=$sdk/lib/cmake/rexglue" -DCMAKE_CONFIGURATION_TYPES=Release -DCMAKE_DEFAULT_CONFIGS=Release -DCMAKE_DEFAULT_BUILD_TYPE=Release -DVE_FTLC_HOST=ON -DGW2_VERSION_ADDITION=-ftlc
if ($LASTEXITCODE) { throw 'CMake configuration failed' }
cmake --build $build --config Release
if ($LASTEXITCODE) { throw 'The FTLC host DLL build failed' }
Copy-Item -LiteralPath "$root\recomplauncher.json","$root\packaging\steam-background.jpg" -Destination "$build\Release"

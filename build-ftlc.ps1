#requires -Version 7.4
[CmdletBinding()]
param([switch]$Fast, [switch]$Launch, [switch]$Prepare, [string]$Game)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$ft = "$root\out\tools\ftlc-0.5.0\ftlc.exe"
$build = "$root\out\build\ftlc"
$out = "$build\Release"
$exe = "$out\vector_evolved.exe"
if (!(Test-Path $ft)) { & "$root\tools\install-ftlc.ps1" }
if ((Get-FileHash $ft).Hash -ne '0e2406e44de958ac436d576a3140c5f845f7d0355f3431c5883d1c74a9378794') { throw 'Unexpected FTLC version' }
if (Get-Process vector_evolved -ErrorAction SilentlyContinue | Where-Object Path -eq $exe) { throw 'Close the FTLC build first' }
if (!$Fast) {
    if (!(Test-Path "$root\sdk\win-amd64\bin\rexglue.exe")) { throw 'Run .\build-and-deploy.ps1 -BuildOnly first' }
    # Keep all environment changes in a child shell.
    & "$PSHOME\pwsh.exe" -NoProfile -File "$root\ftlc\build-host.ps1"
    if ($LASTEXITCODE) { throw 'Clang host build failed' }
}
if (!(Test-Path "$out\vector_host.dll")) { throw 'Omit -Fast to build the host first' }
$clock = [Diagnostics.Stopwatch]::StartNew()
& $ft -std=c++23 --cache=off -O3 -march=native -j 10 -I "$root\ftlc\compat" -I "$root\src" "$root\ftlc\entry.cpp" "$root\src\motion_smoothing.cpp" -o $exe
if ($LASTEXITCODE) { throw 'FTLC compile failed' }
Write-Host "FTLC compile and link took $($clock.ElapsedMilliseconds) ms"
$test = Start-Process $exe -WorkingDirectory $out -WindowStyle Hidden -PassThru -Environment @{VE_TEST_FTLC_MOTION='1'}
if (!$test.WaitForExit(15000) -or $test.ExitCode -ne 0) { throw "FTLC frame test failed ($($test.ExitCode))" }
Write-Host "FTLC step, motion and restore test passed. Output in $out"
if ($Launch -or $Prepare) {
    if (!$Game) {
        $install = git -C $root config --get vectorEvolved.installDir
        $Game = Join-Path (Split-Path $install -Parent) 'Game\Geometry Wars 2'
    }
    $Game = (Get-Item -LiteralPath $Game).FullName
    $arg = '--title.game_root="' + $Game + '"'
    $proc = Start-Process $exe -WorkingDirectory $out -ArgumentList '--setup',$arg -WindowStyle Hidden -Wait -PassThru -RedirectStandardOutput "$build\setup.log" -RedirectStandardError "$build\setup.err"
    if ($proc.ExitCode) { throw "Setup failed. See $build\setup.err and setup.log" }
    Get-Content "$build\setup.log" -Tail 1
    if ($Launch) { Start-Process $exe -WorkingDirectory $out -ArgumentList $arg }
}

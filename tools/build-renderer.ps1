#requires -Version 7.4
# Keep the SDK reference checkout clean. Patch an ignored copy once.
param([Parameter(Mandatory)][string]$Source)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$pin = (Select-String -LiteralPath "$PSScriptRoot\build-sdk.ps1" -Pattern "^\x24commit = '([0-9a-f]{40})'").Matches[0].Groups[1].Value
if (!$pin -or (git -C $Source rev-parse HEAD) -ne $pin) { throw "Expected SDK $pin in $Source" }
if ((git -C $Source status --porcelain --ignore-submodules=none) -or $LASTEXITCODE) { throw 'The reference SDK must be clean' }
if ((git -C $Source submodule status --recursive | Where-Object {$_ -notmatch '^ '}) -or $LASTEXITCODE) { throw 'Check the SDK submodules' }
$patches = Get-ChildItem "$root\gpu\sdk-changes\*.patch" | Sort-Object Name
$stamp = "$pin " + (($patches | Get-FileHash).Hash -join ' ')
$relative = 'build-sdk/s'
$work = Join-Path $root $relative
$marker = "$work\.snapshot"
if ((Test-Path $marker) -and (Get-Content $marker -Raw).Trim() -ne $stamp) {
    # Reuse the original cache if a trial is reverted. Never patch a dirty snapshot.
    $key = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($stamp)))
    $relative = 'build-sdk/s-' + $key.Substring(0,12)
    $work = Join-Path $root $relative
    $marker = "$work\.snapshot"
    if ((Test-Path $marker) -and (Get-Content $marker -Raw).Trim() -ne $stamp) { throw "Check $marker" }
}
if (!(Test-Path $marker)) {
    if (Test-Path $work) { throw "Incomplete snapshot. Check and rename $work before retrying." }
    $PSNativeCommandUseErrorActionPreference = $false
    robocopy $Source $work /E /XJ /R:1 /W:1 /MT:8 /XD .git out /XF .git /NFL /NDL /NJH /NJS /NP
    if ($LASTEXITCODE -ge 8) { throw 'SDK copy failed' }
    foreach ($patch in $patches) {
        git -C $root apply --ignore-whitespace "--directory=$relative" $patch.FullName
        if ($LASTEXITCODE) { throw "Failed to apply $($patch.Name)" }
    }
    Set-Content -LiteralPath $marker -Value $stamp
}
# The SDK's CMake check expects .git files. We verified the revisions above.
$thirdParty = "$work\thirdparty\CMakeLists.txt"
$definition = Get-Content $thirdParty -Raw
if ($definition.Contains('/${submodule}/.git')) {
    $definition.Replace('/${submodule}/.git','/${submodule}') | Set-Content $thirdParty -NoNewline
}
Copy-Item "$root\gpu\*.cpp", "$root\gpu\*.h" "$work\src\gpu\xenos\vulkan\"
$vs = & "$([Environment]::GetFolderPath('ProgramFilesX86'))\Microsoft Visual Studio\Installer\vswhere.exe" -latest -prerelease -products * -property installationPath
$env:PATH = @(
    "$root\build-sdk\llvm\bin"
    'C:\Program Files\CMake\bin'
    'C:\Program Files\Python311'
    (Split-Path (Get-Command git.exe).Source)
    $PSHOME
    "$env:SystemRoot\System32"
    "$env:SystemRoot"
    "$env:SystemRoot\System32\WindowsPowerShell\v1.0"
) -join ';'
& "$vs\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64 -SkipAutomaticLocation | Out-Null
$env:PATH = "$root\build-sdk\llvm\bin;$vs\VC\Tools\Llvm\x64\bin;C:\Program Files\Python311;$env:PATH"
$install = "$root\sdk\win-amd64" -replace '\\', '/'
Push-Location $work
try {
    $archiver = (Get-Command llvm-ar.exe).Source -replace '\\', '/'
    $ranlib = (Get-Command llvm-ranlib.exe).Source -replace '\\', '/'
    cmake --preset win-amd64 "-DCMAKE_AR=$archiver" "-DCMAKE_RANLIB=$ranlib" -DREXGLUE_BUILD_TESTS=OFF "-DCMAKE_C_FLAGS=-march=x86-64-v2 -ffile-prefix-map=$($work -replace '\\', '/')=." '-DCMAKE_CONFIGURATION_TYPES=Release' '-DCMAKE_DEFAULT_CONFIGS=Release' '-DCMAKE_DEFAULT_BUILD_TYPE=Release' "-DCMAKE_INSTALL_PREFIX=$install"
    if ($LASTEXITCODE) { throw 'SDK configuration failed' }
    cmake --build out/build/win-amd64 --config Release
    if ($LASTEXITCODE) { throw 'SDK build failed' }
    cmake --install out/build/win-amd64 --config Release | Out-Null
    if ($LASTEXITCODE) { throw 'SDK install failed' }
} finally { Pop-Location }

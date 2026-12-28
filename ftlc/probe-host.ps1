#requires -Version 7.4
# Compile diagnostics only. The overlay is not an ABI implementation.
[CmdletBinding()]
param([switch]$ScanSdk, [string]$MingwInclude)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$ft = "$repo\out\tools\ftlc-0.5.0\ftlc.exe"
if (!(Test-Path $ft)) { & "$repo\tools\install-ftlc.ps1" }
if (!$MingwInclude) {
    $gcc = (Get-Command gcc.exe).Source
    $MingwInclude = Join-Path (Split-Path (Split-Path $gcc)) 'x86_64-w64-mingw32\include'
}
if (!(Test-Path "$MingwInclude\windows.h")) { throw 'Pass -MingwInclude with the MinGW-w64 headers.' }
$sdk = "$repo\sdk\win-amd64"
if (!(Test-Path "$repo\out\build\win-amd64\release_key\gw2_release_key.h")) { throw 'Run the normal build first' }
$work = "$repo\out\ftlc-port"
$patched = "$work\overlay"
New-Item -ItemType Directory -Force "$patched\rex\string","$work\objects" | Out-Null
# Prefer FTLC's standard headers. Use MinGW for the Windows API declarations.
[IO.File]::WriteAllText("$patched\intrin.h", "#pragma once`n#include <immintrin.h>`n#undef __cpuid`n")
$flags = @(
    '-O3','-march=native','-j','10','-w',"-I$patched","-I$sdk\include","-I$repo\src",
    "-I$repo","-I$repo\third_party","-I$repo\out\build\win-amd64\release_key",
    '-DGW2_PORT_VERSION="1.9.0-dev"','-DGW2_ONLINE_URL=""','-DIMGUI_USER_CONFIG="rex/ui/imgui_config.h"',
    '-DREXGLUE_BUILD_CONFIG="Release"','-DNOMINMAX','-DNDEBUG','-DWIN32_LEAN_AND_MEAN',
    '-D_WIN32','-D_WIN64','-DREX_PHYSICAL_OFFSET_IN_CODE=0','-D_M_AMD64=100','-D_M_X64=100',
    '-D__MINGW64__','-D__MINGW32__','-D_WIN32_WINNT=0x0A00','-D__stdcall=','-D__cdecl=',
    '-D__fastcall=','-D__thiscall=','-D__vectorcall=','-D__declspec(x)=','-D__forceinline=inline',
    '-DSIMDE_NO_VECTOR','-DSIMDE_NO_NATIVE','-D__builtin_nontemporal_store(x,p)=(*(p)=(x))',
    '-D_stricmp=strcasecmp','-D_strnicmp=strncasecmp','-D_strdup=strdup','-D__INTRINSIC_DEFINED___cpuid',
    '-D_SIZE_T_DEFINED','-D_SSIZE_T_DEFINED','-D__CRT__NO_INLINE','-D__NO_INLINE__',
    '-D_STDINT_H','-D_TIMESPEC_DEFINED','-D_INC_STDIO','-D_TIME_H_','-D_INC_STDLIB',
    '-DMINIZ_NO_STDIO','-DMINIZ_NO_ARCHIVE_WRITING_APIS','-idirafter',$MingwInclude
)
# Read the same host source list as CMake, without the opt-in DLL adapter.
$list = [regex]::Match([IO.File]::ReadAllText("$repo\CMakeLists.txt"), '(?s)set\(VECTOREVOLVED_HOST_SOURCES\s+([^)]+)\)').Groups[1].Value
if (!$list) { throw 'CMake host list changed' }
$files = @('src/main.cpp') + @($list.Trim() -split '\s+' | Where-Object { $_ -like '*.cpp' })
$files = @($files | ForEach-Object { [IO.Path]::GetFullPath((Join-Path $repo $_)) })
# Adapt type-name extraction, standard library names, time and Windows paths
# on private copies. Long and wchar_t still have different widths from MSVC.
$module=[IO.File]::ReadAllText("$sdk\include\rex\module.h").Replace('std::string_view signature = FunctionSignature<T>();','constexpr std::string_view signature = __PRETTY_FUNCTION__;')
$module=$module.Replace('signature.find_first_of(";]", begin)',"signature.find(']', begin)")
[IO.File]::WriteAllText("$patched\rex\module.h",$module)
$text=[IO.File]::ReadAllText("$sdk\include\rex\string\text.h").Replace('_stricmp(', 'strcasecmp(').Replace('_strnicmp(', 'strncasecmp(').Replace('_strdup(', 'strdup(')
[IO.File]::WriteAllText("$patched\rex\string\text.h",$text)
$files=@(foreach($f in $files) {
 if ($f -match '\\(game_code|game_module|menu_pages|replay_round|player_profile|steam_shortcut)\.cpp$') {
    $s=[IO.File]::ReadAllText($f)
    $s=$s.Replace('localtime_s(&local, &time) != 0','!localtime_r(&time, &local)').Replace('localtime_s(&local, &start);','localtime_r(&start, &local);').Replace('gmtime_s(&utc, &time) != 0','!gmtime_r(&time, &utc)')
    foreach ($x in 'program','log','file','what','filename()') {
        $s=$s.Replace("$x.c_str()", "$x.wstring().c_str()")
    }
    $s=$s.Replace('folder.c_str(), &startup','folder.wstring().c_str(), &startup')
    if ($f.EndsWith('replay_round.cpp')) { $s=$s -replace '(?s)      long zone = 0, dst_bias = 0;.*? / 60\);','      r.utc_offset_minutes = static_cast<int16_t>(local.tm_gmtoff / 60);' }
    $d="$patched\$([IO.Path]::GetFileName($f))"
    [IO.File]::WriteAllText($d,$s)
    $d
 } else { $f }
})

# The game uses miniz's in-memory APIs. Give the C file its own header environment.
$miniz = "$work\objects\miniz.o"
& $ft -O3 -march=native -DMINIZ_NO_STDIO -DMINIZ_NO_ARCHIVE_WRITING_APIS -c "$repo\third_party\miniz\miniz.c" -o $miniz
if ($LASTEXITCODE) { throw 'miniz failed' }
# Make the PPC types consistent regardless of the first inclusion of windows.h.
$hostFlags = $flags + @('-include','rex/ppc/context.h')
# The single invocation gets to missing dependencies much faster than
# spawning one process per object. Time it separately from the unit checks.
$batch = [Diagnostics.Stopwatch]::StartNew()
& $ft @hostFlags @files $miniz -o "$work\batch.exe" *> "$work\batch.log"
Write-Host "Batch exit $LASTEXITCODE after $($batch.ElapsedMilliseconds) ms. See $work\batch.log"
$objects = @($miniz)
$timer = [Diagnostics.Stopwatch]::StartNew()
foreach ($file in $files) {
    $obj = "$work\objects\$([IO.Path]::GetFileNameWithoutExtension($file)).o"
    & $ft @hostFlags -c $file -o $obj *> "$obj.log"
    if ($LASTEXITCODE) { Write-Warning "Compile failed, see $obj.log" } else { $objects += $obj }
}
$count = $files.Count + 1
Write-Host "$($objects.Count) of $count host and miniz objects built. C++ compile took $($timer.ElapsedMilliseconds) ms."
if ($objects.Count -eq $count) {
    & $ft -O3 -march=native -j 10 @objects -o "$work\probe.exe" *> "$work\link.log"
    $linked = $LASTEXITCODE -eq 0
    if (!$linked) { Get-Content "$work\link.log" -TotalCount 6 }
    Write-Host "Link success = $linked. This probe is never run or deployed."
}
if ($ScanSdk) {
    $db = Get-Content "$repo\build-sdk\s\out\build\win-amd64\compile_commands.json" -Raw | ConvertFrom-Json
    $units = @($db | Where-Object { $_.file -match '\\s\\src\\.*\.cpp$' -and $_.file -notmatch 'cmake_pch' })
    New-Item -ItemType Directory -Force "$work\sdk" | Out-Null
    # A source can appear in several targets with different defines.
    0..($units.Count - 1) | ForEach-Object -ThrottleLimit 5 -Parallel {
        $entries = $using:units
        $unit = $entries[$_]
        $ft = $using:ft
        $flags = $using:flags
        $work = $using:work
        $relative = ($unit.file -split '\\s\\src\\')[-1]
        $obj = "$work\sdk\$_-$($relative.Replace('\','_')).o"
        $extra = @([regex]::Matches($unit.command, '(?:-D|-I|-isystem )[^ ]+') | ForEach-Object {
            $_.Value.Replace('\"','"').Replace('-isystem ','-I')
        })
        & $ft @flags @extra -c $unit.file -o $obj *> "$obj.log"
        $code = $LASTEXITCODE
        $reason = (Select-String -LiteralPath "$obj.log" -Pattern 'error:|unsupported|fatal' | Select-Object -First 1).Line
        [pscustomobject]@{Source=$relative; Code=$code; Diagnostic=$reason}
    } | Sort-Object Source | Export-Csv "$work\sdk-status.csv"
    $report = Import-Csv "$work\sdk-status.csv"
    Write-Host "$(@($report | Where-Object Code -eq '0').Count) of $($units.Count) ReXGlue C++ compilation units passed. See $work\sdk-status.csv"
}
if (!$linked) { throw "Full FTLC build incomplete. See logs in $work" }

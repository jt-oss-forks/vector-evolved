# Used only by child PowerShell processes. Start with a short search path.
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
$env:PATH = "$root\build-sdk\llvm\bin;$vs\VC\Tools\Llvm\x64\bin;$env:PATH"

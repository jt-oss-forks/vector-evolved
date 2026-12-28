#requires -Version 7.4
[CmdletBinding(DefaultParameterSetName='Deploy')]
param(
    [Parameter(ParameterSetName='Build')][switch]$BuildOnly,
    [Parameter(ParameterSetName='Deploy')][Parameter(ParameterSetName='Build')][switch]$RebuildSdk,
    [Parameter(ParameterSetName='Restore',Mandatory)][ValidatePattern('^\d{8}-\d{6}-\d{3}$')][string]$Restore,
    [Parameter(ParameterSetName='Deploy')][Parameter(ParameterSetName='Restore')][switch]$Launch,
    [string]$Destination
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$release = "$root\out\build\win-amd64\Release"
$sdk = "$root\sdk\win-amd64"
$pwsh = "$PSHOME\pwsh.exe"

function Assert-GameClosed {
    if (Get-Process -Name vector_evolved -ErrorAction SilentlyContinue) {
        throw 'Close Vector Evolved before deploying. You can still use -BuildOnly.'
    }
}
function Get-RendererInputs {
    $inputs = @(Get-Item "$root\tools\build-sdk.ps1", "$root\tools\build-renderer.ps1"
        Get-ChildItem "$root\gpu" -File -Recurse -Include *.cpp,*.h,*.patch)
    ($inputs | Sort-Object FullName | ForEach-Object {
        [IO.Path]::GetRelativePath($root,$_.FullName) + ' ' + (Get-FileHash -LiteralPath $_.FullName).Hash
    }) -join ' '
}
function Build-Program {
    $stamp = "$sdk\renderer.inputs"
    $inputs = Get-RendererInputs
    if ($RebuildSdk -or !(Test-Path "$sdk\bin\rexglue.exe") -or !(Test-Path $stamp) -or
        (Get-Content -LiteralPath $stamp -Raw).Trim() -ne $inputs) {
        $source = git -C $root config --get vectorEvolved.sdkSource
        if (!$source) { throw 'Set vectorEvolved.sdkSource to the pinned SDK checkout. See CUSTOMISATIONS.md.' }
        & $pwsh -NoProfile -File "$root\tools\build-renderer.ps1" -Source $source
        if ($LASTEXITCODE) { throw 'Renderer build failed' }
        if ($inputs -ne (Get-RendererInputs)) { throw 'Renderer changed during the build. Run again.' }
        Set-Content -LiteralPath $stamp -Value $inputs
    }
    # Keep the Visual Studio batch setup below cmd.exe's PATH length limit.
    $before = $env:PATH
    try {
        $env:PATH = @(
            "$root\build-sdk\llvm\bin"
            'C:\Program Files\CMake\bin'
            (Split-Path (Get-Command git.exe).Source)
            $PSHOME
            "$env:SystemRoot\System32"
            "$env:SystemRoot"
            "$env:SystemRoot\System32\WindowsPowerShell\v1.0"
        ) -join ';'
        & $pwsh -NoProfile -File "$root\tools\build.ps1" -Config Release
        if ($LASTEXITCODE) { throw 'Application build failed' }
    } finally { $env:PATH = $before }
    Copy-Item -LiteralPath "$root\recomplauncher.json","$root\packaging\steam-background.jpg" -Destination $release
}

# Only the two executables, runtime libraries, launcher artwork, manifest and
# compiler are managed. Never mirror the install or copy its player data.
function Get-Payload([string]$Path) {
    $files = @(Get-ChildItem -LiteralPath $Path -File | Where-Object {
        $_.Name -in 'vector_evolved.exe','rexglue.exe','recomplauncher.json','steam-background.jpg','SDL3.dll' -or
        ($_.Name -like 'rex*.dll' -and $_.Name -notin 'rexgpu-xenos-null.dll','rexhid-xinput.dll')
    })
    $names = @($files.Name) + 'compiler'
    foreach ($required in 'vector_evolved.exe','rexglue.exe','rexapp.dll','rexgpu-xenos-vulkan.dll','rexgpu-xenos-d3d12.dll','SDL3.dll','compiler\gw2cc.exe') {
        if (!(Test-Path -LiteralPath "$Path\$required" -PathType Leaf)) { throw "Missing $Path\$required" }
    }
    foreach ($name in $names) {
        if ((Get-Item -LiteralPath "$Path\$name").LinkType) { throw "Unexpected link $name" }
    }
    if (Get-ChildItem -LiteralPath "$Path\compiler" -Recurse -Force -Attributes ReparsePoint) { throw 'Unexpected compiler link' }
    $names
}
function Get-PayloadHashes([string]$Path, [string[]]$Names) {
    foreach ($name in $Names) {
        Get-ChildItem -LiteralPath "$Path\$name" -Recurse -File -Force | ForEach-Object {
            [IO.Path]::GetRelativePath($Path,$_.FullName) + ' ' + (Get-FileHash -LiteralPath $_.FullName).Hash
        }
    }
}

if (!$BuildOnly) {
    if (!$Destination) { $Destination = git -C $root config --get vectorEvolved.installDir }
    if (!$Destination -or !(Test-Path -LiteralPath "$Destination\vector_evolved.toml" -PathType Leaf)) {
        throw 'Choose an existing, configured Vector Evolved installation. See CUSTOMISATIONS.md.'
    }
    $Destination = (Get-Item -LiteralPath $Destination).FullName
    $backupRoot = Join-Path (Split-Path $Destination -Parent) 'Setup\Deployments'
    Assert-GameClosed
}
if (!$Restore) {
    Build-Program
    $sourceDir = $release
} else {
    $sourceDir = Join-Path $backupRoot $Restore
}
$names = @(Get-Payload $sourceDir)
if ($BuildOnly) { Write-Host "Built $release"; return }
$installed = @(Get-Payload $Destination)
if (Compare-Object $installed $names) { throw 'Runtime file list changed. Review the new package before deploying.' }
$hashes = @(Get-PayloadHashes $sourceDir $names)
$previous = @(Get-PayloadHashes $Destination $names)
if (Compare-Object $previous $hashes) {
    $id = Get-Date -Format 'yyyyMMdd-HHmmss-fff'
    $backup = Join-Path $backupRoot $id
    $stage = Join-Path $backupRoot "stage-$id"
    New-Item -ItemType Directory -Path $backup,$stage | Out-Null
    foreach ($name in $names) { Copy-Item -LiteralPath "$sourceDir\$name" -Destination $stage -Recurse }
    if (Compare-Object $hashes @(Get-PayloadHashes $stage $names)) { throw 'Staged files differ from the build' }
    Assert-GameClosed
    # Move complete items on the same volume. Roll back in reverse order on failure.
    $moved = [Collections.Generic.Stack[string]]::new()
    try {
        foreach ($name in $names) {
            Move-Item -LiteralPath "$Destination\$name" -Destination $backup
            $moved.Push($name)
            Move-Item -LiteralPath "$stage\$name" -Destination $Destination
        }
        if (Compare-Object $previous @(Get-PayloadHashes $backup $names)) { throw 'Backup verification failed' }
        if (Compare-Object $hashes @(Get-PayloadHashes $Destination $names)) { throw 'Deployment verification failed' }
        $test = Start-Process -FilePath "$Destination\vector_evolved.exe" -WorkingDirectory $Destination -ArgumentList '--setup' -WindowStyle Hidden -Wait -PassThru -RedirectStandardOutput "$backupRoot\$id.log" -RedirectStandardError "$backupRoot\$id.err"
        if ($test.ExitCode) { throw "Game preparation failed. See $backupRoot\$id.err" }
    } catch {
        while ($moved.Count) {
            $name = $moved.Pop()
            if (Test-Path -LiteralPath "$Destination\$name") { Move-Item -LiteralPath "$Destination\$name" -Destination $stage }
            Move-Item -LiteralPath "$backup\$name" -Destination $Destination
        }
        throw
    }
    [IO.Directory]::Delete($stage,$false)
    Write-Host "Deployed to $Destination"
    Write-Host "Undo with .\build-and-deploy.ps1 -Restore $id"
} else { Write-Host 'Installed files already match.' }
if ($Launch) { Start-Process -FilePath "$Destination\vector_evolved.exe" -WorkingDirectory $Destination }

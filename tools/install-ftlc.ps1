#requires -Version 7.4
$ErrorActionPreference = 'Stop'
$dir = Join-Path (Split-Path $PSScriptRoot -Parent) 'out\tools\ftlc-0.5.0'
New-Item -ItemType Directory -Force -Path $dir | Out-Null
$assets = [ordered]@{
    'apache-2.0.txt' = '2397b88c94279a8b202a122e0f231bbdb8d82b520a70cdb06beabc6463e90211'
    'checksums.txt' = '77f54e6aee5b594c21df4a9d43c7d5b4c8be0478cb57a73244701650fdd32e8a'
    'ftlc-x64-windows' = '0e2406e44de958ac436d576a3140c5f845f7d0355f3431c5883d1c74a9378794'
    'LICENSE' = 'c5bb7ace7bcf5b8c29c12907ddb747d1b1ca687f2c904df1a271a2310236ac9d'
}
foreach ($asset in $assets.GetEnumerator()) {
    $name = $asset.Key
    $file = if ($name -eq 'ftlc-x64-windows') { 'ftlc.exe' } else { $name }
    $path = Join-Path $dir $file
    if (!(Test-Path -LiteralPath $path)) {
        $temp = "$path.$([guid]::NewGuid()).part"
        Invoke-WebRequest -Uri "https://github.com/rysana-os/ftlc/releases/download/0.5.0/$name" -OutFile $temp -MaximumRetryCount 2
        if ((Get-FileHash -LiteralPath $temp).Hash -ne $asset.Value) { throw "Invalid $name checksum" }
        Move-Item -LiteralPath $temp -Destination $path
    }
    if ((Get-FileHash -LiteralPath $path).Hash -ne $asset.Value) { throw "Unexpected $path checksum" }
}
Write-Host "Verified FTLC 0.5.0 in $dir"
& "$dir\ftlc.exe" --version
if ($LASTEXITCODE) { throw 'FTLC version check failed' }

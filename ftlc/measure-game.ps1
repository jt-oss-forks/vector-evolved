#requires -Version 7.4
[CmdletBinding()]
param(
    [ValidateRange(1,20)][int]$Pairs = 3,
    [ValidateSet(720,1080,1440,2160)][int]$Height = 720,
    [ValidateRange(2,8)][int]$Pictures = 2,
    [ValidateRange(240,9000)][int]$Steps = 800,
    [string]$Game
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
if (!$Game) {
    $install = git -C $repo config --get vectorEvolved.installDir
    $Game = Join-Path (Split-Path $install -Parent) 'Game\Geometry Wars 2'
}
$Game = (Get-Item -LiteralPath $Game).FullName
$code = "$repo\out\build\ftlc\Release\user_data\game-code"
if (!(Test-Path "$code\ready")) { throw 'Run .\build-ftlc.ps1 -Prepare first' }
$work = "$repo\out\bench\game-$(Get-Date -Format yyyyMMdd-HHmmssfff)"
$results = [Collections.Generic.List[object]]::new()
$reference = $null
$warmup = 120
$quarters = [int]($Height / 180)
$scale = [int][math]::Ceiling($Height / 720.0)
for ($pair = 1; $pair -le $Pairs; ++$pair) {
    $order = 'win-amd64','ftlc'
    if ($pair % 2 -eq 0) { [array]::Reverse($order) }
    foreach ($kind in $order) {
        $exe = "$repo\out\build\$kind\Release\vector_evolved.exe"
        $dir = "$work\$pair-$kind"
        New-Item -ItemType Directory -Path $dir | Out-Null
        $envs = @{
            GW2_REPLAY_DIRECTSTART='deadline'
            GW2_REPLAY_SYNTH='1'
            GW2_REPLAY_SEED='12345'
            GW2_REPLAY_TRACE='821A1E28:2500'
            GW2_REPLAY_EXIT="$Steps"
            GW2_REPLAY_ROUND_RECORD="$dir\trace.csv"
            GW2_TEST_PICTURES_PER_STEP="$Pictures"
            GW2_TEST_STEPS_PER_PICTURE='1'
            GW2_REPLAY_VERIFY=$null
            GW2_REPLAY_ROUND_PLAY=$null
        }
        $arguments = @(
            "--title.game_root=$Game", '--game.launcher=false','--game.pause_in_background=false',
            '--gpu.driver=vulkan','--gpu.vsync=false','--game.frame_rate=1000',
            '--ui.fullscreen=false','--ui.window_width=640','--ui.window_height=360',
            "--gpu.resolution_scale_x=$scale","--gpu.resolution_scale_y=$scale","--gpu.xenos.native_scale_quarters=$quarters",
            "--game.resolution=$Height",'--apu.gain=0',"--game.code_root=$code",
            "--app.user_root=$dir\user","--app.log_root=$dir\logs","--app.config_file=$dir\config.toml"
        ) | ForEach-Object { '"' + $_ + '"' }
        $proc = Start-Process $exe -WorkingDirectory $dir -ArgumentList $arguments -Environment $envs -WindowStyle Hidden -PassThru
        if (!$proc.WaitForExit(180000)) {
            [void]$proc.CloseMainWindow()
            throw "Benchmark timed out, see $dir"
        }
        if ($proc.ExitCode) { throw "Game exit $($proc.ExitCode), see $dir" }
        if (!(Select-String -Path "$dir\logs\*.log" -SimpleMatch "native renderer on, $quarters/4 of 1280x720" -Quiet)) {
            throw "Unconfirmed render resolution, see $dir"
        }
        $rows = @(Get-Content "$dir\trace.csv" | Where-Object { $_ -match '^\d' })
        if ($rows.Count -ne $Steps) { throw "Incomplete round, see $dir" }
        $ticks = [long[]]::new($Steps)
        $different = 0
        for ($i = 0; $i -lt $Steps; ++$i) {
            $fields = $rows[$i].Split(',')
            if ($fields.Count -ne 12 -or $fields[11] -notlike 'h:*') { throw "Missing state trace in $dir" }
            $ticks[$i] = [long]$fields[10]
            $fields[10] = ''
            $rows[$i] = $fields -join ','
            if ($reference -and $rows[$i] -cne $reference[$i]) { ++$different }
        }
        if (!$reference) { $reference = $rows }
        $intervals = @(for ($i=$warmup+1; $i -lt $Steps; ++$i) { ($ticks[$i]-$ticks[$i-1])/1e6 }) | Sort-Object
        $rate = ($Steps-1-$warmup)*1e9 / ($ticks[-1]-$ticks[$warmup])
        $results.Add([pscustomobject]@{
            Build=$kind; Pair=$pair; Height=$Height; Steps=$Steps; PicturesPerStep=$Pictures
            Different=$different; StepsPerSec=[math]::Round($rate,2)
            PicturesPerSec=[math]::Round($rate*$Pictures,2)
            P95StepMs=[math]::Round($intervals[[math]::Ceiling($intervals.Count*0.95)-1],3)
        })
        $results | Export-Csv "$work\game.csv"
        Write-Host "$kind pair $pair, $($results[-1].PicturesPerSec) pictures/s, $different different rows"
    }
}
Write-Host "Results in $work\game.csv"
if ($results | Where-Object Different) { throw 'Input or random-state trace mismatch' }

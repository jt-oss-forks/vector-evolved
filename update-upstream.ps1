#requires -Version 7.4
[CmdletBinding(DefaultParameterSetName='Prepare')]
param(
    [Parameter(ParameterSetName='Check')][switch]$Check,
    [Parameter(ParameterSetName='Accept')][switch]$Accept
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
$repo = $PSScriptRoot
$trial = "$repo--upstream-upgrade"
$branch = 'try/upstream-upgrade'
$state = "$repo\out\upstream-trial.json"
$ops = git -C $repo config --get vectorEvolved.repoOps
function Sync-Catalogue {
    Push-Location -LiteralPath $ops
    try { & .\scripts\sync.ps1 } finally { Pop-Location }
}
function Assert-CleanBranch($Path, $Name) {
    if ((git -C $Path branch --show-current) -ne $Name -or (git -C $Path status --porcelain)) {
        throw "Expected a clean $Name at $Path. Finish any rebase and commit or stash your changes."
    }
}
function Assert-Trial($Info) {
    Assert-CleanBranch $repo custom
    Assert-CleanBranch $trial $branch
    if ((git -C $repo rev-parse HEAD) -ne $Info.start) { throw 'custom changed during the trial. Review before continuing.' }
    if ((git -C $trial rev-parse --path-format=absolute --git-common-dir) -ne (git -C $repo rev-parse --path-format=absolute --git-common-dir)) { throw 'Unrelated checkout' }
    git -C $trial merge-base --is-ancestor $Info.upstream HEAD
}
$targets = @(git -C $repo remote get-url --push --all origin)
if ($targets.Count -ne 1 -or $targets[0] -ne 'https://github.com/jt-oss-forks/vector-evolved.git' -or
    (git -C $repo remote get-url upstream) -ne 'https://github.com/rauwman/vector-evolved.git') {
    throw 'Check origin and upstream against CUSTOMISATIONS.md'
}
if (!(Test-Path "$ops\scripts\sync.ps1")) { throw 'Set vectorEvolved.repoOps to the repo-ops checkout.' }
if ($Accept) {
    $info = Get-Content -LiteralPath $state -Raw | ConvertFrom-Json
    Assert-Trial $info
    if (!$info.built -or (git -C $trial rev-parse HEAD) -ne $info.built) { throw 'Build the current trial first with .\update-upstream.ps1' }
    foreach ($file in Get-ChildItem -LiteralPath $trial -File -Force -Filter '.env*') {
        if ((Get-FileHash $file.FullName).Hash -ne (Get-FileHash (Join-Path $repo $file.Name)).Hash) { throw 'Preserve your changed trial environment first.' }
    }
    $remote = (git -C $repo ls-remote origin refs/heads/custom) -split '\s+'
    if ($remote[0] -ne $info.expected) { throw 'origin/custom changed. Inspect the remote before integrating.' }
    git -C $repo branch "backup/custom-$(Get-Date -Format yyyyMMdd-HHmmss)" $info.start
    git -C $repo reset --keep $info.built
    git -C $repo push "--force-with-lease=refs/heads/custom:$($info.expected)" origin HEAD:refs/heads/custom
    git -C $repo worktree remove $trial
    try {
        git -C $repo branch -d $branch
        Rename-Item -LiteralPath $state -NewName "accepted-$(Get-Date -Format yyyyMMdd-HHmmss).json"
    } finally { Sync-Catalogue }
    Write-Host 'Accepted and pushed custom. Run .\build-and-deploy.ps1 -Launch to install it.'
    return
}
git -C $repo fetch upstream
git -C $repo remote set-head upstream --auto
$tip = git -C $repo rev-parse upstream/HEAD
$count = git -C $repo rev-list --count "custom..$tip"
Write-Host "$count new upstream commit(s)"
git -C $repo log --oneline "custom..$tip"
if ($Check) { return }
Assert-CleanBranch $repo custom
if (!(Test-Path $state)) {
    if ($count -eq '0') { return }
    if (Test-Path $trial) { throw "Existing folder at $trial" }
    git -C $repo fetch origin '+refs/heads/custom:refs/remotes/origin/custom'
    $start = git -C $repo rev-parse HEAD
    $expected = git -C $repo rev-parse origin/custom
    git -C $repo merge-base --is-ancestor $expected $start
    New-Item -ItemType Directory -Path "$repo\out" -Force | Out-Null
    git -C $repo worktree add -b $branch $trial custom
    try {
        @{start=$start; expected=$expected; upstream=$tip; built=''} | ConvertTo-Json | Set-Content $state
        Get-ChildItem -LiteralPath $repo -Force -File -Filter '.env*' | Copy-Item -Destination $trial
        git -C $trial rebase $tip
    } finally { Sync-Catalogue }
}
$info = Get-Content -LiteralPath $state -Raw | ConvertFrom-Json
Assert-Trial $info
if ($tip -ne $info.upstream) { Write-Warning 'Upstream moved again. Finish this trial before starting the next.' }
if (git -C $repo diff --name-only $info.start $info.upstream -- tools/build-game-compiler.ps1 tools/game-compiler.cmake) {
    Write-Warning 'Check the game compiler version before accepting the new build.'
}
# Copy only local build dependencies. Do not share a writable SDK between builds.
foreach ($dep in 'tools\game-compiler\win-amd64','build-sdk\llvm','sdk\win-amd64') {
    $target = Join-Path $trial $dep
    if (!(Test-Path $target) -and (Test-Path "$repo\$dep")) {
        New-Item -ItemType Directory -Path (Split-Path $target -Parent) -Force | Out-Null
        Copy-Item -LiteralPath "$repo\$dep" -Destination $target -Recurse
    }
}
$revision = git -C $trial rev-parse HEAD
& "$PSHOME\pwsh.exe" -NoProfile -File "$trial\build-and-deploy.ps1" -BuildOnly
if ($LASTEXITCODE) { throw "Trial build failed in $trial" }
Assert-Trial $info
if ((git -C $trial rev-parse HEAD) -ne $revision) { throw 'Trial changed during build' }
$info.built = $revision
$info | ConvertTo-Json | Set-Content -LiteralPath $state
Write-Host "Review $trial. Run .\update-upstream.ps1 -Accept to publish the tested revision."

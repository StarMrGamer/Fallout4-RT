# Load times with the load profiler, unattended: one start of the game per configuration, in native mode; each loads
# the latest save, then changes cell with `coc` to each place of -Cells, with the load profiler (F4RHI_LOADPROF=1,
# rhi\loadprof.h) writing where the time goes. The log of every run is kept in -Out and the summary lines are printed.
# See docs\port\load_time.md (section "In the game") for what to read in them and the pass criteria of check P9.
#
# usage (same PowerShell, with &):
#   & devtools\load_test.ps1 [-Out C:\F4Build\load\runs] [-Cells FaneuilHallExt,SanctuaryExt] [-Configs base,yield1,...] [-NoBuild] [-Sync 0]
#
# Configurations (-Configs, default all, in this order), each run with precombines and previs as the game has them and,
# for the ones marked *, also with precombines off (F4RHI_NOCOMBINED=1):
#   base*     nothing: the loading screen presents in a tight loop holding the renderer lock, the present barrier is up
#   yield1    F4RHI_FRAMETIME=0x100: 1 ms sleep outside the lock after each loading-screen frame (needs the executable
#             built with DisplayLoadingScreen's yield; the deployed one has it since wk-cpu)
#   yield8    F4RHI_FRAMETIME=0x800: 8 ms
#   barrier   F4RHI_LOAD=1: the present barrier is not raised (the DLL lowers it at the start of Present; an executable
#             built from this branch does not raise it at all)
#   both*     F4RHI_FRAMETIME=0x100 and F4RHI_LOAD=1
#   placed    as `both` with F4RHI_PLACED=1 (textures and buffers created with data placed in heaps of the layer's)
# Bit 0 of F4RHI_FRAMETIME (the timer) is left out on purpose: it does not bear on load time.
param([string]$Out = 'C:\F4Build\load\runs', [string[]]$Cells = @('FaneuilHallExt', 'SanctuaryExt'), [string[]]$Configs = @('base', 'yield1', 'yield8', 'barrier', 'both', 'placed'),
      [switch]$NoBuild, [string]$Folder = 'C:\FO4_dx12', [string]$Sync = '0', [int]$MaxSeconds = 600)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
New-Item -ItemType Directory -Force $Out | Out-Null
$sets = [ordered]@{
    base    = @{}
    yield1  = @{ F4RHI_FRAMETIME = '0x100' }
    yield8  = @{ F4RHI_FRAMETIME = '0x800' }
    barrier = @{ F4RHI_LOAD = '1' }
    both    = @{ F4RHI_FRAMETIME = '0x100'; F4RHI_LOAD = '1' }
    placed  = @{ F4RHI_FRAMETIME = '0x100'; F4RHI_LOAD = '1'; F4RHI_PLACED = '1' }
}
# the console list: the first cell twice (the second visit shows what the first one left in memory), then the others
$list = 'tai'; $n = 0
foreach ($c in @($Cells[0]) + $Cells) { $n++; $list += "|loadprof ${c}_$n|coc $c|settle|wait 3" }
$list += '|wait 2'
$runs = @()
foreach ($name in $Configs) {
    if (-not $sets.Contains($name)) { throw "unknown configuration $name" }
    $runs += , @($name, $sets[$name])
    if ($name -in 'base', 'both') { $e = @{ F4RHI_NOCOMBINED = '1' }; foreach ($k in $sets[$name].Keys) { $e[$k] = $sets[$name][$k] }; $runs += , @("${name}_nocombined", $e) }
}
$first = $true
foreach ($r in $runs) {
    $env = @{ F4RHI_LOADPROF = '1'; F4RHI_SYNC = $Sync; F4RHI_CONSOLE = $list }; foreach ($k in $r[1].Keys) { $env[$k] = $r[1][$k] }
    "=== $($r[0]): $(($r[1].Keys | Sort-Object | ForEach-Object { "$_=$($r[1][$_])" }) -join ' ')"
    & (Join-Path $here 'native_run.ps1') -Seconds $MaxSeconds -LoadTimeout 240 -Env $env -Folder $Folder -Until 'console: list finished' -NoBuild:($NoBuild -or -not $first) | Select-Object -Last 4
    $first = $false
    $log = Join-Path $Out "$($r[0]).log"; Copy-Item (Join-Path $Folder 'f4rhi.log') $log -Force
    # the lines that carry the result: the menu load (a load without a console entry is named "auto"), each cell change
    Select-String -Path $log -Pattern 'loadprof \[[^\]]+\]: (begins|ended)|loadprof \[[^\]]+\]:   layer in all|console: settle|load: the present barrier|F4RHI_PLACED|world: in view' | ForEach-Object { '  ' + $_.Line }
    Start-Sleep 5
}
"logs in $Out; per-second lines: 'loadprof [NAME]  nn s', threads and stacks: after each 'ended' line"

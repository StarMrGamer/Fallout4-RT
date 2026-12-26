# Makes f4rhi_grass.bin, which the Display menu's "Grass distance" needs (docs\port\CHANGES.md, "Grass distance").
#
#   powershell -File devtools\build_grass.ps1 -Folder <the folder with your built Fallout4.exe and f4rhi.dll>
#                                             [-Area '-36,-36,33,28'] [-World Commonwealth]
#
# Starts the game in the background (it takes no keyboard or mouse input), visits the map block by block, writes down the
# grass the game itself grows there, and closes the game: about 10 minutes for the whole Commonwealth. It loads none of your
# saves and makes none. Do it again after installing a mod that changes grass or landscape. The file is made from your
# copy of the game's data: keep it, do not share it.
param([Parameter(Mandatory = $true)][string]$Folder, [string]$Area = '-36,-36,33,28', [string]$World = 'Commonwealth')
$ErrorActionPreference = 'Stop'
$Folder = (Resolve-Path $Folder).Path
foreach ($f in 'Fallout4.exe', 'f4rhi.dll') { if (-not (Test-Path (Join-Path $Folder $f))) { throw "$f is not in $Folder" } }
if ($Area -notmatch '^-?\d+,-?\d+,-?\d+,-?\d+$') { throw '-Area is x0,y0,x1,y1 in map cells' }
if (Get-Process Fallout4 -ErrorAction SilentlyContinue) { throw 'the game is running: close it first' }
$bin = Join-Path $Folder 'f4rhi_grass.bin'; $old = "$bin.old"; $log = Join-Path $Folder 'f4rhi.log'
if (Test-Path $bin) { Move-Item $bin $old -Force; 'the file that was there is kept as f4rhi_grass.bin.old until the new one is complete' }
$done = $false
try {
    & (Join-Path $PSScriptRoot 'run_game_test.ps1') -Folder $Folder -View 0 -Seconds 3000 -LoadTimeout 240 -Until 'grass file: finished' -Env @{
        F4RHI_DEFAULTS = '1'; F4RHI_LOADHOLD = '0'; F4RHI_GRASS_BUILD = "$Area,$World"
        F4RHI_CONSOLE_MENU = 'coc FaneuilHallExt'; F4RHI_CONSOLE = 'tgm|set timescale to 0' } | Where-Object { $_ -match 'exited|not reached|FOREGROUND' }
    $end = Select-String $log -Pattern 'grass file: finished; (\d+) blocks not reached' | Select-Object -Last 1
    $last = Select-String $log -Pattern 'grass file: block .*done after [\d.]+ s; (.*)$' | Select-Object -Last 1
    $done = $end -and (Test-Path $bin) -and (Get-Item $bin).Length -gt 0
    if ($last) { $last.Matches[0].Groups[1].Value }
    if ($done -and [int]$end.Matches[0].Groups[1].Value) { "$($end.Matches[0].Groups[1].Value) blocks were not reached: there the grass keeps the game's own distance (f4rhi.log names them)" }
}
finally {
    if ($done) { if (Test-Path $old) { Remove-Item $old }; "done: $bin" }
    else { if (Test-Path $bin) { Remove-Item $bin }; if (Test-Path $old) { Move-Item $old $bin }; "NOT finished: see $log. The folder is as it was." }
}
if (-not $done) { exit 1 }

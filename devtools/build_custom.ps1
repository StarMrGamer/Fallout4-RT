# Builds Fallout4_custom.exe from every source change since the `baseline` tag, committed or not.
#
# custom_exe.py compares the working tree with HEAD, so committed edits would vanish from its view. This script keeps a
# second checkout fixed at `baseline`, applies the whole difference to it as uncommitted edits, and builds from there.
#
# usage: powershell -File devtools\build_custom.ps1 [-Deploy C:\FO4_test]
param([string]$Image = 'C:\FO4 1_10_163_0\Fallout4.exe', [string]$Deploy = '', [string]$Worktree = 'C:\F4Build\wt', [string]$Base = 'baseline')   # -Base: the commit or tag that holds the unedited f4_decomp source (in the published tree: the upstream commit, see README)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$env:Path = "C:\Program Files\Git\cmd;$env:Path"
foreach ($v in @{F4_MSVC_ROOT='vs2012'; F4_MSVC2010_ROOT='vs2010'; F4_MSVC2008_ROOT='vs2008'; F4_MSVC2005_ROOT='vs2005'}.GetEnumerator()) {
    if (-not (Test-Path "env:$($v.Key)")) { Set-Item "env:$($v.Key)" "C:\F4Toolchain\$($v.Value)" }
}
function Invoke-Git { & git @args; if ($LASTEXITCODE) { throw "git $($args -join ' ') failed" } }

if (-not (Test-Path $Worktree)) {
    New-Item -ItemType Directory -Force (Split-Path -Parent $Worktree) | Out-Null
    Invoke-Git -C $root worktree add --detach $Worktree $Base
}
Invoke-Git -C $Worktree reset -q --hard $Base
Invoke-Git -C $Worktree clean -fdq
$patch = Join-Path (Split-Path -Parent $Worktree) 'changes.patch'
Invoke-Git -C $root diff $Base "--output=$patch" -- src include build
if ((Get-Item $patch).Length -gt 0) { Invoke-Git -C $Worktree apply --whitespace=nowarn $patch }

$exe = Join-Path $root 'f4_decomp_exe-main'
Push-Location $exe
try { & python tools\custom_exe.py --image $Image --source $Worktree; $code = $LASTEXITCODE } finally { Pop-Location }
if ($code) { throw "custom_exe.py failed ($code)" }
& python (Join-Path $root 'devtools\add_dpi_manifest.py') (Join-Path $exe '.local\Fallout4_custom.exe')   # the window is not enlarged by Windows display scaling
if ($LASTEXITCODE) { throw "add_dpi_manifest.py failed ($LASTEXITCODE)" }

if ($Deploy) {
    if (Get-Process Fallout4 -ErrorAction SilentlyContinue) { throw 'the game is running; close it before deploying' }
    Copy-Item (Join-Path $exe '.local\Fallout4_custom.exe') (Join-Path $Deploy 'Fallout4.exe') -Force
    $dll = Join-Path $root 'rhi\out\f4rhi.dll'
    if (Test-Path $dll) { Copy-Item $dll $Deploy -Force }
    "deployed to $Deploy"
}

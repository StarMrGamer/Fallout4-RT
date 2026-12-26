# Builds rhi\out\native_test.exe (the layer's offline suite, rhi\native_test.cpp) and runs it: once as it is and once
# with draw packets on two worker threads. Exit code 0 when both runs report no failure.
#
#   powershell -File rhi\test_native.ps1 [-Adapter NVIDIA] [-NoBuild] [-Only <name-substring>] [-Placed] [-Pool]
# -Placed: both runs with F4RHI_PLACED=1 (small buffers and textures placed in heaps of the layer's, rhi\native\n11_place.h)
# -Pool:   both runs with F4RHI_PLACED=2 (the heap pool, rhi\native\n11_pool.h; docs\port\resource_creation.md)
param([string]$Adapter = 'NVIDIA', [switch]$NoBuild, [string]$Only = '', [switch]$Placed, [switch]$Pool)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$out = Join-Path $here 'out'; New-Item -ItemType Directory -Force $out | Out-Null
if (-not $NoBuild) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    if (-not $vs) { throw 'Visual Studio C++ tools not found' }
    $build = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /Zi /MT /EHsc /W3 "' + $here + '\native_test.cpp" /Fo"' + $out + '\\" /Fd"' + $out +
             '\native_test_cl.pdb" /Fe"' + $out + '\native_test.exe" /link /DEBUG /PDB:"' + $out + '\native_test.pdb" d3d12.lib dxgi.lib d3d11.lib d3dcompiler.lib dbghelp.lib user32.lib'
    cmd /c $build
    if ($LASTEXITCODE) { throw "native_test build failed ($LASTEXITCODE)" }
}
$env:N11_TEST_ADAPTER = $Adapter
if ($Pool) { $env:F4RHI_PLACED = '2' } elseif ($Placed) { $env:F4RHI_PLACED = '1' } else { Remove-Item Env:F4RHI_PLACED -ErrorAction SilentlyContinue }
$bad = 0
foreach ($workers in '', '2') {
    if ($workers) { $env:F4RHI_GEO_WORKERS = $workers } else { Remove-Item Env:F4RHI_GEO_WORKERS -ErrorAction SilentlyContinue }
    $log = Join-Path $out ("native_test_w" + $(if ($workers) { $workers } else { '0' }) + '.log')
    if ($Only) { & (Join-Path $out 'native_test.exe') $Only > $log } else { & (Join-Path $out 'native_test.exe') > $log }
    $code = $LASTEXITCODE
    "workers=$(if ($workers) { $workers } else { 'off' }): exit code $code; " + ((Get-Content $log | Select-Object -Last 2) -join ' | ')
    if ($code) { $bad++ }
}
Remove-Item Env:F4RHI_GEO_WORKERS -ErrorAction SilentlyContinue
if ($bad) { exit 1 }

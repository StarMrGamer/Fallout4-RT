# Builds rhi\out\native_loadbench.exe (rhi\native_loadbench.cpp: what a load costs in the layer, against Direct3D 11) and
# runs it. Everything after the named parameters goes to the program (--scale 0.1, --phase 2, --sleep 8, --n11 ...).
#
#   powershell -File rhi\bench_load.ps1 [-Adapter NVIDIA] [-NoBuild] [program options]
param([string]$Adapter = 'NVIDIA', [switch]$NoBuild, [Parameter(ValueFromRemainingArguments = $true)] $Rest)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$out = Join-Path $here 'out'; New-Item -ItemType Directory -Force $out | Out-Null
if (-not $NoBuild) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    if (-not $vs) { throw 'Visual Studio C++ tools not found' }
    $build = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /Zi /MT /EHsc /W3 "' + $here + '\native_loadbench.cpp" /Fo"' + $out + '\native_loadbench.obj" /Fd"' + $out +
             '\native_loadbench_cl.pdb" /Fe"' + $out + '\native_loadbench.exe" /link /DEBUG /INCREMENTAL:NO /PDB:"' + $out + '\native_loadbench.pdb" d3d12.lib dxgi.lib d3d11.lib d3dcompiler.lib user32.lib'
    cmd /c $build
    if ($LASTEXITCODE) { throw "native_loadbench build failed ($LASTEXITCODE)" }
}
$env:N11_TEST_ADAPTER = $Adapter
& (Join-Path $out 'native_loadbench.exe') @Rest
exit $LASTEXITCODE

# Builds rhi\out\native_texbench.exe (rhi\native_texbench.cpp: what a texture create costs a game thread while the frame
# thread keeps the GPU busy; docs\port\resource_creation.md) and runs it. Everything after the named parameters goes to
# the program (--raw | --layer | --churn, --seconds N, --heavy N, --as, --idle, --full, --burst N, --every MS, --live N).
# The layer's path is chosen by the environment (F4RHI_PLACED and its sub-switches), which this script leaves as it is.
#
#   powershell -File rhi\bench_tex.ps1 [-Adapter NVIDIA] [-NoBuild] <program options>
param([string]$Adapter = 'NVIDIA', [switch]$NoBuild, [Parameter(ValueFromRemainingArguments = $true)] $Rest)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$out = Join-Path $here 'out'; New-Item -ItemType Directory -Force $out | Out-Null
if (-not $NoBuild) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    if (-not $vs) { throw 'Visual Studio C++ tools not found' }
    $build = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /Zi /MT /EHsc /W3 "' + $here + '\native_texbench.cpp" /Fo"' + $out + '\native_texbench.obj" /Fd"' + $out +
             '\native_texbench_cl.pdb" /Fe"' + $out + '\native_texbench.exe" /link /DEBUG /INCREMENTAL:NO /PDB:"' + $out + '\native_texbench.pdb" d3d12.lib dxgi.lib d3d11.lib d3dcompiler.lib user32.lib'
    cmd /c $build
    if ($LASTEXITCODE) { throw "native_texbench build failed ($LASTEXITCODE)" }
}
$env:N11_TEST_ADAPTER = $Adapter
Push-Location $out
try { & (Join-Path $out 'native_texbench.exe') @Rest; $code = $LASTEXITCODE } finally { Pop-Location }
exit $code

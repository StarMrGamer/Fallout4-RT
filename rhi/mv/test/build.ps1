# Builds the offline test of the motion debug views (rhi\mv\mv_debug.inl) into .local\mv_test\ (ignored by git).
# -Run runs it on the hardware adapter and on WARP.
param([switch]$Run)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$mv = Split-Path -Parent $here
$root = Split-Path -Parent (Split-Path -Parent $mv)
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
$out = Join-Path $root '.local\mv_test'
New-Item -ItemType Directory -Force $out | Out-Null
$cmd = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /I"' + $mv + '" "' + $here + '\mv_test.cpp" /Fo"' + $out + '\\" /Fe"' + $out + '\mv_test.exe" /link /DEBUG:NONE d3d11.lib d3dcompiler.lib'
cmd /c $cmd
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
if ($Run) {
    & (Join-Path $out 'mv_test.exe'); $a = $LASTEXITCODE
    & (Join-Path $out 'mv_test.exe') -warp
    if ($a -or $LASTEXITCODE) { throw 'mv_test failed' }
}

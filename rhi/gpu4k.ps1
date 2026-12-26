# Builds rhi\out\native_gpu4k.exe (rhi\native_gpu4k.cpp: what the layer's full-target work costs the GPU at 3840x2160,
# measured with F4RHI_GPUPROF) and runs it. docs/port/gpu_cost_4k.md.
#
#   powershell -File rhi\gpu4k.ps1 [-Adapter NVIDIA] [-NoBuild] [-Frames 300] [-Scale 0.667] [-NoPresent] [-Repeat 1]
param([string]$Adapter = 'NVIDIA', [switch]$NoBuild, [int]$Frames = 300, [double]$Scale = 0.667, [switch]$NoPresent, [int]$Repeat = 1, [string]$Only = '', [string]$Seq = '', [int]$Prof = 2)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$out = Join-Path $here 'out'; New-Item -ItemType Directory -Force $out | Out-Null
if (-not $NoBuild) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { throw "vswhere not found" }
    $vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    if (-not $vs) { throw 'Visual Studio C++ tools not found' }
    $build = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 "' + $here + '\native_gpu4k.cpp" /Fo"' + $out + '\\" /Fe"' + $out + '\native_gpu4k.exe" /link /DEBUG:NONE d3d12.lib dxgi.lib d3d11.lib d3dcompiler.lib user32.lib'
    cmd /c $build
    if ($LASTEXITCODE) { throw "native_gpu4k build failed ($LASTEXITCODE)" }
}
$env:N11_TEST_ADAPTER = $Adapter
$a = @('--frames', $Frames, '--scale', $Scale, '--repeat', $Repeat); if ($NoPresent) { $a += '--nopresent' }; if ($Only) { $a += @('--only', $Only) }; if ($Seq) { $a += @('--seq', $Seq) }; $a += @('--prof', $Prof)
& (Join-Path $out 'native_gpu4k.exe') @a
exit $LASTEXITCODE

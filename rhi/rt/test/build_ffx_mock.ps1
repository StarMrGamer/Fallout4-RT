# Builds the stand-in for AMD's FidelityFX loader with Ray Regeneration (rhi\rt\test\ffx_mock.cpp) into rhi\out\rt\ffx_mock\ under the
# loader's name, for the test programs: a program started from that folder takes it for AMD's library. It checks what
# rhi\rt\rt_rayregen.cpp hands over and denoises simply; it says nothing about AMD's picture. Never ship it.
# -Fsr: a FidelityFX SDK from 2.4 on with its denoisers folder (headers alone are used).
param([string]$Fsr = 'C:\F4Toolchain\fsr\sdk\Kits\FidelityFX')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $here))
$out = Join-Path $root 'rhi\out\rt\ffx_mock'; New-Item -ItemType Directory -Force $out | Out-Null
if (-not (Test-Path (Join-Path $Fsr 'denoisers\include\ffx_denoiser.h'))) { throw "no denoisers\include\ffx_denoiser.h under $Fsr" }
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
. (Join-Path $here '..\..\..\devtools\find_sdk.ps1')
$dxc = Find-SdkTool 'dxc.exe'; if (-not $dxc) { throw 'dxc.exe not found in the Windows SDK' }
foreach ($e in @(@('check', 'kFfxMockCheckCs'), @('temporal', 'kFfxMockTemporalCs'), @('blur', 'kFfxMockBlurCs'), @('finish', 'kFfxMockFinishCs'), @('keep', 'kFfxMockKeepCs'))) {
    & $dxc.FullName -nologo -T cs_6_5 -E $e[0] -O3 -Vn $e[1] -Fh (Join-Path $out "ffx_mock_$($e[0])_cs.h") (Join-Path $here 'ffx_mock.hlsl') | Out-Null
    if ($LASTEXITCODE) { throw "dxc failed on ffx_mock.hlsl $($e[0]) ($LASTEXITCODE)" }
}
$vars = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul'
$cl = $vars + ' && cl /nologo /LD /std:c++17 /O2 /MT /EHsc /W4 /D_CRT_SECURE_NO_WARNINGS /I"' + $Fsr + '" /I"' + $out + '" "' + $here + '\ffx_mock.cpp" /Fo"' + $out + '\\" /Fe"' + $out + '\amd_fidelityfx_loader_dx12.dll" /link /DEBUG:NONE /NOIMPLIB /NOEXP d3d12.lib'
cmd /c $cl
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }

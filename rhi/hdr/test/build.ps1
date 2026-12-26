# Builds rhi\out\hdr\hdr_test.exe (the offline checks of HDR output, docs\port\hdr_output.md section 8) and with -Run runs it.
#   powershell -File rhi\hdr\test\build.ps1 [-Run] [-Blobs <folder>] [-Gpu] [-Adapter NVIDIA]
# -Blobs: a folder holding the game's shader bytecode as <md5>.dxbc (devtools\shaders\extract.py writes .local\shaders\blobs):
#         the replacement shaders are then compared with the game's own. Game data: never inside the repository's tracked files.
# -Gpu:   part 5 as well: a hidden window and the layer's swap chain on the real adapter (reads the display's HDR state,
#         changes nothing of it), video memory and GPU times at 3840x2160. A few hundred full-screen draws: about a second.
param([switch]$Run, [string]$Blobs = '', [switch]$Gpu, [string]$Adapter = 'NVIDIA')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$rhi = Split-Path -Parent (Split-Path -Parent $here)
$out = Join-Path $rhi 'out\hdr'; New-Item -ItemType Directory -Force $out | Out-Null
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
$build = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 "' + $here + '\hdr_test.cpp" /Fo"' + $out + '\\" /Fe"' + $out + '\hdr_test.exe" /link /DEBUG:NONE d3d12.lib dxgi.lib d3d11.lib d3dcompiler.lib user32.lib'
cmd /c $build
if ($LASTEXITCODE) { throw "hdr_test build failed ($LASTEXITCODE)" }
# chain_test.exe: the HDR hook and the GGX hook on one CreatePixelShader entry, both orders (no graphics card, no game data)
$chain = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS "' + $here + '\chain_test.cpp" "' + $rhi + '\lighting\ggx_hook.cpp" /Fo"' + $out + '\\" /Fe"' + $out + '\chain_test.exe" /link /DEBUG:NONE d3dcompiler.lib user32.lib'
cmd /c $chain
if ($LASTEXITCODE) { throw "chain_test build failed ($LASTEXITCODE)" }
if ($Run) {
    $a = @(); if ($Blobs) { $a += '--blobs'; $a += $Blobs }; if ($Gpu) { $a += '--gpu'; $a += '--adapter'; $a += $Adapter }
    Push-Location $out; try { & (Join-Path $out 'hdr_test.exe') @a; $code = $LASTEXITCODE
        foreach ($order in '1', '2') { & (Join-Path $out 'chain_test.exe') $order $out; if ($LASTEXITCODE) { $code = 1 } } } finally { Pop-Location }
    exit $code
}
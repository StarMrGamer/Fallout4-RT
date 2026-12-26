# Builds the standalone frame generation test (rhi\fg\f4fg.cpp + fgtest.cpp) with the Visual Studio 2022 x64 toolset
# into rhi\out\fg\ (ignored by git), and copies NVIDIA's DLSS-FG runtime from the DLSS SDK beside it.
# -Dev takes the SDK's development build of the runtime (on-screen debug text and hot keys) instead of the release one.
param([string]$Dlss = 'C:\F4Toolchain\DLSS', [string]$Nvapi = 'C:\F4Toolchain\nvapi', [switch]$Dev)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$fg = Split-Path -Parent $here
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
if (-not (Test-Path "$Dlss\include\nvsdk_ngx_helpers_dlssg_d3d.h")) { throw "DLSS SDK with the frame generation headers not found at $Dlss" }
$out = Join-Path (Split-Path -Parent $fg) 'out\fg'; New-Item -ItemType Directory -Force $out | Out-Null
$vars = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul'
# NvAPI (Reflex, rhi\fg\f4reflex.cpp): headers and import library from the SDK folder, never copied into the repository. Without it -reflex reports unavailable.
$nv = Test-Path (Join-Path $Nvapi 'nvapi.h'); $nvInc = if ($nv) { ' /DF4REFLEX_NVAPI /I"' + $Nvapi + '"' } else { '' }; $nvLib = if ($nv) { ' "' + $Nvapi + '\amd64\nvapi64.lib"' } else { '' }
$cmd = $vars + ' && cl /nologo /std:c++17 /O2 /MT /EHsc /W4 /I"' + $Dlss + '\include"' + $nvInc + ' "' + $here + '\fgtest.cpp" "' + $fg + '\f4fg.cpp" "' + $fg + '\f4reflex.cpp" /Fo"' + $out + '\\" /Fe"' + $out +
       '\fgtest.exe" /link /DEBUG:NONE d3d12.lib dxgi.lib user32.lib gdi32.lib advapi32.lib d3dcompiler.lib "' + $Dlss + '\lib\Windows_x86_64\x64\nvsdk_ngx_s.lib"' + $nvLib
cmd /c $cmd
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
$kind = if ($Dev) { 'dev' } else { 'rel' }
Copy-Item (Join-Path $Dlss "lib\Windows_x86_64\$kind\nvngx_dlssg.dll") $out -Force   # NVIDIA's DLSS-FG runtime, loaded by NGX
Get-Item (Join-Path $out 'fgtest.exe') | Select-Object Name, Length, LastWriteTime

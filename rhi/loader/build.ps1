# Builds the loader, X3DAudio1_7.dll, into rhi\out\loader\ (loader.cpp says what it does).
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw "No Visual Studio with the C++ tools for x64 was found. In the Visual Studio Installer choose Modify and tick 'Desktop development with C++'." }
$out = Join-Path (Split-Path -Parent $here) 'out\loader'; New-Item -ItemType Directory -Force $out | Out-Null
cmd /c ('"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul && cl /nologo /std:c++17 /O2 /MT /W4 /LD "' + $here + '\loader.cpp" /Fo"' + $out + '\\" /Fe"' + $out + '\X3DAudio1_7.dll" /link /DEF:"' + $here + '\loader.def" user32.lib')
if ($LASTEXITCODE) { throw "the loader was not built ($LASTEXITCODE)" }

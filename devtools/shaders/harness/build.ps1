# Builds f4shadertest.exe (+ .pdb) with the Visual Studio 2022 x64 toolset into .local\shaders\harness\ (ignored by git).
# -OutDir <folder> builds somewhere else, e.g. while another process is running the main binary.
param([string]$OutDir = '')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$root = (Resolve-Path (Join-Path $here '..\..\..')).Path
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
$out = if ($OutDir) { $OutDir } else { Join-Path $root '.local\shaders\harness' }; New-Item -ItemType Directory -Force $out | Out-Null
$vars = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul'
$cmd = $vars + ' && cl /nologo /std:c++17 /O2 /Zi /MT /EHsc /W3 "' + $here + '\f4shadertest.cpp" /Fo"' + $out + '\\" /Fd"' + $out + '\f4shadertest_cl.pdb" /Fe"' + $out +
       '\f4shadertest.exe" /link /DEBUG /MAP:"' + $out + '\f4shadertest.map" /OPT:REF /OPT:ICF /PDB:"' + $out + '\f4shadertest.pdb" d3d12.lib dxgi.lib dxguid.lib'
cmd /c $cmd
if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
Get-Item (Join-Path $out 'f4shadertest.exe') | Select-Object Name, Length, LastWriteTime

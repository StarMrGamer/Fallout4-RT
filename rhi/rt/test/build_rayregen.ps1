# The tests of AMD's Ray Regeneration (rhi\rt\rt_rayregen.h; docs\port\fsr_rayregen.md) on a card AMD's library does not run on: builds the
# stand-in for the library (build_ffx_mock.ps1) and rt_test, lights_test and refl_test beside it, in rhi\out\rt\ffx_mock\.
#   rt_test.exe -rayregen       the sun's shadows and the indirect light
#   lights_test.exe -rayregen   the lamps
#   refl_test.exe               with RT_RAYREGEN=1 the reflections by themselves, with 2 in one call with the indirect light
# -Run runs all four from the repository root (3840 x 2160 and 2560 x 1440 in it; the reflections at 1920 x 1080). Some of refl_test's bounds
# on sharpness were set for the pass's own filter and do not hold for the stand-in's: -Run stops only at a broken rule.
# On a Radeon RX 9000 the same programs take AMD's own library: copy its two DLLs over the stand-in's.
# The headers come from build.ps1 and build_refl.ps1, which are run first; -Quick leaves them as they are.
param([switch]$Run, [switch]$Quick, [string]$Fsr = 'C:\F4Toolchain\fsr\sdk\Kits\FidelityFX')
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path; $rt = Split-Path -Parent $here
$root = Split-Path -Parent (Split-Path -Parent $rt)
$out = Join-Path $root 'rhi\out\rt'; $dir = Join-Path $out 'ffx_mock'
if (-not $Quick) { & (Join-Path $here 'build.ps1'); & (Join-Path $here 'build_refl.ps1') -Fsr $Fsr }
& (Join-Path $here 'build_ffx_mock.ps1') -Fsr $Fsr
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
$vars = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul'
$opt = '/nologo /std:c++17 /O2 /MT /EHsc /W4 /wd4505 /D_CRT_SECURE_NO_WARNINGS /DF4RHI_RAYREGEN /I"' + $Fsr + '" /I"' + $out + '"'
$src = { param($names) ($names | ForEach-Object { ' "' + (Join-Path $rt $_) + '"' }) -join '' }
$common = @('rt_passes.cpp', 'rt_rayregen.cpp', 'rt_reflect.cpp', 'rt_nrd.cpp')
$jobs = foreach ($p in @(@('rt_test', @('rt_restir_gi.cpp', 'rt_cache.cpp')), @('lights_test', @()), @('refl_test', @()))) {
    $obj = Join-Path $dir $p[0]; New-Item -ItemType Directory -Force $obj | Out-Null
    $cl = 'call ' + $vars + ' && cl ' + $opt + ' "' + $here + '\' + $p[0] + '.cpp"' + (& $src ($common + $p[1])) + ' /Fo"' + $obj + '\\" /Fe"' + $dir + '\' + $p[0] + '.exe" /link /DEBUG:NONE d3d12.lib dxgi.lib dxguid.lib d3dcompiler.lib'
    $bat = Join-Path $obj 'build.bat'; [IO.File]::WriteAllText($bat, "@echo off`r`n" + $cl.Replace('%', '%%') + "`r`nexit /b %errorlevel%`r`n")   # the three at once
    $j = Start-Process cmd.exe -ArgumentList ('/c ""' + $bat + '" > "' + $obj + '\build.log" 2>&1"') -WindowStyle Hidden -PassThru; $null = $j.Handle; [pscustomobject]@{ Name = $p[0]; Process = $j; Log = (Join-Path $obj 'build.log') }
}
foreach ($j in $jobs) { $j.Process.WaitForExit(); Get-Content $j.Log; if ($j.Process.ExitCode) { throw "build of $($j.Name) failed ($($j.Process.ExitCode))" } }
function Start-Test([string]$exe, [string[]]$arguments, [bool]$must = $true) { & (Join-Path $dir $exe) @arguments; if ($must -and $LASTEXITCODE) { throw "$exe $arguments failed ($LASTEXITCODE)" } }
if ($Run) { Push-Location $root; $env:FFX_MOCK_STRICT = '1'; try {
    Start-Test 'rt_test.exe' @('.local\rayregen', '-rayregen')
    Start-Test 'rt_test.exe' @('.local\rayregen_dlss', '-rayregen', '-render', '2560', '1440')
    Start-Test 'lights_test.exe' @('.local\rayregen_lamps', '-rayregen')
    foreach ($m in '1', '2') { $env:RT_RAYREGEN = $m; Start-Test 'refl_test.exe' @(".local\rayregen_refl$m") $false }
} finally { $env:RT_RAYREGEN = $null; $env:FFX_MOCK_STRICT = $null; Pop-Location } }

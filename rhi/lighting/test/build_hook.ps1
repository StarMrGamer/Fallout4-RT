# Builds and runs the offline test of the shader hook (rhi\lighting\ggx_hook.cpp) on a Direct3D 11 device. Writes
# only under .local\ggx\ (ignored by git). Needs the game's shaders extracted (test\build.ps1 does that).
#
#   powershell -File rhi\lighting\test\build_hook.ps1
#
# Steps: 1 the built-in table and a second set (make_table.ps1); 2 hook_test.exe = hook_test.cpp + ggx_hook.cpp, the
# hook compiled with the warning level of the DLL build; 3 run it once in each mode; 4 the same checks (without the
# pictures) on the device of the native layer.
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$lighting = Split-Path -Parent $here
$repo = Split-Path -Parent (Split-Path -Parent $lighting)
$local = Join-Path $repo '.local\ggx'
$table = Join-Path $local 'table'
$out = Join-Path $local 'hook'
New-Item -ItemType Directory -Force $out | Out-Null
if (-not (Test-Path (Join-Path $local 'sh\manifest.tsv'))) { throw 'run rhi\lighting\test\build.ps1 first: the game''s shaders are not extracted' }
powershell -NoProfile -File (Join-Path $lighting 'make_table.ps1'); if ($LASTEXITCODE) { throw 'make_table failed' }
powershell -NoProfile -File (Join-Path $lighting 'make_table.ps1') -Tag oren -Defines GGX_DIFFUSE_MODEL=2; if ($LASTEXITCODE) { throw 'make_table failed' }
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = & $vswhere -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio C++ tools not found' }
$vars = '"' + $vs + '\VC\Auxiliary\Build\vcvars64.bat" >nul'
$build = $vars + ' && cl /nologo /c /std:c++17 /O2 /MT /EHsc /W4 /WX /D_CRT_SECURE_NO_WARNINGS /I"' + $table + '" "' + $lighting + '\ggx_hook.cpp" /Fo"' + $out + '\ggx_hook.obj"' +
         ' && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS "' + $here + '\hook_test.cpp" "' + $out + '\ggx_hook.obj" /Fo"' + $out + '\\" /Fe"' + $out +
         '\hook_test.exe" /link /DEBUG:NONE d3d11.lib dxgi.lib d3dcompiler.lib user32.lib'
cmd /c $build
if ($LASTEXITCODE) { throw "hook test build failed ($LASTEXITCODE)" }
$failed = 0
foreach ($mode in '1', '2') {
    & (Join-Path $out 'hook_test.exe') $lighting (Join-Path $local 'sh') $out $mode (Join-Path $table 'ggx_oren.pack')
    if ($LASTEXITCODE) { $failed++ }
}
# the same on the device of the native layer (rhi\native), the one the game gets with F4RHI_MODE=native
$rhi = Split-Path -Parent $lighting
$build = $vars + ' && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS "' + $here + '\hook_native_test.cpp" "' + $rhi + '\native\n11.cpp" "' + $out + '\ggx_hook.obj" /Fo"' + $out + '\\" /Fe"' + $out +
         '\hook_native_test.exe" /link /DEBUG:NONE d3d11.lib d3d12.lib dxgi.lib d3dcompiler.lib user32.lib advapi32.lib'
cmd /c $build
if ($LASTEXITCODE) { throw "native hook test build failed ($LASTEXITCODE)" }
foreach ($mode in '1', '2') {
    & (Join-Path $out 'hook_native_test.exe') (Join-Path $local 'sh') $out $mode (Join-Path $table 'ggx_oren.pack')
    if ($LASTEXITCODE) { $failed++ }
}
if ($failed) { throw "hook_test reported failures; see $out\hook_report_*.txt" }
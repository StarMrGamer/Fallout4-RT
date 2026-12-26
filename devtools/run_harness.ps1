# Runs rhi\out\f4rhi_test.exe with a time limit and prints its verdict (and every failed check).
# The harness reads pixels off the screen, and a sleeping display shows nothing (every screen check then reads white), so the
# display is woken first with a one-pixel mouse movement there and back.
param([int]$TimeoutSeconds = 90)
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
Add-Type @'
using System; using System.Runtime.InteropServices;
public class F4Wake { [DllImport("user32.dll")] public static extern void mouse_event(uint f, int dx, int dy, uint d, UIntPtr e); }
'@
[F4Wake]::mouse_event(1, 1, 0, 0, [UIntPtr]::Zero); [F4Wake]::mouse_event(1, -1, 0, 0, [UIntPtr]::Zero); Start-Sleep 4
$out = Join-Path $env:TEMP 'f4rhi_test_out.txt'
$p = Start-Process (Join-Path $root 'rhi\out\f4rhi_test.exe') -WorkingDirectory (Join-Path $root 'rhi\out') -PassThru -RedirectStandardOutput $out
if (-not $p.WaitForExit($TimeoutSeconds * 1000)) { Stop-Process -Id $p.Id -Force; 'HARNESS TIMEOUT' }
Get-Content $out | Select-String 'FAILED|passed|not run|not in the foreground'| ForEach-Object { $_.Line }

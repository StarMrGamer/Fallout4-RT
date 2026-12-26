# Unattended in-game test: starts the staged game, presses Enter at the main menu until the latest save is in the world
# (seen in f4rhi.log), lets it run, then closes the copy it started. The debug view named by -View is on from the start
# and the DLL saves frame captures to <folder>\f4rhi_shots\.
#
# usage: powershell -File devtools\run_game_test.ps1 [-View 5] [-Seconds 30] [-Folder C:\FO4_dx12] [-Keys '{...}']
# Prints the log lines of interest; captures are converted to PNG in -Out.
param([int]$View = 5, [int]$Seconds = 30, [string]$Folder = 'C:\FO4_dx12', [string]$Out = '', [int]$LoadTimeout = 240, [string]$InWorld = 'world: in view',
      [hashtable]$Env = @{}, [string[]]$Console = @(), [int[]]$Taps = @(), [string]$Until = '',
      [switch]$TakeInput)   # default: F4RHI_BACKGROUND=1, the game window is never activated and no key is sent (menus are driven by F4RHI_CONSOLE_MENU / F4RHI_CONSOLE).
                             # -TakeInput: the old way, the window is brought to the foreground and Enter / -Console / -Taps are typed into it; only on a machine nobody is using   # -Console: console commands typed once the world is up, e.g. 'set gamehour to 10'
$ErrorActionPreference = 'Stop'
if (Get-Process Fallout4 -ErrorAction SilentlyContinue) { throw 'a copy of the game is already running; not starting another' }
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class F4Keys {
    [StructLayout(LayoutKind.Sequential)] struct KEYBDINPUT { public ushort wVk, wScan; public uint dwFlags, time; public IntPtr dwExtraInfo; }
    [StructLayout(LayoutKind.Explicit, Size = 40)] struct INPUT { [FieldOffset(0)] public uint type; [FieldOffset(8)] public KEYBDINPUT ki; }
    [DllImport("user32.dll")] static extern uint SendInput(uint n, INPUT[] inputs, int size);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    const string Row = "1234567890-=\0\0qwertyuiop[]\0\0asdfghjkl;\0`\0\\zxcvbnm,./";   // scancodes 2.. in keyboard order
    public static void Type(string text) {
        foreach (char ch in text.ToLowerInvariant()) { if (ch == ' ') { Tap(0x39); } else { int k = Row.IndexOf(ch); if (k >= 0) Tap((ushort)(k + 2)); } System.Threading.Thread.Sleep(40); }
    }
    // Watcher for runs without -TakeInput: samples the foreground window and the cursor clip ten times a second.
    [StructLayout(LayoutKind.Sequential)] struct RECT { public int l, t, r, b; }
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] static extern bool GetClipCursor(out RECT r);
    [DllImport("user32.dll")] static extern int GetSystemMetrics(int i);
    public static bool Tripped; public static int Samples, GameForeground, Clipped; static volatile bool stop; static System.Threading.Thread thread;
    public static void Watch(uint gamePid) {
        Samples = GameForeground = Clipped = 0; stop = false; Tripped = false;
        thread = new System.Threading.Thread(() => { while (!stop) { uint pid; GetWindowThreadProcessId(GetForegroundWindow(), out pid); ++Samples; if (pid == gamePid && ++GameForeground == 10) { Tripped = true; try { System.Diagnostics.Process.GetProcessById((int)gamePid).Kill(); } catch { } }   // a second in the foreground: the run is ended
            RECT r; if (GetClipCursor(out r) && (r.r - r.l) < GetSystemMetrics(78) && (r.r - r.l) < GetSystemMetrics(0)) ++Clipped; System.Threading.Thread.Sleep(100); } });
        thread.IsBackground = true; thread.Start();
    }
    public static string StopWatch() { stop = true; if (thread != null) thread.Join(1000); return (Tripped ? "THE GAME TOOK THE FOREGROUND: its process was ended by the watcher. " : "") + "input watch: " + Samples + " samples; the game's window was the foreground window in " + GameForeground + ", the cursor was clipped to less than a screen in " + Clipped; }
    // Start for runs without -TakeInput: the game is created suspended and f4rhi.dll is loaded into it before its first
    // instruction, so the DLL's F4RHI_BACKGROUND replacements are in place before the game makes its window (left to
    // itself the game loads the DLL only when it creates its device, after the window has been shown and activated).
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct STARTUPINFO { public int cb; public string reserved, desktop, title; public int x, y, xs, ys, xc, yc, fill, flags; public short show, r2; public IntPtr r3, i, o, e; }
    [StructLayout(LayoutKind.Sequential)] struct PROCESS_INFORMATION { public IntPtr process, thread; public uint pid, tid; }
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool CreateProcessW(string app, System.Text.StringBuilder cmd, IntPtr pa, IntPtr ta, bool inherit, uint flags, IntPtr env, string dir, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr VirtualAllocEx(IntPtr p, IntPtr a, UIntPtr size, uint type, uint protect);
    [DllImport("kernel32.dll", SetLastError = true)] static extern bool WriteProcessMemory(IntPtr p, IntPtr a, byte[] b, UIntPtr n, out UIntPtr written);
    [DllImport("kernel32.dll", SetLastError = true)] static extern IntPtr CreateRemoteThread(IntPtr p, IntPtr sa, UIntPtr stack, IntPtr start, IntPtr arg, uint flags, out uint tid);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr GetModuleHandleW(string n);
    [DllImport("kernel32.dll", CharSet = CharSet.Ansi)] static extern IntPtr GetProcAddress(IntPtr m, string n);
    [DllImport("kernel32.dll")] static extern uint WaitForSingleObject(IntPtr h, uint ms);
    [DllImport("kernel32.dll")] static extern bool GetExitCodeThread(IntPtr h, out uint code);
    [DllImport("kernel32.dll")] static extern uint ResumeThread(IntPtr h);
    [DllImport("kernel32.dll", SetLastError = true)] static extern uint QueueUserAPC(IntPtr fn, IntPtr thread, IntPtr arg);
    [DllImport("kernel32.dll")] static extern bool TerminateProcess(IntPtr h, uint code);
    [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
    public static uint StartWithDll(string exe, string dir, string dll) {
        var si = new STARTUPINFO(); si.cb = Marshal.SizeOf(typeof(STARTUPINFO)); si.flags = 1; si.show = 4;   // STARTF_USESHOWWINDOW, SW_SHOWNOACTIVATE
        PROCESS_INFORMATION pi;
        if (!CreateProcessW(exe, new System.Text.StringBuilder("\"" + exe + "\""), IntPtr.Zero, IntPtr.Zero, false, 4 /* CREATE_SUSPENDED */, IntPtr.Zero, dir, ref si, out pi)) throw new Exception("CreateProcess failed, " + Marshal.GetLastWin32Error());
        try {
            byte[] path = System.Text.Encoding.Unicode.GetBytes(dll + "\0"); UIntPtr n;
            IntPtr mem = VirtualAllocEx(pi.process, IntPtr.Zero, (UIntPtr)path.Length, 0x3000, 4);
            if (mem == IntPtr.Zero || !WriteProcessMemory(pi.process, mem, path, (UIntPtr)path.Length, out n)) throw new Exception("could not write the DLL's path into the new process, " + Marshal.GetLastWin32Error());
            // Queued to the suspended first thread: it runs when the loader has finished with the executable's own imports, before the entry point.
            IntPtr load = GetProcAddress(GetModuleHandleW("kernel32.dll"), "LoadLibraryW"); if (load == IntPtr.Zero) throw new Exception("LoadLibraryW not found");
            if (QueueUserAPC(load, pi.thread, mem) == 0) throw new Exception("could not queue the DLL load, " + Marshal.GetLastWin32Error());
            ResumeThread(pi.thread);
        } catch { TerminateProcess(pi.process, 1); throw; } finally { CloseHandle(pi.thread); CloseHandle(pi.process); }
        return pi.pid;
    }
    public static void Tap(ushort scan) {
        var i = new INPUT[1]; i[0].type = 1; i[0].ki.wScan = scan; i[0].ki.dwFlags = 8;   // scancode
        SendInput(1, i, 40); System.Threading.Thread.Sleep(80); i[0].ki.dwFlags = 8 | 2; SendInput(1, i, 40);
    }
}
'@
function Test-LogMatch($path, $pattern) {   # the game holds the log open for writing; read it with full sharing
    if (-not (Test-Path $path)) { return $false }
    try {
        $fs = New-Object IO.FileStream($path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
        try { $text = (New-Object IO.StreamReader($fs)).ReadToEnd() } finally { $fs.Dispose() }
        return [regex]::IsMatch($text, $pattern)
    } catch { return $false }
}
$log = Join-Path $Folder 'f4rhi.log'; $shots = Join-Path $Folder 'f4rhi_shots'
if (Test-Path $shots) { Remove-Item (Join-Path $shots '*.bmp') -Force -ErrorAction SilentlyContinue }
# F4RHI_DEFAULTS=0: a test launch runs exactly the switches it names (unset = off), as before f4rhi.dll had the play
# configuration built in. To test the built-in defaults themselves (the release): -Env @{ F4RHI_DEFAULTS = '1' } and no other switch.
$env:F4RHI_DEFAULTS = '0'
$env:F4RHI_MODE = $null; $env:F4RHI_VIEW = "$View"; $env:F4RHI_ALWAYSACTIVE = '1'; $env:F4RHI_BACKGROUND = if ($TakeInput) { $null } elseif ($env:F4RHI_BACKGROUND -eq '2') { '2' } else { '1' }   # 2 (set by the caller): window in front, still not activated
if (-not $TakeInput -and ($Console.Count -or $Taps.Count)) { throw '-Console and -Taps type into the game and need -TakeInput; use -Env @{ F4RHI_CONSOLE = ... } instead' }
foreach ($k in $Env.Keys) { Set-Item "env:$k" $Env[$k] }
if ($TakeInput) { $p = Start-Process (Join-Path $Folder 'Fallout4.exe') -WorkingDirectory $Folder -PassThru }
else { $p = Get-Process -Id ([F4Keys]::StartWithDll((Join-Path $Folder 'Fallout4.exe'), $Folder, (Join-Path $Folder 'f4rhi.dll'))) }
"started the game, process $($p.Id)"; if (-not $TakeInput) { [F4Keys]::Watch([uint32]$p.Id) }
$reached = $false; $start = Get-Date
try {
    Start-Sleep 25
    while (-not $p.HasExited -and ((Get-Date) - $start).TotalSeconds -lt $LoadTimeout) {
        if (Test-LogMatch $log $InWorld) { $reached = $true; break }
        $p.Refresh()
        if ($TakeInput -and $p.MainWindowHandle -ne [IntPtr]::Zero) {
            if ([F4Keys]::GetForegroundWindow() -ne $p.MainWindowHandle) { [void][F4Keys]::SetForegroundWindow($p.MainWindowHandle); Start-Sleep -Milliseconds 300 }
            if ([F4Keys]::GetForegroundWindow() -eq $p.MainWindowHandle) { [F4Keys]::Tap(0x1c) }   # Enter, only while the game has the keyboard
        }
        Start-Sleep 4
    }
    if ($reached -and $Console.Count) {
        Start-Sleep 12; $p.Refresh()   # the save's fade-in has to finish before the console key is taken
        if ([F4Keys]::GetForegroundWindow() -ne $p.MainWindowHandle) { [void][F4Keys]::SetForegroundWindow($p.MainWindowHandle); Start-Sleep -Milliseconds 400 }
        if ([F4Keys]::GetForegroundWindow() -eq $p.MainWindowHandle) {   # keys go to whichever window has the keyboard: only type when that is the game
            [F4Keys]::Tap(0x29); Start-Sleep -Milliseconds 900
            foreach ($c in $Console) { if ([F4Keys]::GetForegroundWindow() -eq $p.MainWindowHandle) { [F4Keys]::Type($c); [F4Keys]::Tap(0x1c); Start-Sleep -Milliseconds 500 } }
            [F4Keys]::Tap(0x29); "console: $($Console -join '; ')"
        } else { 'console commands not typed: the game did not have the keyboard' }
    }
    if ($reached -and $Taps.Count) {   # -Taps: key scancodes pressed once the world is up (0x2f is V, the third-person toggle)
        Start-Sleep 3; $p.Refresh()
        if ([F4Keys]::GetForegroundWindow() -ne $p.MainWindowHandle) { [void][F4Keys]::SetForegroundWindow($p.MainWindowHandle); Start-Sleep -Milliseconds 400 }
        foreach ($t in $Taps) { if ([F4Keys]::GetForegroundWindow() -eq $p.MainWindowHandle) { [F4Keys]::Tap([uint16]$t); Start-Sleep -Milliseconds 700 } }
    }
    # -Until <regex>: the run ends as soon as the log has a line that matches (e.g. 'console: list finished'), after -Seconds at the latest
    if ($reached -and $Until) { "in the world after $([int]((Get-Date) - $start).TotalSeconds) s; running until '$Until' is in the log, $Seconds s at most"; $t0 = Get-Date; while (-not $p.HasExited -and ((Get-Date) - $t0).TotalSeconds -lt $Seconds -and -not (Test-LogMatch $log $Until)) { Start-Sleep 2 }; "ran $([int]((Get-Date) - $t0).TotalSeconds) s" }
    elseif ($reached) { "in the world after $([int]((Get-Date) - $start).TotalSeconds) s; running $Seconds s"; Start-Sleep $Seconds }
    else { 'the world was not reached' }
} finally {
    if (-not $TakeInput) { [F4Keys]::StopWatch() }
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force; [void]$p.WaitForExit(20000); Start-Sleep 2; "closed process $($p.Id)" } else { "the game had already exited, code $($p.ExitCode)" }
    $env:F4RHI_DEFAULTS = $null; $env:F4RHI_VIEW = $null; $env:F4RHI_ALWAYSACTIVE = $null; $env:F4RHI_BACKGROUND = $null; foreach ($k in $Env.Keys) { Set-Item "env:$k" $null }
}
if ($Out) {
    New-Item -ItemType Directory -Force $Out | Out-Null; Add-Type -AssemblyName System.Drawing
    Get-ChildItem (Join-Path $shots '*.bmp') -ErrorAction SilentlyContinue | ForEach-Object {
        $b = [System.Drawing.Image]::FromFile($_.FullName); $b.Save((Join-Path $Out ($_.BaseName + '.png')), [System.Drawing.Imaging.ImageFormat]::Png); $b.Dispose() }
    "captures: $((Get-ChildItem (Join-Path $Out '*.png') -ErrorAction SilentlyContinue | Measure-Object).Count) in $Out"
}

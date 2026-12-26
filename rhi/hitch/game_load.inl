// game_load.inl: three switches for the game's own loading code, each asked for by a changed function of the executable
// and each off by default. Part of f4rhi.cpp (included before F4RHI_Frame). docs\port\CHANGES.md 3.12; dev notes hitches.md, "The game's share".
//
// F4RHI_GAME_TEXPACE=<count>[,<MB>]   streamed-texture upgrades a frame. The game's texture streamer upgrades one
//     texture at a time, as fast as it can read them (BSGraphics::LoadTextureData 0x141d37190 -> the creator thread's
//     CreateDeferredTextureCopyRequested 0x141d4aaa0), so a slow frame gets hundreds of creates. With the switch the
//     thread that asks for an upgrade waits for the next present once <count> upgrades (or <MB> megabytes, when given)
//     have been asked for since the last one. It never waits longer than 25 ms, never on the presenting thread, and when
//     a wait runs out (nothing is presenting: a load, a menu that waits for textures) it stops pacing until the next
//     present. First creates of a texture are not paced, only upgrades of one that is already shown, and lowered
//     textures (BSGraphics::Renderer::TextureDegrade 0x141d36590, which queues its copy without waiting for it: a
//     wave of them reaches the creator thread at once). Those are counted with size 0.
// F4RHI_GAME_TEXSWAPS=<count>         upgraded textures swapped in a frame on the render thread (the game's own figure
//     is 32, the unsigned at exe+0x3851a50; FUN_141d4b580). 1 to 1024.
// F4RHI_GAME_LOADPOLL=<ms>            IOManager::LoadQueuedPriority 0x141ca3a10 sleeps 50 ms between looks at its queues
//     while files are still being read. With the switch the 50 ms are slept in slices of <ms> (1 to 25) and the sleep
//     ends as soon as a finished file waits for post-processing or nothing is queued any more.
// F4RHI_GAME_SHIFTLOG=<ms>            a probe, changes nothing: TES::HandleQueuedLoadedAreaShift 0x1400f5d60 (the last
//     job of a frame; the main thread waits for it at the end of the frame) reports its parts, and one log line is
//     written for every loaded-area shift, and for every one-cell attach or detach step, that took <ms> or more.
namespace texahead { static void Queued(); }   // tex_ahead.inl
namespace gameload {

struct Config { unsigned paceCount = 0; unsigned long long paceBytes = 0; unsigned swaps = 0, pollMs = 0; double shiftMs = 0; };
static const Config& Cfg()
{
    static const Config c = [] {
        Config v; char e[64];
        if (GetEnvironmentVariableA("F4RHI_GAME_TEXPACE", e, sizeof e)) {
            char* end = nullptr; const unsigned long n = strtoul(e, &end, 10); v.paceCount = n > 100000 ? 100000u : (unsigned)n;
            if (v.paceCount && end && *end == ',') { const double mb = atof(end + 1); if (mb > 0 && mb < 65536) v.paceBytes = (unsigned long long)(mb * 1048576.0); }
        }
        if (GetEnvironmentVariableA("F4RHI_GAME_TEXSWAPS", e, sizeof e)) { const unsigned long n = strtoul(e, nullptr, 10); v.swaps = n > 1024 ? 1024u : (unsigned)n; }
        if (GetEnvironmentVariableA("F4RHI_GAME_LOADPOLL", e, sizeof e)) { const unsigned long n = strtoul(e, nullptr, 10); v.pollMs = n > 25 ? 25u : (unsigned)n; }
        if (GetEnvironmentVariableA("F4RHI_GAME_SHIFTLOG", e, sizeof e)) { const double ms = atof(e); v.shiftMs = ms > 0 && ms < 100000 ? ms : 0; }
        return v;
    }();
    return c;
}

struct Pace {
    SRWLOCK lock = SRWLOCK_INIT; CONDITION_VARIABLE next = CONDITION_VARIABLE_INIT;
    unsigned long long frame = 0, bytes = 0; unsigned count = 0; bool stalled = false;   // under lock
    std::atomic<DWORD> presenter{ 0 };
    // since the last log line (under lock)
    unsigned long long asked = 0, waits = 0, timeouts = 0; double waitedMs = 0, longestMs = 0; unsigned mostInFrame = 0;
};
static Pace p;

// Every present of the game (F4RHI_Frame, the presenting thread).
static void Frame()
{
    const Config& c = Cfg();
    static bool said = false;
    if (!said) { said = true; if (c.paceCount || c.swaps || c.pollMs || c.shiftMs) Log("gameload: texture upgrades a frame %u (%.0f MB; 0 = no limit), texture swaps a frame %u (0 = the game's 32), load poll slice %u ms (0 = the game's 50 ms sleep), shift log from %.1f ms (0 = off)", c.paceCount, c.paceBytes / 1048576.0, c.swaps, c.pollMs, c.shiftMs); }
    if (!c.paceCount) return;
    p.presenter.store(GetCurrentThreadId(), std::memory_order_relaxed);
    AcquireSRWLockExclusive(&p.lock);
    if (p.count > p.mostInFrame) p.mostInFrame = p.count;
    ++p.frame; p.count = 0; p.bytes = 0; p.stalled = false;
    const bool report = (p.frame % 3600) == 0 && p.asked != 0;
    const unsigned long long asked = p.asked, waits = p.waits, timeouts = p.timeouts; const double waited = p.waitedMs, longest = p.longestMs; const unsigned most = p.mostInFrame;
    if (report) { p.asked = p.waits = p.timeouts = 0; p.waitedMs = p.longestMs = 0; p.mostInFrame = 0; }
    ReleaseSRWLockExclusive(&p.lock);
    WakeAllConditionVariable(&p.next);
    if (report) Log("gameload: texture upgrades and lowerings in 3600 presents: %llu asked for, %llu waited for the next present (%.0f ms in all, longest %.1f ms, %llu ran out), most in one frame %u", asked, waits, waited, longest, timeouts, most);
}

// The thread that is about to ask the creator thread for an upgraded texture of `bytes` bytes.
static void TexturePace(unsigned bytes)
{
    const Config& c = Cfg();
    if (!c.paceCount || GetCurrentThreadId() == p.presenter.load(std::memory_order_relaxed)) return;
    const double t0 = NowMs(); bool waited = false, ranOut = false;
    AcquireSRWLockExclusive(&p.lock);
    for (;;) {
        const bool room = p.count < c.paceCount && (!c.paceBytes || p.count == 0 || p.bytes + bytes <= c.paceBytes);   // the first of a frame always goes, whatever its size
        if (room || p.stalled) break;
        const double left = 25.0 - (NowMs() - t0);
        if (left < 1.0) { p.stalled = true; ranOut = true; break; }
        waited = true;
        SleepConditionVariableSRW(&p.next, &p.lock, (DWORD)left, 0);
    }
    ++p.count; p.bytes += bytes; ++p.asked;
    if (waited) { const double ms = NowMs() - t0; ++p.waits; p.waitedMs += ms; if (ms > p.longestMs) p.longestMs = ms; if (ranOut) ++p.timeouts; }
    ReleaseSRWLockExclusive(&p.lock);
}

// The shift probe. One thread at a time is in the game's function (it is one job), so plain statics.
// Stages: 0 a shift begins; 1 queued attaches and detaches flushed; 2 loader tasks post-processed, cancelled or waited
// for; 3 grid moved and loaded (GridArrayLoad); 4 grass of the row that left, edge visibility; 5 unused textures
// purged; 6 distant terrain updated; 7 the shift is over (visibility data); 8 / 9 around the one-cell step of a frame.
static void Shift(int stage)
{
    const double least = Cfg().shiftMs; if (!least) return;
    static double start = 0, prev = 0, part[8] = {}, stepStart = 0; static unsigned long long shifts = 0; static bool open = false;
    const double now = NowMs();
    if (stage == 0) { start = prev = now; for (double& v : part) v = 0; open = true; return; }
    if (stage >= 1 && stage <= 7) {
        if (!open) return;
        part[stage] += now - prev; prev = now;
        if (stage == 7) {
            open = false; ++shifts; const double total = now - start;
            if (total >= least) Log("gameload: shift %llu at present %llu took %.1f ms on thread %lu: flush of queued cells %.1f, loader tasks %.1f, grid load %.1f, grass and edges %.1f, texture purge %.1f, distant terrain %.1f, visibility and the rest %.1f",
                shifts, (unsigned long long)g_presentIndex, total, GetCurrentThreadId(), part[1], part[2], part[3], part[4], part[5], part[6], part[7]);
        }
        return;
    }
    if (stage == 8) { stepStart = now; return; }
    if (stage == 9 && stepStart) { const double ms = now - stepStart; stepStart = 0; if (ms >= least) Log("gameload: one-cell attach or detach step at present %llu took %.1f ms on thread %lu", (unsigned long long)g_presentIndex, ms, GetCurrentThreadId()); }
}

}   // namespace gameload

// Told by TES::HandleQueuedLoadedAreaShift 0x1400f5d60 where it is (stages above). Nothing unless F4RHI_GAME_SHIFTLOG.
extern "C" __declspec(dllexport) void __cdecl F4RHI_GameShift(int stage) { gameload::Shift(stage); }

// Asked by BSGraphics::LoadTextureData 0x141d37190 before it queues the upgrade of a texture that is already shown, and
// by BSGraphics::Renderer::TextureDegrade 0x141d36590 before it queues a lowered one (bytes 0).
extern "C" __declspec(dllexport) void __cdecl F4RHI_GameTexPace(unsigned int bytes) { if (bytes) texahead::Queued(); gameload::TexturePace(bytes); }
// Asked by FUN_141d4b580 (the render thread's swap of upgraded textures) once a call. 0: the game's own count.
extern "C" __declspec(dllexport) unsigned int __cdecl F4RHI_GameTexSwaps(void) { return gameload::Cfg().swaps; }
// Asked by IOManager::LoadQueuedPriority 0x141ca3a10 once a call. 0: the game's own 50 ms sleep.
extern "C" __declspec(dllexport) unsigned int __cdecl F4RHI_GameLoadPoll(void) { return gameload::Cfg().pollMs; }

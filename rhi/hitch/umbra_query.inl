// umbra_query.inl: the game's Umbra visibility query (BSPrecomputedVisibility::MultiCellVisibilityData, LaunchQuery
// 0x1427ae2f0 and DoQuery 0x1427ae4b0), timed, and three ways to shorten the main thread's stay in DoQuery. Part of
// f4rhi.cpp. docs\port\umbra_query.md has how the query works and what each switch is expected to give.
// Every switch is off in the code and nothing here does anything when none is set (the play configuration in options\options.h sets F4RHI_UMBRA_NOSHADOW=1 and F4RHI_UMBRA_JOBS=6); all of them need a game executable
// that calls F4RHI_Umbra (include\f4rhi_umbra.h), an older one never asks.
//
//   F4RHI_UMBRA_STATS=1     a log line every 600 frames: what DoQuery cost the main thread and how much of that was the
//                           wait for the view query's slices, when the slices started and ended after their launch, and
//                           the shadow / rain part with its own wait.
//   F4RHI_UMBRA_NOSHADOW=1  the sun's shadow-caster query (the second half of DoQuery: Umbra's shadow culler, five
//                           slices of which the main thread runs one and waits for four, then the dynamic objects
//                           against the culler) is left out on a frame after one whose sun cascades were neither drawn
//                           nor accumulated (F4RHI_SUNCASCADES with bits 1, 2, 4 and 16, as plan 95 answers while the
//                           caster feed runs). Its only reader is the sun's BSShadowDirectionalLight::AccumulateFromLists
//                           (0x1428ca7d0, through 0x14280a160), which such a frame does not call. CAN SHOW: on the one
//                           frame where the cascades come back (the mask failed, the sun stopped being drawn through
//                           this path) the game's cascades are accumulated from empty previs lists: sun shadows of
//                           precombined statics missing for that frame. Nothing in the main view changes.
//   F4RHI_UMBRA_EARLY=1     Main::OnIdle launches the view query just before it wakes the thread that submits the
//                           frame's job lists instead of just after: the query's four slices are claimed by the six
//                           primary job threads before the frame's lists (six claims each) are. Same camera, same
//                           query, same result; the frame's lists start up to four threads short for the query's length.
//   F4RHI_UMBRA_JOBS=N      5 to 8: the view query in N screen tiles instead of 4 (Umbra's own split: 2x2 tiles become
//                           3x2 for 6, 4x2 for 8), on up to 6 job threads. The result is the union of the tiles'
//                           results, as with 4; each tile is conservative, so nothing visible is dropped, but which
//                           hidden objects are still reported can differ at tile borders (a few draws more or fewer).
//                           About 0.17 MB a tile more memory; the game's own four-tile array is kept and never freed.
namespace umbraq {

enum { kEarly = 0, kWantJobs, kLaunch, kJobs, kSliceBegin, kSliceEnd, kEnter, kSkipShadow, kWaitBegin, kWaitEnd, kShadowBegin, kShadowWaitBegin, kShadowWaitEnd, kShadowEnd, kExit };
enum { kMaxJobs = 8 };

static struct State {
    bool stats = false, early = false, noShadow = false; int jobs = 0;
    std::atomic<int> launched{ 0 };            // tiles of the query that is out (0: none was launched through here)
    std::atomic<UINT64> noAccumAt{ 0 };        // g_presentIndex + 1 of the last frame whose sun cascades were left out whole (F4RHI_SunShadows stage 2)
    LONGLONG freq = 1, tLaunch = 0, tEnter = 0, tWait = 0, tShadow = 0, tShadowWait = 0; bool launchSeen = false;
    std::atomic<LONGLONG> sliceBegin[kMaxJobs], sliceEnd[kMaxJobs];
    double total = 0, wait = 0, waitMax = 0, lead = 0, startMax = 0, endMax = 0, durMax = 0, durSum = 0, shadow = 0, shadowWait = 0;
    long frames = 0, waited = 0, queries = 0, shadowParts = 0, skipped = 0, skippedAll = 0;
} s;

static LONGLONG Now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
static double Ms(LONGLONG d) { return d * 1000.0 / s.freq; }
static void Init()
{
    char e[16]; LARGE_INTEGER f; QueryPerformanceFrequency(&f); s.freq = f.QuadPart ? f.QuadPart : 1;
    s.stats = EnvIs("F4RHI_UMBRA_STATS", "1"); s.early = EnvIs("F4RHI_UMBRA_EARLY", "1"); s.noShadow = EnvIs("F4RHI_UMBRA_NOSHADOW", "1");
    if (GetEnvironmentVariableA("F4RHI_UMBRA_JOBS", e, sizeof e)) { const int n = atoi(e); s.jobs = n > 4 && n <= kMaxJobs ? n : 0; }
    for (auto& a : s.sliceBegin) a = 0; for (auto& a : s.sliceEnd) a = 0;
    if (s.stats || s.early || s.noShadow || s.jobs)
        Log("umbra: the game asks (F4RHI_Umbra); stats %d (F4RHI_UMBRA_STATS), shadow-caster query left out with the cascades %d (F4RHI_UMBRA_NOSHADOW), view query launched before the frame's job lists %d (F4RHI_UMBRA_EARLY), tiles %d (F4RHI_UMBRA_JOBS; 0: the game's 4)",
            (int)s.stats, (int)s.noShadow, (int)s.early, s.jobs);
}
static void Read() { static const bool once = (Init(), true); (void)once; }

// The view query's wait is over: every tile has ended. What the tiles did since the launch.
static void Tiles(LONGLONG now)
{
    s.wait += Ms(now - s.tWait); if (Ms(now - s.tWait) > 0.02) ++s.waited; if (Ms(now - s.tWait) > s.waitMax) s.waitMax = Ms(now - s.tWait);
    if (!s.launchSeen) return; s.launchSeen = false;
    const int n = s.launched.load(); double start = 0, end = 0, dur = 0, sum = 0;
    for (int i = 0; i < n && i < kMaxJobs; ++i) {
        const LONGLONG b = s.sliceBegin[i].load(), e = s.sliceEnd[i].load(); if (b < s.tLaunch || e < b) continue;   // not this launch's (a tile that did not mark)
        start = std::max(start, Ms(b - s.tLaunch)); end = std::max(end, Ms(e - s.tLaunch)); dur = std::max(dur, Ms(e - b)); sum += Ms(e - b);
    }
    s.lead += Ms(s.tEnter - s.tLaunch); s.startMax += start; s.endMax += end; s.durMax += dur; s.durSum += sum; ++s.queries;
}
static void Report()
{
    const double f = s.frames ? s.frames : 1, q = s.queries ? s.queries : 1;
    Log("umbra: %ld frames, ms a frame on the main thread: DoQuery %.3f, of it waiting for the view query %.3f (longest %.2f; waited on %ld frames), shadow / rain part %.3f of it waiting %.3f (run on %ld frames, shadow part left out on %ld). View query, %d tiles, average over %ld launches: launched %.3f ms before DoQuery; the last tile to start began %.3f ms after the launch, the last to end ended at %.3f ms; a tile's run %.3f ms at most, %.3f ms all tiles together. Switches: noshadow %d, early %d, jobs %d",
        s.frames, s.total / f, s.wait / f, s.waitMax, s.waited, s.shadow / f, s.shadowWait / f, s.shadowParts, s.skipped, s.launched.load(), s.queries, s.lead / q, s.startMax / q, s.endMax / q, s.durMax / q, s.durSum / q, (int)s.noShadow, (int)s.early, s.jobs);
    s.total = s.wait = s.waitMax = s.lead = s.startMax = s.endMax = s.durMax = s.durSum = s.shadow = s.shadowWait = 0; s.frames = s.waited = s.queries = s.shadowParts = s.skipped = 0;
}
// F4RHI_SunShadows stage 2 has answered: the frame leaves the sun's cascades out whole when the answer has "not drawn",
// "not accumulated", "the god-ray volume may go" and "also with focused shadow lights" (the game drops an answer without
// the last two on the frames that need them), and it is not the plan that accumulates every fourth frame.
static void SunPlanAnswered(int answer, bool everyFourth) { if ((answer & 23) == 23 && !everyFourth) s.noAccumAt.store(g_presentIndex + 1, std::memory_order_relaxed); }

}   // namespace umbraq

// Called by the game (include\f4rhi_umbra.h has the points). The main thread, but for the two tile marks (job threads).
extern "C" __declspec(dllexport) int __cdecl F4RHI_Umbra(int what, int arg)
{
    using namespace umbraq; Read();
    switch (what) {
    case kEarly: return s.early ? 1 : 0;
    case kWantJobs: return s.jobs;
    case kLaunch: s.launched.store(arg, std::memory_order_release); if (s.stats) { s.tLaunch = Now(); s.launchSeen = true; } return 0;
    case kJobs: return s.launched.load(std::memory_order_acquire);
    case kSliceBegin: if (s.stats && arg >= 0 && arg < kMaxJobs) s.sliceBegin[arg].store(Now(), std::memory_order_relaxed); return 0;
    case kSliceEnd: if (s.stats && arg >= 0 && arg < kMaxJobs) s.sliceEnd[arg].store(Now(), std::memory_order_release); return 0;
    case kSkipShadow: { if (!s.noShadow) return 0; { const UINT64 at = s.noAccumAt.load(std::memory_order_relaxed); const bool skip = at != 0 && at == g_presentIndex;   /* the frame just presented was such a frame */ if (skip) { ++s.skipped; if (s.skippedAll++ == 0) Log("umbra: the sun's shadow-caster query is left out for the first time (the last frame's cascades were neither drawn nor accumulated)"); } return skip ? 1 : 0; } }
    default: break;
    }
    if (!s.stats) return 0;
    const LONGLONG now = Now();
    switch (what) {
    case kEnter: s.tEnter = now; break;
    case kWaitBegin: s.tWait = now; break;
    case kWaitEnd: Tiles(now); break;
    case kShadowBegin: s.tShadow = now; ++s.shadowParts; break;
    case kShadowWaitBegin: s.tShadowWait = now; break;
    case kShadowWaitEnd: s.shadowWait += Ms(now - s.tShadowWait); break;
    case kShadowEnd: s.shadow += Ms(now - s.tShadow); break;
    case kExit: s.total += Ms(now - s.tEnter); if (++s.frames >= 600) Report(); break;
    default: break;
    }
    return 0;
}

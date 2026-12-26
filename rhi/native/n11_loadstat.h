// Native mode: counts for the host's load profiler (F4RHI_LOADPROF, rhi\loadprof.h): what each thread created and
// copied and how long the calls took. Off until N11_LoadStats is first called; then one test of a flag per call.
#pragma once
#include <windows.h>
#include <atomic>

namespace n11 {

enum LoadCount { kLsBuffers, kLsBufferBytes, kLsBufferTicks, kLsTextures, kLsTextureBytes, kLsTextureTicks, kLsViews, kLsCopies, kLsCopyBytes, kLsUpdates, kLsPresents, kLsPresentTicks, kLsPlaced, kLsCount };
struct LoadSlot { std::atomic<DWORD> thread{ 0 }; std::atomic<unsigned long long> v[kLsCount]; };
enum { kLoadSlots = 48 };
inline LoadSlot g_loadSlots[kLoadSlots]; inline std::atomic<bool> g_loadStatsOn{ false };
// The calling thread's slot (claimed at its first call); the last slot is shared by the threads that found none free.
inline LoadSlot* LoadSlotOfThread()
{
    thread_local LoadSlot* mine = nullptr; if (mine) return mine;
    const DWORD id = GetCurrentThreadId();
    for (int i = 0; i < kLoadSlots - 1; ++i) { DWORD none = 0; if (g_loadSlots[i].thread.load(std::memory_order_relaxed) == id || g_loadSlots[i].thread.compare_exchange_strong(none, id)) return mine = &g_loadSlots[i]; }
    g_loadSlots[kLoadSlots - 1].thread = 0xffffffffu; return mine = &g_loadSlots[kLoadSlots - 1];
}
inline void LoadAdd(LoadCount what, unsigned long long n = 1) { if (g_loadStatsOn.load(std::memory_order_relaxed)) LoadSlotOfThread()->v[what].fetch_add(n, std::memory_order_relaxed); }
// Times a call: adds 1 to `count`, the ticks of the performance counter to `ticks` and `bytes` (set by the call) to `bytesTo`.
struct LoadTimed {
    LoadCount count, ticks, bytesTo; unsigned long long bytes = 0; LARGE_INTEGER t0; bool on;
    LoadTimed(LoadCount c, LoadCount t, LoadCount b) : count(c), ticks(t), bytesTo(b), on(g_loadStatsOn.load(std::memory_order_relaxed)) { if (on) QueryPerformanceCounter(&t0); }
    ~LoadTimed() { if (!on) return; LARGE_INTEGER t1; QueryPerformanceCounter(&t1); LoadSlot* s = LoadSlotOfThread(); s->v[count].fetch_add(1, std::memory_order_relaxed); s->v[ticks].fetch_add((unsigned long long)(t1.QuadPart - t0.QuadPart), std::memory_order_relaxed); if (bytes) s->v[bytesTo].fetch_add(bytes, std::memory_order_relaxed); }
};

}   // namespace n11

// Native mode: what creating resources costs, step by step and by who called (docs\port\CHANGES.md 3.12; dev notes resource_creation.md).
// Off until N11_CreateStats is first called (the hitch report of F4RHI_HITCH, rhi\native_texbench.cpp); then two reads of
// the performance counter per timed step. Sums run for the life of the process; the largest single time of each step is
// also kept since the last N11_CreateStats call, so the hitch line of a frame can name it.
#pragma once
#include <windows.h>
#include <atomic>
#include <string>
#include <cstdio>
#include "../hitch.h"

namespace n11 {

enum CreateStep {
    kCsTexture,     // a whole CreateTexture1D/2D/3D call (bytes: the initial data)
    kCsBuffer,      // a whole CreateBuffer call (bytes: the buffer)
    kCsCommitted,   // ID3D12Device::CreateCommittedResource for a texture or a buffer (bytes: what it takes)
    kCsPlaced,      // ID3D12Device::CreatePlacedResource (bytes: the range)
    kCsHeap,        // ID3D12Device::CreateHeap (bytes: the heap)
    kCsUploadPage,  // a page of upload memory: CreateCommittedResource + Map (bytes: the page)
    kCsCopy,        // the contents copied into upload memory (bytes)
    kCsRecord,      // the upload list: its lock taken, the list opened if it was not, the copies recorded
    kCsLockWait,    // of all the above: waiting for a lock of the layer's (upload memory, the upload list, the pool)
    kCsHeapRelease, // a heap of the pool given back (bytes)
    kCsCount
};
static const char* const kCreateStepNames[kCsCount] = { "texture", "buffer", "committed", "placed", "heap", "upload-page", "copy", "record", "lock-wait", "heap-release" };
enum CreateWho { kCwMain, kCwOther, kCwWorker, kCwCount };   // the game's main thread (as F4RHI_HITCH knows it), its other threads, the layer's own worker
static const char* const kCreateWhoNames[kCwCount] = { "main", "other", "worker" };
struct CreateCell { std::atomic<unsigned long long> count{ 0 }, bytes{ 0 }, ticks{ 0 }, worst{ 0 }, worstEver{ 0 }; };
inline CreateCell g_createCells[kCwCount][kCsCount]; inline std::atomic<bool> g_createStatsOn{ false };
inline thread_local bool t_layerWorker = false;
inline int CreateWhoNow() { return t_layerWorker ? kCwWorker : (hitch::g_state.on && GetCurrentThreadId() == hitch::g_state.mainThread) ? kCwMain : kCwOther; }
inline void CreateStatAdd(int step, unsigned long long ticks, unsigned long long bytes)
{
    CreateCell& c = g_createCells[CreateWhoNow()][step]; c.count.fetch_add(1, std::memory_order_relaxed); c.ticks.fetch_add(ticks, std::memory_order_relaxed); if (bytes) c.bytes.fetch_add(bytes, std::memory_order_relaxed);
    unsigned long long w = c.worst.load(std::memory_order_relaxed); while (ticks > w && !c.worst.compare_exchange_weak(w, ticks, std::memory_order_relaxed)) {}
    w = c.worstEver.load(std::memory_order_relaxed); while (ticks > w && !c.worstEver.compare_exchange_weak(w, ticks, std::memory_order_relaxed)) {}
}
struct CreateTimed {
    int step; unsigned long long bytes; LARGE_INTEGER t0; bool on;
    explicit CreateTimed(int s, unsigned long long b = 0) : step(s), bytes(b), on(g_createStatsOn.load(std::memory_order_relaxed)) { if (on) QueryPerformanceCounter(&t0); }
    void Done() { if (!on) return; on = false; LARGE_INTEGER t1; QueryPerformanceCounter(&t1); CreateStatAdd(step, (unsigned long long)(t1.QuadPart - t0.QuadPart), bytes); }
    ~CreateTimed() { Done(); }
    CreateTimed(const CreateTimed&) = delete; CreateTimed& operator=(const CreateTimed&) = delete;
};
// A lock taken inside a create call: the wait, when there is one, is counted as kCsLockWait (and in the hitch bucket).
template <class L> struct CreateGuard {
    L& l;
    CreateGuard(L& lock, int bucket) : l(lock) { if (!l.try_lock()) { CreateTimed w(kCsLockWait); hitch::Scope hs(bucket); l.lock(); } }
    ~CreateGuard() { l.unlock(); }
    CreateGuard(const CreateGuard&) = delete; CreateGuard& operator=(const CreateGuard&) = delete;
};
// For N11_CreateStats: per who and step, count, bytes, ticks (all since the start) and the worst ticks since the last
// call (reset when `reset`). 4 values each, kCwCount * kCsCount of them.
inline void CreateStatsRead(unsigned long long* out, bool reset)
{
    g_createStatsOn = true;
    for (int w = 0; w < kCwCount; ++w) for (int s = 0; s < kCsCount; ++s) { CreateCell& c = g_createCells[w][s]; unsigned long long* o = out + ((size_t)w * kCsCount + s) * 4;
        o[0] = c.count.load(std::memory_order_relaxed); o[1] = c.bytes.load(std::memory_order_relaxed); o[2] = c.ticks.load(std::memory_order_relaxed); o[3] = reset ? c.worst.exchange(0, std::memory_order_relaxed) : c.worst.load(std::memory_order_relaxed); }
}
// What the layer has asked the system for and still holds, by sort (every one of these is charged to the process's
// commit: docs\port\resource_creation.md). Counted when the Direct3D 11 object is created and when it dies (the
// Direct3D 12 object goes a few frames later). The heap pool, the upload pool and the page of zeros keep their own sums.
enum AccountSort { kAcTexture, kAcTarget, kAcBuffer, kAcStaging, kAcShadow, kAcCount };   // committed sampled textures; committed render targets, depth buffers and unordered-access textures; committed buffers in GPU memory; staging buffers and textures (CPU-readable memory); CPU copies of dynamic GPU buffers (what Map hands out)
static const char* const kAccountNames[kAcCount] = { "committed textures", "committed targets", "committed buffers", "staging", "CPU copies of dynamic buffers" };
struct AccountCell { std::atomic<long long> count{ 0 }, bytes{ 0 }; };
inline AccountCell g_account[kAcCount];
inline void AccountAdd(int sort, long long bytes, int n = 1) { g_account[sort].count.fetch_add(n, std::memory_order_relaxed); g_account[sort].bytes.fetch_add(bytes, std::memory_order_relaxed); }
inline std::string AccountLine()
{
    std::string out; char b[160];
    for (int i = 0; i < kAcCount; ++i) { snprintf(b, sizeof b, "%s%s %lld (%lld MB)", i ? ", " : "", kAccountNames[i], g_account[i].count.load(), g_account[i].bytes.load() >> 20); out += b; }
    return out;
}

// The sums since the start as text, by step and who (test programs).
inline std::string CreateStatLine()
{
    g_createStatsOn = true; LARGE_INTEGER f; QueryPerformanceFrequency(&f); std::string out; char b[200];
    for (int s = 0; s < kCsCount; ++s) for (int w = 0; w < kCwCount; ++w) {
        CreateCell& c = g_createCells[w][s]; const unsigned long long n = c.count.load(); if (!n) continue;
        snprintf(b, sizeof b, "%s%s/%s %llu (%.0f MB) %.1f ms, worst %.2f", out.empty() ? "" : "; ", kCreateStepNames[s], kCreateWhoNames[w], n, c.bytes.load() / 1048576.0, c.ticks.load() * 1000.0 / f.QuadPart, c.worstEver.load() * 1000.0 / f.QuadPart); out += b;
    }
    return out.empty() ? "no create step timed" : out;
}

}   // namespace n11

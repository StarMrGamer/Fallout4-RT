// F4RHI_SUBMITTHREAD: hands finished command lists to the Direct3D 12 queue on a thread of its own.
//
// ExecuteCommandLists costs the calling thread about 0.1 ms in the driver, and a frame has a dozen or more of them, all
// on the game's main thread. Here the caller leaves the lists (and the Signal that follows them) in a ring; one thread
// takes them out in the same order. Off, every function calls the queue directly, as before.
//
// Rules:
//   - Everything that must come after earlier work on the queue goes through here, or calls Flush() first (Present, frame
//     generation, the submit with lists recorded on worker threads).
//   - A command list may be Reset only once the queue has it: BeforeReset(list), or a ListPool, which skips lists still
//     in the ring. Allocators, descriptors and memory are guarded by fence values, which come later still.
//   - Waiting for a fence value needs no Flush: the thread signals it. When the process is ending Windows has already
//     stopped the thread; Rescue() then does what is left on the calling thread.
#pragma once
#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>
#include <atomic>
#include <mutex>
#include <vector>

namespace subq {
struct Task { ID3D12CommandQueue* queue = nullptr; ID3D12Fence* fence = nullptr; UINT64 value = 0; bool wait = false; UINT n = 0; ID3D12CommandList* list[4] = {}; };
constexpr UINT kRing = 256;
struct State {
    std::atomic<bool> on{ false };
    std::mutex put;                                  // producers
    std::mutex run;                                  // whoever takes tasks out: the thread, or Rescue
    Task ring[kRing];
    std::atomic<UINT64> head{ 0 }, tail{ 0 };        // head: next to run; tail: next free
    HANDLE thread = nullptr, wake = nullptr; std::atomic<int> asleep{ 0 };
    std::atomic<UINT64> tasks{ 0 }, flushes{ 0 }, flushUs{ 0 }, resets{ 0 }, busyUs{ 0 };
};
inline State& S() { static State* s = new State; return *s; }   // never destroyed: the thread may outlive static objects
inline bool On() { return S().on.load(std::memory_order_relaxed); }
inline UINT64 Us() { static LARGE_INTEGER f = [] { LARGE_INTEGER q; QueryPerformanceFrequency(&q); return q; }(); LARGE_INTEGER t; QueryPerformanceCounter(&t); return (UINT64)(t.QuadPart * 1000000.0 / f.QuadPart); }

inline void RunOne(State& s)   // s.run held, ring not empty
{
    const UINT64 at = s.head.load(std::memory_order_relaxed); Task t = s.ring[at % kRing];
    if (t.n) t.queue->ExecuteCommandLists(t.n, t.list);
    if (t.fence) { if (t.wait) t.queue->Wait(t.fence, t.value); else t.queue->Signal(t.fence, t.value); }
    s.head.store(at + 1, std::memory_order_release);
    for (UINT i = 0; i < t.n; ++i) t.list[i]->Release();
    if (t.fence) t.fence->Release();
}
inline DWORD WINAPI Main(void*)
{
    State& s = S();
    for (;;) {
        if (s.head.load() == s.tail.load()) {
            for (int i = 0; i < 200 && s.head.load() == s.tail.load(); ++i) YieldProcessor();
            if (s.head.load() == s.tail.load()) {
                s.asleep.store(1); if (s.head.load() == s.tail.load()) WaitForSingleObject(s.wake, INFINITE); s.asleep.store(0);
                continue;
            }
        }
        const UINT64 t0 = Us();
        { std::lock_guard<std::mutex> hold(s.run); while (s.head.load() != s.tail.load()) RunOne(s); }
        s.busyUs += Us() - t0;
    }
}
inline bool Enable()
{
    State& s = S(); if (s.on) return true;
    s.wake = CreateEventW(nullptr, FALSE, FALSE, nullptr); if (!s.wake) return false;
    s.thread = CreateThread(nullptr, 0, Main, nullptr, 0, nullptr); if (!s.thread) return false;
    SetThreadPriority(s.thread, THREAD_PRIORITY_ABOVE_NORMAL); SetThreadDescription(s.thread, L"f4rhi submit");
    s.on = true; return true;
}
// The thread is gone (the process is ending): run what it left. It may have been stopped inside a call and hold s.run.
inline bool Rescue()
{
    State& s = S(); if (!s.on || WaitForSingleObject(s.thread, 0) != WAIT_OBJECT_0) return false;
    s.on = false; const bool got = s.run.try_lock();
    while (s.head.load() != s.tail.load()) RunOne(s);
    if (got) s.run.unlock(); return true;
}
inline void WaitHead(UINT64 upTo)   // until tasks before `upTo` have run
{
    State& s = S();
    for (UINT i = 0; s.head.load(std::memory_order_acquire) < upTo; ++i) {
        if (i < 2000) YieldProcessor(); else { if ((i & 255) == 0 && Rescue()) return; SwitchToThread(); }
    }
}
inline void Flush()
{
    State& s = S(); if (!On()) return; const UINT64 t = s.tail.load(); ++s.flushes;
    if (s.head.load(std::memory_order_acquire) >= t) return;
    const UINT64 t0 = Us(); WaitHead(t); s.flushUs += Us() - t0;
}
inline void Put(const Task& t)
{
    State& s = S();
    { std::lock_guard<std::mutex> hold(s.put);
      const UINT64 at = s.tail.load(std::memory_order_relaxed); if (at - s.head.load() >= kRing - 1) WaitHead(at - kRing / 2);
      for (UINT i = 0; i < t.n; ++i) t.list[i]->AddRef(); if (t.fence) t.fence->AddRef();
      s.ring[at % kRing] = t; s.tail.store(at + 1); ++s.tasks; }
    if (s.asleep.load()) SetEvent(s.wake);
}
inline void Execute(ID3D12CommandQueue* q, UINT n, ID3D12CommandList* const* lists)
{
    if (!On()) { q->ExecuteCommandLists(n, lists); return; }
    if (n > 4) { Flush(); q->ExecuteCommandLists(n, lists); return; }
    Task t; t.queue = q; t.n = n; for (UINT i = 0; i < n; ++i) t.list[i] = lists[i]; Put(t);
}
inline HRESULT Signal(ID3D12CommandQueue* q, ID3D12Fence* f, UINT64 value)
{
    if (!On()) return q->Signal(f, value);
    Task t; t.queue = q; t.fence = f; t.value = value; Put(t); return S_OK;
}
inline HRESULT Wait(ID3D12CommandQueue* q, ID3D12Fence* f, UINT64 value)   // (the card waits: it must not overtake the Signal it waits for)
{
    if (!On()) return q->Wait(f, value);
    Task t; t.queue = q; t.fence = f; t.value = value; t.wait = true; Put(t); return S_OK;
}
// The task that will run `list`, plus one; 0: the ring does not hold it. Called by the thread that puts such a list in.
inline UINT64 Pending(ID3D12CommandList* list)
{
    State& s = S(); if (!On()) return 0; const UINT64 h = s.head.load(std::memory_order_acquire);
    for (UINT64 at = s.tail.load(std::memory_order_acquire); at > h; --at) { const Task& t = s.ring[(at - 1) % kRing]; for (UINT i = 0; i < t.n; ++i) if (t.list[i] == list) return at; }
    return 0;
}
inline void BeforeReset(ID3D12CommandList* list) { if (const UINT64 at = Pending(list)) { ++S().resets; WaitHead(at); } }

// Where a submit's time goes on the calling thread (a log line every 600 frames).
enum Step { kStClose, kStInit, kStStates, kStAllocator, kStRecord, kStHand, kStRest, kStOpenAlloc, kStOpenList, kStCount };
inline double* Steps() { static double t[kStCount] = {}; return t; }   // the frame thread's
struct Lap { LARGE_INTEGER t; bool on; explicit Lap(bool frameThread = true) : on(frameThread) { QueryPerformanceCounter(&t); } void operator()(Step s) { if (!on) return; LARGE_INTEGER n; QueryPerformanceCounter(&n); Steps()[s] += (double)(n.QuadPart - t.QuadPart); t = n; } };
// Closed lists to use again; one still in the ring is passed over.
struct ListPool {
    std::vector<Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>> lists;
    void Give(const Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList>& l) { if (l) lists.push_back(l); }
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> Take()
    {
        for (size_t i = 0; i < lists.size(); ++i) if (!Pending(lists[i].Get())) { auto l = std::move(lists[i]); lists.erase(lists.begin() + i); return l; }
        return nullptr;
    }
};
}   // namespace subq

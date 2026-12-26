// tex_ahead.inl: streamed textures unpacked on several threads. Part of f4rhi.cpp (included beside game_load.inl).
// docs\port\CHANGES.md 3.12.
//
// F4RHI_TEX_THREADS=<count>   0: the game's own way (default without the play configuration). 1 to 12 helper threads.
//
// The game's texture streamer is one thread. Its reads already overlap, but it unpacks one texture at a time, through a
// 512 KB buffer, with zlib 1.2.7, then waits for the card's copy to be made before it looks at the next. With the switch
//   - the streamer tells of every finished read before it starts on the first (F4RHI_TexAhead), so that the helpers unpack
//     the later ones while it waits for the card with the earlier ones;
//   - the function that unpacks a texture's chunks (PreloadState::ReadMipsToTexture 0x141caf2c0) asks for them here
//     (F4RHI_TexInflate): already done, or done now with the helpers' and its own hands;
//   - the unpacker is rhi\hitch\fast_inflate.h, which checks each chunk's own checksum. Anything it does not take, or that
//     does not come out right, is left to the game's code.
// What it holds: the unpacked textures not collected yet, kAheadMost at most, and kKeep of buffers for the next ones.
#include "fast_inflate.h"
#include <memory>
#include <deque>
#include <vector>
#include <mutex>
#include <condition_variable>
namespace texahead {

constexpr size_t kAheadMost = 384u << 20, kKeep = 128u << 20;
struct Chunk { unsigned long long at; unsigned packed, size; unsigned short mipFirst, mipLast; unsigned pad; };   // the archive's record, as the game keeps it
static_assert(sizeof(Chunk) == 24, "a texture chunk's record");
struct Part { const unsigned char* in; unsigned packed, size; unsigned char* out; };
struct Job { const void* key = nullptr; Part part[8]; int parts = 0, next = 0, running = 0; bool failed = false; unsigned char* own = nullptr; size_t room = 0, bytes = 0; };   // (all under the lock but the bytes themselves)
using JobPtr = std::shared_ptr<Job>;
struct State {
    std::mutex lock; std::condition_variable work, done; std::deque<JobPtr> queue; std::vector<JobPtr> ahead; std::vector<std::pair<unsigned char*, size_t>> spare; size_t held = 0, kept = 0;
    unsigned long long textures = 0, bytes = 0, ready = 0, early = 0, unused = 0, notTaken = 0, failed = 0; double unpackMs = 0, waitMs = 0, since = 0;   // since the last log line
    DWORD thread = 0; int stage = 3; double stageAt = 0, stageMs[4] = {};   // where the streamer's thread spends its time: 0 collecting a texture, 1 from there to the card's queue (all of it for a new texture), 2 queueing, 3 the reads and the rest
};
static State& S() { static State* s = new State; return *s; }   // (never freed: the helpers outlive everything)

static void Mark(State& s, int stage) { if (s.thread != GetCurrentThreadId()) return; const double t = NowMs(); if (s.stageAt) s.stageMs[s.stage] += t - s.stageAt; s.stageAt = t; s.stage = stage; }   // (the streamer's thread only; its log line too)
static void Queued() { State& s = S(); if (s.thread == GetCurrentThreadId()) Mark(s, 2); }   // from F4RHI_GameTexPace
static bool Same(const Job& a, const Job& b) { if (a.parts != b.parts) return false; for (int i = 0; i < a.parts; ++i) if (a.part[i].in != b.part[i].in || a.part[i].packed != b.part[i].packed || a.part[i].size != b.part[i].size) return false; return true; }
static bool Step(State& s, std::unique_lock<std::mutex>& l, Job& j)   // one chunk of a job, on the calling thread; false: none left to start
{
    if (j.next >= j.parts) return false;
    const Part p = j.part[j.next++]; ++j.running; const bool skip = j.failed; l.unlock();
    const double t = NowMs(); const bool ok = !skip && finflate::Unpack(p.in, p.packed, p.out, p.size); const double ms = NowMs() - t;
    l.lock(); s.unpackMs += ms; if (!ok) j.failed = true; if (!--j.running && j.next >= j.parts) s.done.notify_all();
    return true;
}
static void Helper()
{
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL); State& s = S(); std::unique_lock<std::mutex> l(s.lock);
    for (;;) { while (s.queue.empty()) s.work.wait(l); JobPtr j = s.queue.front(); if (!Step(s, l, *j)) { for (auto i = s.queue.begin(); i != s.queue.end(); ++i) if (*i == j) { s.queue.erase(i); break; } } }
}
static int Threads()
{
    static const int n = [] { char e[16]; int v = f4opt::Env("F4RHI_TEX_THREADS", e, sizeof e) ? atoi(e) : 0; v = v < 0 ? 0 : v > 12 ? 12 : v;
        for (int i = 0; i < v; ++i) std::thread(Helper).detach(); if (v) Log("textures: unpacked on %d helper threads (F4RHI_TEX_THREADS)", v); return v; }();
    return n;
}
static bool Fill(Job& j, const void* input, const Chunk* chunks, const unsigned* sizes, unsigned first, unsigned last)   // everything but where the chunks go
{
    if (!input || !chunks || !sizes || last < first || last - first >= 8) return false;
    const unsigned char* in = static_cast<const unsigned char*>(input);
    for (unsigned i = first; i <= last; ++i) { if (!chunks[i].packed || !sizes[i] || sizes[i] > (256u << 20)) return false; Part& p = j.part[j.parts++]; p.in = in; p.packed = chunks[i].packed; p.size = sizes[i]; in += p.packed; j.bytes += p.size; }
    j.key = input; return true;
}
static void Place(Job& j, unsigned char* at) { for (int i = 0; i < j.parts; ++i) { j.part[i].out = at; at += j.part[i].size; } }
static JobPtr Take(State& s, const void* key) { for (size_t i = 0; i < s.ahead.size(); ++i) if (s.ahead[i]->key == key) { JobPtr j = s.ahead[i]; s.ahead[i] = s.ahead.back(); s.ahead.pop_back(); return j; } return nullptr; }
static void GiveBack(State& s, Job& j)
{
    if (!j.own) return; s.held -= j.room; if (s.kept + j.room <= kKeep) { s.kept += j.room; s.spare.emplace_back(j.own, j.room); } else VirtualFree(j.own, 0, MEM_RELEASE); j.own = nullptr;
}
static void Drop(State& s, std::unique_lock<std::mutex>& l, Job& j) { ++s.unused; j.next = j.parts; while (j.running) s.done.wait(l); GiveBack(s, j); }
static void Ahead(const void* input, const Chunk* chunks, const unsigned* sizes, unsigned first, unsigned last)
{
    if (!Threads()) return; { State& k = S(); std::lock_guard<std::mutex> l(k.lock); for (auto& x : k.ahead) if (x->key == input) return; }   // told before
    JobPtr j = std::make_shared<Job>(); if (!Fill(*j, input, chunks, sizes, first, last)) return;
    State& s = S(); if (!s.thread) s.thread = GetCurrentThreadId(); std::unique_lock<std::mutex> l(s.lock); const size_t need = (j->bytes + 0xffff) & ~(size_t)0xffff; if (s.held + need > kAheadMost) { ++s.notTaken; return; }
    size_t best = s.spare.size(); for (size_t i = 0; i < s.spare.size(); ++i) if (s.spare[i].second >= need && s.spare[i].second <= need * 4 && (best == s.spare.size() || s.spare[i].second < s.spare[best].second)) best = i;
    if (best < s.spare.size()) { j->own = s.spare[best].first; j->room = s.spare[best].second; s.kept -= j->room; s.spare[best] = s.spare.back(); s.spare.pop_back(); }
    else { if (!s.spare.empty() && s.kept + need > kKeep) { s.kept -= s.spare[0].second; VirtualFree(s.spare[0].first, 0, MEM_RELEASE); s.spare[0] = s.spare.back(); s.spare.pop_back(); }
        j->own = static_cast<unsigned char*>(VirtualAlloc(nullptr, need, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE)); if (!j->own) return; j->room = need; }
    s.held += j->room; Place(*j, j->own); s.ahead.push_back(j); s.queue.push_back(j); l.unlock(); s.work.notify_all();
}
static bool Inflate(const void* input, const Chunk* chunks, const unsigned* sizes, unsigned first, unsigned last, void* dest)
{
    if (!Threads() || !dest) return false; State& s = S(); Mark(s, 0); unsigned char* out = static_cast<unsigned char*>(dest); for (unsigned i = 0; i < first && i < 8; ++i) out += sizes[i];
    std::unique_lock<std::mutex> l(s.lock); JobPtr want = std::make_shared<Job>(), j = Take(s, input); if (!Fill(*want, input, chunks, sizes, first, last)) { if (j) Drop(s, l, *j); ++s.failed; return false; }
    if (j && !Same(*j, *want)) { Drop(s, l, *j); j = nullptr; }   // (another read at the same address: cannot happen while the streamer tells of every buffer it frees)
    const bool early = j != nullptr;
    if (!j) { j = want; Place(*j, out); if (j->parts > 1) { s.queue.push_front(j); s.work.notify_all(); } }
    else if (j->next >= j->parts && !j->running) ++s.ready;
    while (Step(s, l, *j)) {}
    const double t = NowMs(); while (j->running) s.done.wait(l); s.waitMs += NowMs() - t;
    ++s.textures; s.bytes += j->bytes; s.early += early; const bool ok = !j->failed; if (!ok) ++s.failed;
    if (early) { if (ok) { l.unlock(); memcpy(out, j->own, j->bytes); l.lock(); } GiveBack(s, *j); }
    const double now = NowMs(); if (!s.since) s.since = now;
    if (now - s.since > 5000) { Log("textures: %llu unpacked in %.1f s (%.0f MB, %.0f ms of threads' time); %llu asked for ahead, %llu of them ready when wanted; the streamer waited %.0f ms for the rest; %llu not wanted after all, %llu past the limit, %llu left to the game; its thread: collecting %.0f ms, making %.0f, queueing %.0f, reads and the rest %.0f", s.textures, (now - s.since) / 1000, s.bytes / 1048576.0, s.unpackMs, s.early, s.ready, s.waitMs, s.unused, s.notTaken, s.failed, s.stageMs[0], s.stageMs[1], s.stageMs[2], s.stageMs[3]);
        s.textures = s.bytes = s.ready = s.early = s.unused = s.notTaken = s.failed = 0; s.unpackMs = s.waitMs = 0; for (double& v : s.stageMs) v = 0; s.since = now; }
    l.unlock(); Mark(s, 1); return ok;
}
static void Done(const void* input)   // the read's buffer is about to go
{
    if (!Threads()) return; State& s = S(); Mark(s, 3); std::unique_lock<std::mutex> l(s.lock); JobPtr j = Take(s, input); if (!j) return;
    Drop(s, l, *j);
}

}   // namespace texahead

// Told by the streamer's thread (BSTextureStreamer::Manager::ThreadProc 0x141cba640) of every read that is in, before it
// starts on the first; and, before it frees a read's buffer, that it is about to.
extern "C" __declspec(dllexport) void __cdecl F4RHI_TexAhead(const void* input, const void* chunks, const unsigned* sizes, unsigned first, unsigned last) { texahead::Ahead(input, static_cast<const texahead::Chunk*>(chunks), sizes, first, last); }
extern "C" __declspec(dllexport) void __cdecl F4RHI_TexAheadDone(const void* input) { texahead::Done(input); }
// Asked by PreloadState::ReadMipsToTexture 0x141caf2c0. 1: chunks first to last are in dest, after the room of those before
// first. 0: nothing usable is there, the game's own code is to do it.
extern "C" __declspec(dllexport) int __cdecl F4RHI_TexInflate(const void* input, const void* chunks, const unsigned* sizes, unsigned first, unsigned last, void* dest) { return texahead::Inflate(input, static_cast<const texahead::Chunk*>(chunks), sizes, first, last, dest); }

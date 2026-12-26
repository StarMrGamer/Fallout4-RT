// f4cull_core.cpp: see f4cull_core.h. Shaders: cull_hzb.hlsl, cull_test.hlsl (compiled by the build scripts into
// cull_hzb_mip0_cs.h, cull_hzb_down_cs.h, cull_test_cs.h on the include path).
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <vector>
#include "../submit_thread.h"
#include "f4cull_core.h"
#include "cull_hzb_mip0_cs.h"
#include "cull_hzb_down_cs.h"
#include "cull_test_cs.h"

using Microsoft::WRL::ComPtr;

namespace f4cull {
namespace {

struct Slot {
    void* key; float s[4];
    unsigned seen;          // frame of the last Batch that listed it
    unsigned testFrame;     // frame of the last answer applied to it
    unsigned hiddenFrame;   // last frame it was hidden in
    unsigned movedFrame;    // frame its bound last changed (answers of earlier frames are for the old bound)
    unsigned place;         // its place in the order of the last frame that listed it
    unsigned char streak, level, pad[2];
};
struct CullCb {
    float viewProj[16]; float posAdjust[3]; unsigned count; float screen[2]; unsigned dim[2];
    unsigned mips; float depthOffset, depthScale, projA; float projB, focal, gapPx, capPx; unsigned levels; float levelBase; unsigned edge; float depthSlack; float silhouette, guardPx; float pad[2];
};
struct Entry {   // one frame's bounds and answers
    ComPtr<ID3D12Resource> bounds, readback, constants; ComPtr<ID3D12CommandAllocator> allocator;
    float* boundsAt = nullptr; const unsigned* answersAt = nullptr; unsigned char* constantsAt = nullptr;
    std::vector<unsigned> slotOf; unsigned count = 0, frame = 0, generation = 0; float eye[3] = {};
    UINT64 fence = 0; int state = 0;   // 0 free, 1 being filled, 2 submitted
};
const unsigned kSlotCapacity = 1u << 18, kHashSize = 1u << 20;

struct Core {
    bool ready = false; Config cfg; void (*log)(const char*) = nullptr;
    ComPtr<ID3D12Device> dev; ComPtr<ID3D12CommandQueue> queue; ComPtr<ID3D12GraphicsCommandList> list; ComPtr<ID3D12Fence> fence; UINT64 fenceValue = 0; HANDLE fenceEvent = nullptr;
    ComPtr<ID3D12RootSignature> hzbRoot, cullRoot; ComPtr<ID3D12PipelineState> mip0Pso, downPso, cullPso;
    ComPtr<ID3D12DescriptorHeap> heap; unsigned heapStep = 0;   // 0..kRing-1 depth views (one a ring entry), then the pyramid: all levels, then per level a source and a target view
    ComPtr<ID3D12Resource> pyramid, answers; unsigned pyrW = 0, pyrH = 0, pyrMips = 0; UINT64 depthW = 0; unsigned depthH = 0;
    ComPtr<ID3D12QueryHeap> timeHeap; UINT64 timeFreq = 0;
    Entry ring[kRing]; Entry* cur = nullptr;
    std::vector<Slot> slots; std::vector<unsigned> hash; unsigned generation = 1;
    std::vector<unsigned> order, prevOrder; unsigned cursor = 0;   // this frame's and last frame's slots in the order they came: the next object is usually the next of last frame
    unsigned frame = 0; float eye[3] = {}; bool haveEye = false;
    unsigned newestFrame = 0; float newestEye[3] = {}; bool haveNewest = false; unsigned needLevel = 255;
    std::vector<unsigned char*> cleared; std::vector<void*> keep;
    Stats st = {};
};
Core c;

void Say(const char* fmt, ...) { if (!c.log) return; char b[512]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a); c.log(b); }
double NowMs() { static LARGE_INTEGER f; LARGE_INTEGER t; if (!f.QuadPart) QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t); return 1000.0 * (double)t.QuadPart / (double)f.QuadPart; }

HRESULT MakeBuffer(UINT64 bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state, D3D12_RESOURCE_FLAGS flags, ComPtr<ID3D12Resource>& out)
{
    D3D12_HEAP_PROPERTIES h = {}; h.Type = heap; D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = bytes; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1;
    d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; d.Flags = flags;
    return c.dev->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&out));
}
D3D12_CPU_DESCRIPTOR_HANDLE Cpu(unsigned i) { D3D12_CPU_DESCRIPTOR_HANDLE h = c.heap->GetCPUDescriptorHandleForHeapStart(); h.ptr += (SIZE_T)i * c.heapStep; return h; }
D3D12_GPU_DESCRIPTOR_HANDLE Gpu(unsigned i) { D3D12_GPU_DESCRIPTOR_HANDLE h = c.heap->GetGPUDescriptorHandleForHeapStart(); h.ptr += (UINT64)i * c.heapStep; return h; }
void Tr(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b, UINT sub = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
{
    if (a == b) return;
    D3D12_RESOURCE_BARRIER x = {}; x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; x.Transition.pResource = r; x.Transition.StateBefore = a; x.Transition.StateAfter = b; x.Transition.Subresource = sub; c.list->ResourceBarrier(1, &x);
}
void WaitFor(UINT64 value)
{
    if (!c.fence || c.fence->GetCompletedValue() >= value) return;
    if (SUCCEEDED(c.fence->SetEventOnCompletion(value, c.fenceEvent))) WaitForSingleObject(c.fenceEvent, 5000);
}

unsigned HashOf(const void* key) { return (unsigned)((((unsigned long long)(size_t)key >> 4) * 0x9E3779B97F4A7C15ull) >> 44) & (kHashSize - 1); }
// The slot table is full: keep what was listed in the last two frames. Answers still on their way are for old slot
// numbers and are dropped (generation), so everything is visible for a few frames.
void Compact()
{
    std::vector<Slot> kept; kept.reserve(kSlotCapacity);
    for (const Slot& s : c.slots) if (s.seen + 2 >= c.frame) kept.push_back(s);
    if (kept.size() > kSlotCapacity / 2) kept.clear();   // more than half in use each frame: start over rather than compact every frame
    for (Slot& s : kept) { s.streak = 0; s.level = 0; s.testFrame = 0; s.seen = 0; }
    c.slots.swap(kept); std::fill(c.hash.begin(), c.hash.end(), 0u);
    for (unsigned i = 0; i < c.slots.size(); ++i) { unsigned h = HashOf(c.slots[i].key); while (c.hash[h]) h = (h + 1) & (kHashSize - 1); c.hash[h] = i + 1; }
    ++c.generation; c.prevOrder.clear(); c.order.clear(); c.haveNewest = false; c.needLevel = 255;
    if (c.cur) { c.cur->generation = c.generation; c.cur->slotOf.clear(); c.cur->count = 0; }   // this frame's list starts again: what it held named old slots
}
unsigned FindSlot(void* key)
{
    if (c.cursor < c.prevOrder.size()) { unsigned g = c.prevOrder[c.cursor]; if (c.slots[g].key == key) { ++c.cursor; return g; } }
    unsigned h = HashOf(key);
    for (;;) {
        unsigned v = c.hash[h];
        if (!v) break;
        if (c.slots[v - 1].key == key) { c.cursor = c.slots[v - 1].place + 1; return v - 1; }   // the guess goes on from where this one was last frame
        h = (h + 1) & (kHashSize - 1);
    }
    if (c.slots.size() >= kSlotCapacity) { Compact(); h = HashOf(key); while (c.hash[h]) h = (h + 1) & (kHashSize - 1); }
    Slot s = {}; s.key = key; c.slots.push_back(s); c.hash[h] = (unsigned)c.slots.size();
    return (unsigned)c.slots.size() - 1;
}

// Finished read-backs, oldest first, into the slots.
void TakeAnswers()
{
    const UINT64 done = c.fence->GetCompletedValue();
    for (;;) {
        Entry* e = nullptr;
        for (Entry& r : c.ring) if (r.state == 2 && r.fence <= done && r.frame + (unsigned)c.cfg.delay <= c.frame && (!e || r.frame < e->frame)) e = &r;
        if (!e) break;
        e->state = 0;
        if (e->generation != c.generation) continue;
        const unsigned* a = e->answersAt; const unsigned n = e->count;
        for (unsigned i = 0; i < n; ++i) {
            Slot& s = c.slots[e->slotOf[i]]; const unsigned r = a[i], level = r & 0xff;
            if (s.movedFrame > e->frame) continue;
            ++c.st.level[level < 2 + kLevels ? level : 0];
            if (level) { s.streak = s.testFrame + 1 == e->frame ? (s.streak < 255 ? (unsigned char)(s.streak + 1) : (unsigned char)255) : (unsigned char)1; s.level = (unsigned char)level; }
            else {
                s.streak = 0; s.level = 0;
                if (s.hiddenFrame == e->frame) { ++c.st.late; const unsigned long long area = r >> 8; c.st.lateArea += area; if (area > c.st.lateAreaMax) c.st.lateAreaMax = area; }
            }
            s.testFrame = e->frame;
        }
        const UINT64* t = reinterpret_cast<const UINT64*>(reinterpret_cast<const unsigned char*>(e->answersAt) + (size_t)kMaxObjects * 4);
        if (c.timeFreq && t[1] > t[0]) { c.st.gpuMs += 1000.0 * (double)(t[1] - t[0]) / (double)c.timeFreq; ++c.st.gpuSamples; }
        c.newestFrame = e->frame; memcpy(c.newestEye, e->eye, sizeof c.newestEye); c.haveNewest = true;
    }
}

bool MakePyramid(UINT64 w, unsigned h)
{
    for (Entry& e : c.ring) if (e.state == 2) WaitFor(e.fence);   // the old views may still be in a list
    unsigned pw = 1, ph = 1; while (pw * 2 <= w) pw *= 2; while (ph * 2 <= h) ph *= 2;
    unsigned mips = 1; for (unsigned m = pw > ph ? pw : ph; m > 1; m >>= 1) ++mips;
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT; D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = pw; d.Height = ph; d.DepthOrArraySize = 1; d.MipLevels = (UINT16)mips; d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    c.pyramid.Reset();
    if (FAILED(c.dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr, IID_PPV_ARGS(&c.pyramid)))) return false;
    D3D12_SHADER_RESOURCE_VIEW_DESC sv = {}; sv.Format = d.Format; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture2D.MipLevels = mips;
    c.dev->CreateShaderResourceView(c.pyramid.Get(), &sv, Cpu(kRing));
    for (unsigned m = 0; m < mips; ++m) {
        sv.Texture2D.MostDetailedMip = m; sv.Texture2D.MipLevels = 1; c.dev->CreateShaderResourceView(c.pyramid.Get(), &sv, Cpu(kRing + 1 + 2 * m));
        D3D12_UNORDERED_ACCESS_VIEW_DESC uv = {}; uv.Format = d.Format; uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D; uv.Texture2D.MipSlice = m; c.dev->CreateUnorderedAccessView(c.pyramid.Get(), nullptr, &uv, Cpu(kRing + 2 + 2 * m));
    }
    c.pyrW = pw; c.pyrH = ph; c.pyrMips = mips; c.depthW = w; c.depthH = h;
    Say("cull: depth pyramid %ux%u, %u levels, for a %llux%u depth buffer", pw, ph, mips, (unsigned long long)w, h);
    return true;
}

}   // namespace

const Config& GetConfig() { return c.cfg; }
bool FrameOpen() { return c.ready && c.cur && c.cur->state == 1; }

bool Init(ID3D12Device* device, ID3D12CommandQueue* queue, const Config& config, void (*log)(const char*))
{
    c.cfg = config; c.log = log; c.ready = false;
    if (c.cfg.frames < 1) c.cfg.frames = 1; if (c.cfg.frames > 200) c.cfg.frames = 200;
    if (!(c.cfg.levelBase > 0)) c.cfg.levelBase = 1.0f; if (c.cfg.maxAge < 1) c.cfg.maxAge = 1;
    if (!config.mode || !device || !queue) return false;
    c.dev = device; c.queue = queue;
    auto fail = [](const char* what, HRESULT hr) { Say("cull: %s failed, 0x%08lx; culling off", what, (unsigned long)hr); c.cfg.mode = 0; return false; };
    HRESULT hr;
    if (FAILED(hr = c.dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&c.fence)))) return fail("fence", hr);
    c.fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    D3D12_DESCRIPTOR_HEAP_DESC hd = {}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = kRing + 1 + 2 * 16; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(hr = c.dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&c.heap)))) return fail("descriptor heap", hr);
    c.heapStep = c.dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto root = [&](const D3D12_ROOT_PARAMETER* p, UINT n, ComPtr<ID3D12RootSignature>& out) -> HRESULT {
        D3D12_ROOT_SIGNATURE_DESC d = {}; d.NumParameters = n; d.pParameters = p; ComPtr<ID3DBlob> blob, err;
        HRESULT h = D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &err); if (FAILED(h)) return h;
        return c.dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&out)); };
    auto pso = [&](ID3D12RootSignature* r, const void* code, size_t bytes, ComPtr<ID3D12PipelineState>& out) -> HRESULT {
        D3D12_COMPUTE_PIPELINE_STATE_DESC d = {}; d.pRootSignature = r; d.CS = { code, bytes }; return c.dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&out)); };
    {   // pyramid: 0 four constants b0, 1 source t0, 2 target u0
        D3D12_DESCRIPTOR_RANGE s = {}, u = {}; s.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; s.NumDescriptors = 1; u.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u.NumDescriptors = 1;
        D3D12_ROOT_PARAMETER p[3] = {}; p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[0].Constants.Num32BitValues = 5;
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[1].DescriptorTable.NumDescriptorRanges = 1; p[1].DescriptorTable.pDescriptorRanges = &s;
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[2].DescriptorTable.NumDescriptorRanges = 1; p[2].DescriptorTable.pDescriptorRanges = &u;
        if (FAILED(hr = root(p, 3, c.hzbRoot))) return fail("pyramid root signature", hr);
        if (FAILED(hr = pso(c.hzbRoot.Get(), kCullHzbMip0Cs, sizeof kCullHzbMip0Cs, c.mip0Pso))) return fail("pyramid pipeline (level 0)", hr);
        if (FAILED(hr = pso(c.hzbRoot.Get(), kCullHzbDownCs, sizeof kCullHzbDownCs, c.downPso))) return fail("pyramid pipeline", hr);
    }
    {   // test: 0 constants b0, 1 bounds t0, 2 pyramid t1, 3 answers u0
        D3D12_DESCRIPTOR_RANGE s = {}; s.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; s.NumDescriptors = 1; s.BaseShaderRegister = 1;
        D3D12_ROOT_PARAMETER p[4] = {}; p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[2].DescriptorTable.NumDescriptorRanges = 1; p[2].DescriptorTable.pDescriptorRanges = &s;
        p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
        if (FAILED(hr = root(p, 4, c.cullRoot))) return fail("test root signature", hr);
        if (FAILED(hr = pso(c.cullRoot.Get(), kCullTestCs, sizeof kCullTestCs, c.cullPso))) return fail("test pipeline", hr);
    }
    if (FAILED(hr = MakeBuffer((UINT64)kMaxObjects * 4, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, c.answers))) return fail("answer buffer", hr);
    for (Entry& e : c.ring) {
        if (FAILED(hr = MakeBuffer((UINT64)kMaxObjects * 16, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, e.bounds)) ||
            FAILED(hr = MakeBuffer((UINT64)kMaxObjects * 4 + 16, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE, e.readback)) ||
            FAILED(hr = MakeBuffer(256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, D3D12_RESOURCE_FLAG_NONE, e.constants)) ||
            FAILED(hr = e.bounds->Map(0, nullptr, reinterpret_cast<void**>(&e.boundsAt))) || FAILED(hr = e.readback->Map(0, nullptr, reinterpret_cast<void**>(const_cast<unsigned**>(&e.answersAt)))) ||
            FAILED(hr = e.constants->Map(0, nullptr, reinterpret_cast<void**>(&e.constantsAt))) ||
            FAILED(hr = c.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&e.allocator)))) return fail("ring buffers", hr);
        e.slotOf.reserve(kMaxObjects); e.state = 0;
    }
    if (FAILED(hr = c.dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, c.ring[0].allocator.Get(), nullptr, IID_PPV_ARGS(&c.list)))) return fail("command list", hr);
    c.list->Close();
    D3D12_QUERY_HEAP_DESC qh = {}; qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qh.Count = 2 * kRing;
    if (FAILED(c.dev->CreateQueryHeap(&qh, IID_PPV_ARGS(&c.timeHeap))) || FAILED(c.queue->GetTimestampFrequency(&c.timeFreq))) { c.timeHeap.Reset(); c.timeFreq = 0; }
    c.slots.clear(); c.slots.reserve(kSlotCapacity); c.hash.assign(kHashSize, 0u); c.order.reserve(kMaxObjects); c.prevOrder.reserve(kMaxObjects); c.cleared.reserve(kMaxObjects); c.keep.reserve(4096);
    c.frame = 8; c.cur = nullptr; c.haveNewest = false; c.haveEye = false; c.generation = 1; memset(&c.st, 0, sizeof c.st);
    c.ready = true;
    Say("cull: on (mode %d: %s; hidden after %d hidden answers, margin %.2f, levels of %.2f x 2^k up to %.0f, edge rule %d at %.2f pixels, reach %.0f pixels, answers used up to %d frames old)", c.cfg.mode,
        c.cfg.mode == 1 ? "hiding" : "counting only", c.cfg.frames, c.cfg.margin, c.cfg.levelBase, c.cfg.levelBase * (float)(1 << (kLevels - 1)), c.cfg.edge, c.cfg.gapPixels, c.cfg.capPixels, c.cfg.maxAge);
    return true;
}

void Wait() { if (!c.ready) return; for (Entry& e : c.ring) if (e.state == 2) WaitFor(e.fence); }
void Shutdown()
{
    if (!c.dev) return;
    Wait(); if (c.fenceEvent) CloseHandle(c.fenceEvent);
    c = Core();
}

void BeginFrame(const float* eye)
{
    if (!c.ready) return;
    const double t0 = NowMs();
    ++c.frame; ++c.st.frames;
    c.cleared.clear(); c.keep.clear();
    if (c.cur && c.cur->state == 1) c.cur->state = 0;   // last frame was never resolved
    TakeAnswers();
    c.prevOrder.swap(c.order); c.order.clear(); c.cursor = 0;
    memcpy(c.eye, eye, sizeof c.eye); c.haveEye = true;
    c.cur = nullptr;
    for (Entry& e : c.ring) if (e.state == 0) { c.cur = &e; break; }
    if (c.cur) { c.cur->state = 1; c.cur->count = 0; c.cur->frame = c.frame; c.cur->generation = c.generation; memcpy(c.cur->eye, eye, sizeof c.cur->eye); c.cur->slotOf.clear(); }
    else ++c.st.noRing;
    // how far the camera is from where the newest answer was taken -> the level an object needs to stay hidden
    c.needLevel = 255;
    if (c.haveNewest && c.frame - c.newestFrame <= (unsigned)c.cfg.maxAge) {
        const float dx = eye[0] - c.newestEye[0], dy = eye[1] - c.newestEye[1], dz = eye[2] - c.newestEye[2];
        const float moved = sqrtf(dx * dx + dy * dy + dz * dz) + c.cfg.margin;
        if (!(moved > 0)) c.needLevel = 1;
        else for (int k = 0; k < kLevels; ++k) if (c.cfg.levelBase * (float)(1 << k) >= moved) { c.needLevel = 2 + k; break; }
        c.st.ageSum += c.frame - c.newestFrame; ++c.st.ageFrames;
    } else ++c.st.noAnswer;
    c.st.beginMs += NowMs() - t0;
}

unsigned Batch(const F4CullBatch* b)
{
    if (!c.ready || !b) return 0;
    if (b->first) BeginFrame(b->eye);
    if (!b->count || !c.haveEye) return 0;
    const double t0 = NowMs();
    const unsigned stride = b->flagStride, frame = c.frame, need = c.needLevel, want = (unsigned)c.cfg.frames; const int mode = c.cfg.mode;
    Entry* e = c.cur; unsigned hidden = 0;
    for (unsigned i = 0; i < b->count; ++i) {
        unsigned char* f = b->flags + (size_t)i * stride;
        void* obj = b->objects[i];
        if (!obj || !f[0] || f[1]) continue;             // an instance of a combined shape; outside the frustum; always rendered
        ++c.st.candidates;
        const float* blk = b->spheres + (size_t)(i >> 2) * 16 + (i & 3);
        const float x = blk[0], y = blk[4], z = blk[8], r = blk[12];
        const unsigned id = FindSlot(obj); Slot& s = c.slots[id];
        if (s.seen == frame) {                           // listed twice in one frame: one test, the same decision
            if (mode == 1 && s.hiddenFrame == frame) { f[0] = 0; c.cleared.push_back(f); ++hidden; }
            continue;
        }
        bool known = true;
        if (s.s[0] != x || s.s[1] != y || s.s[2] != z || s.s[3] != r) { s.s[0] = x; s.s[1] = y; s.s[2] = z; s.s[3] = r; s.movedFrame = frame; s.streak = 0; s.level = 0; known = false; ++c.st.moved; }
        else if (s.seen + 1 != frame) { s.streak = 0; s.level = 0; known = false; ++c.st.fresh; }
        const bool wasHidden = s.hiddenFrame + 1 == frame;
        s.seen = frame; s.place = (unsigned)c.order.size(); c.order.push_back(id);
        if (e && e->count < kMaxObjects) { float* o = e->boundsAt + (size_t)e->count * 4; o[0] = x; o[1] = y; o[2] = z; o[3] = r; e->slotOf.push_back(id); ++e->count; ++c.st.tested; }
        else if (e) ++c.st.capped;
        if (!known || s.testFrame != c.newestFrame || s.streak < want || s.level < need || need == 255) {
            if (wasHidden && known && s.testFrame == c.newestFrame && s.level) ++c.st.revealed;
            continue;
        }
        if (c.cfg.typeOffset) {
            const unsigned type = *(reinterpret_cast<const unsigned char*>(obj) + c.cfg.typeOffset);
            if (type > 31 || !((c.cfg.typeMask >> type) & 1) || *reinterpret_cast<void* const*>(reinterpret_cast<const char*>(obj) + c.cfg.skinOffset)) continue;
        }
        if (mode != 1) { ++c.st.wouldHide; continue; }
        f[0] = 0; c.cleared.push_back(f); ++hidden; s.hiddenFrame = frame;
        if (c.cfg.keepInterval > 0 && (!wasHidden || (id + frame) % (unsigned)c.cfg.keepInterval == 0)) c.keep.push_back(obj);
    }
    c.st.hidden += hidden;
    c.st.batchMs += NowMs() - t0;
    return hidden;
}

// The frames stopped (a menu, a loading screen): what was known is from another time. Answers on their way are dropped.
void Forget() { if (!c.ready || (!c.haveNewest && !c.haveEye)) return; c.haveNewest = false; c.haveEye = false; c.needLevel = 255; ++c.generation; if (c.cur && c.cur->state == 1) c.cur->state = 0; c.cur = nullptr; }
void Restore() { for (unsigned char* f : c.cleared) *f = 1; c.cleared.clear(); }
void* const* KeepAlive(unsigned* count) { *count = (unsigned)c.keep.size(); return c.keep.data(); }

bool Resolve(const ResolveArgs& a)
{
    if (!c.ready || !c.cur || c.cur->state != 1) return false;
    Entry& e = *c.cur;
    if (!e.count || !a.depth || !a.width || !a.height) { e.state = 0; return false; }
    const double t0 = NowMs();
    const D3D12_RESOURCE_DESC dd = a.depth->GetDesc();
    if ((!c.pyramid || dd.Width != c.depthW || dd.Height != c.depthH) && !MakePyramid(dd.Width, dd.Height)) { e.state = 0; return false; }
    const unsigned ei = (unsigned)(&e - c.ring);
    D3D12_SHADER_RESOURCE_VIEW_DESC sv = {}; sv.Format = a.viewFormat; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture2D.MipLevels = 1;
    c.dev->CreateShaderResourceView(a.depth, &sv, Cpu(ei));
    // constants
    const float* m = a.worldToClip; CullCb cb = {};
    memcpy(cb.viewProj, m, 64); memcpy(cb.posAdjust, a.posAdjust, 12); cb.count = e.count; cb.screen[0] = (float)a.width; cb.screen[1] = (float)a.height; cb.dim[0] = c.pyrW; cb.dim[1] = c.pyrH; cb.mips = c.pyrMips;
    cb.depthOffset = a.depthOffset; cb.depthScale = a.depthScale;
    const float ww = m[12] * m[12] + m[13] * m[13] + m[14] * m[14];   // clip z = A * w + B along the view direction: A from the two rows' directions
    cb.projA = ww > 0 ? (m[8] * m[12] + m[9] * m[13] + m[10] * m[14]) / ww : 1.0f; cb.projB = m[11] - cb.projA * m[15];
    if (!(fabsf(cb.projB) > 1e-12f)) { e.state = 0; return false; }   // not a perspective matrix
    const float fx = 0.5f * a.width * sqrtf(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]) / sqrtf(ww), fy = 0.5f * a.height * sqrtf(m[4] * m[4] + m[5] * m[5] + m[6] * m[6]) / sqrtf(ww);
    cb.focal = fx > fy ? fx : fy; cb.gapPx = c.cfg.gapPixels; cb.capPx = c.cfg.capPixels; cb.levels = kLevels; cb.levelBase = c.cfg.levelBase; cb.edge = c.cfg.edge ? 1u : 0u; cb.depthSlack = 4e-7f; cb.silhouette = c.cfg.silhouette; cb.guardPx = c.cfg.guardPixels >= 1.0f ? c.cfg.guardPixels : 1.0f;
    const float zInf = a.depthOffset + a.depthScale * cb.projA;
    memcpy(e.constantsAt, &cb, sizeof cb);

    if (FAILED(e.allocator->Reset()) || FAILED(c.list->Reset(e.allocator.Get(), nullptr))) { e.state = 0; return false; }
    ID3D12GraphicsCommandList* l = c.list.Get();
    if (c.timeHeap) l->EndQuery(c.timeHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ei * 2);
    ID3D12DescriptorHeap* heaps[] = { c.heap.Get() }; l->SetDescriptorHeaps(1, heaps);
    const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    Tr(a.depth, a.state, kRead);
    l->SetComputeRootSignature(c.hzbRoot.Get());
    unsigned w = c.pyrW, h = c.pyrH;
    {
        Tr(c.pyramid.Get(), kRead, kWrite, 0);
        const unsigned k[4] = { a.width, a.height, w, h }; l->SetPipelineState(c.mip0Pso.Get()); l->SetComputeRoot32BitConstants(0, 4, k, 0); l->SetComputeRoot32BitConstants(0, 1, &zInf, 4);
        l->SetComputeRootDescriptorTable(1, Gpu(ei)); l->SetComputeRootDescriptorTable(2, Gpu(kRing + 2)); l->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
        Tr(c.pyramid.Get(), kWrite, kRead, 0);
    }
    l->SetPipelineState(c.downPso.Get());
    for (unsigned mip = 1; mip < c.pyrMips; ++mip) {
        const unsigned sw = w, sh = h; w = w > 1 ? w / 2 : 1; h = h > 1 ? h / 2 : 1;
        Tr(c.pyramid.Get(), kRead, kWrite, mip);
        const unsigned k[4] = { sw, sh, w, h }; l->SetComputeRoot32BitConstants(0, 4, k, 0);
        l->SetComputeRootDescriptorTable(1, Gpu(kRing + 1 + 2 * (mip - 1))); l->SetComputeRootDescriptorTable(2, Gpu(kRing + 2 + 2 * mip)); l->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
        Tr(c.pyramid.Get(), kWrite, kRead, mip);
    }
    Tr(a.depth, kRead, a.state);
    l->SetComputeRootSignature(c.cullRoot.Get()); l->SetPipelineState(c.cullPso.Get());
    l->SetComputeRootConstantBufferView(0, e.constants->GetGPUVirtualAddress()); l->SetComputeRootShaderResourceView(1, e.bounds->GetGPUVirtualAddress());
    l->SetComputeRootDescriptorTable(2, Gpu(kRing)); l->SetComputeRootUnorderedAccessView(3, c.answers->GetGPUVirtualAddress());
    l->Dispatch((e.count + 63) / 64, 1, 1);
    Tr(c.answers.Get(), kWrite, D3D12_RESOURCE_STATE_COPY_SOURCE);
    l->CopyBufferRegion(e.readback.Get(), 0, c.answers.Get(), 0, (UINT64)e.count * 4);
    Tr(c.answers.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, kWrite);
    if (c.timeHeap) { l->EndQuery(c.timeHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ei * 2 + 1); l->ResolveQueryData(c.timeHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, ei * 2, 2, e.readback.Get(), (UINT64)kMaxObjects * 4); }
    if (FAILED(l->Close())) { e.state = 0; return false; }
    ID3D12CommandList* lists[] = { l }; subq::Flush(); c.queue->ExecuteCommandLists(1, lists);
    e.fence = ++c.fenceValue; c.queue->Signal(c.fence.Get(), e.fence); e.state = 2;
    ++c.st.resolves;
    c.st.resolveMs += NowMs() - t0;
    return true;
}

// Test only: one level of the pyramid as it stands (4 floats a texel: farthest, nearest, largest step, 0). Waits.
bool DebugReadPyramid(unsigned mip, float* out, unsigned* width, unsigned* height)
{
    if (!c.ready || !c.pyramid || mip >= c.pyrMips) return false;
    Wait();
    D3D12_RESOURCE_DESC d = c.pyramid->GetDesc(); D3D12_PLACED_SUBRESOURCE_FOOTPRINT foot; UINT64 bytes = 0; c.dev->GetCopyableFootprints(&d, mip, 1, 0, &foot, nullptr, nullptr, &bytes);
    *width = foot.Footprint.Width; *height = foot.Footprint.Height; if (!out) return true;
    ComPtr<ID3D12Resource> rb; ComPtr<ID3D12CommandAllocator> al;
    if (FAILED(MakeBuffer(bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_NONE, rb)) || FAILED(c.dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&al))) || FAILED(c.list->Reset(al.Get(), nullptr))) return false;
    Tr(c.pyramid.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE, mip);
    D3D12_TEXTURE_COPY_LOCATION src = {}; src.pResource = c.pyramid.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; src.SubresourceIndex = mip;
    D3D12_TEXTURE_COPY_LOCATION dst = {}; dst.pResource = rb.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = foot;
    c.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    Tr(c.pyramid.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, mip);
    c.list->Close(); ID3D12CommandList* lists[] = { c.list.Get() }; subq::Flush(); c.queue->ExecuteCommandLists(1, lists);
    const UINT64 v = ++c.fenceValue; c.queue->Signal(c.fence.Get(), v); WaitFor(v);
    const unsigned char* p = nullptr; if (FAILED(rb->Map(0, nullptr, reinterpret_cast<void**>(const_cast<unsigned char**>(&p))))) return false;
    for (unsigned y = 0; y < *height; ++y) memcpy(out + (size_t)y * *width * 4, p + (size_t)y * foot.Footprint.RowPitch, (size_t)*width * 16);
    rb->Unmap(0, nullptr);
    return true;
}

void GetStats(Stats* out, bool reset)
{
    c.st.slots = (unsigned)c.slots.size(); *out = c.st;
    if (reset) { memset(&c.st, 0, sizeof c.st); }
}

}   // namespace f4cull

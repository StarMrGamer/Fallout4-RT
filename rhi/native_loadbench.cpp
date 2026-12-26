// native_loadbench.cpp: what a load costs in the layer. Creates many buffers and textures the way the game does while a
// cell loads, on a real Direct3D 11 device and on the n11 device (rhi\native\), and reports the time.
//
// Phase 1, "many resources" (worst case for the layer: one Direct3D 12 resource per call):
//   two threads create 50,000 buffers of 1 to 64 KB with initial data (vertex or index buffers, default usage) and
//   5,000 block-compressed textures with all their mips and a view each (256 to 1,024 texels), while a third thread
//   takes a lock, clears, presents and releases the lock in a tight loop: the game's loading-screen loop
//   (JobListManager::ServingThread::DisplayLoadingScreen). The creating threads do not take the lock, as the game's
//   texture streaming thread does not while the loading menu is up. Then everything is released.
// Phase 2, "as the game does it" (BSD3DResourceCreator, read in the source: docs\port\load_time.md):
//   geometry goes into a few 128 MB buffers the game sub-allocates itself (vertex, index, shader-resource and
//   unordered-access binds, raw views): once a frame the presenting thread, under the lock, maps a 4 MB dynamic buffer
//   (discard at offset 0, no-overwrite after), copies the pending data in and issues one CopySubresourceRegion per
//   piece into a 128 MB buffer. Meanwhile one thread creates the textures with initial data and their views, another
//   creates raw views on ranges of the 128 MB buffers and structured buffers with initial data and views. At the end
//   a texture "upgrade" as BSGraphics::LoadTextureData does it: a new texture without data, the old one's mips copied
//   in under the lock.
//
// Build: powershell -File rhi\bench_load.ps1   (builds rhi\out\native_loadbench.exe and runs it)
// Phase 3, the present barrier (BSGraphics::PresentBarrier, see Phase3 below): device calls made the way the game's
//   resource-creator thread makes them, behind a flag that is up for the whole of Present.
//
// Run:   rhi\out\native_loadbench.exe [--d3d11] [--n11] [--scale F] [--phase 1|2|3] [--sleep MS] [--sync N] [--timer1]
//   --timer1    timeBeginPeriod(1) first: Sleep(1) is then about 1 ms and not up to 15.6 ms
//   --scale F   F times the counts above (default 1; 0.1 for a quick look)
//   --sleep MS  the presenting thread sleeps MS milliseconds after releasing the lock (F4RHI_FRAMETIME bits 8-15)
//   --sync N    Present(N, 0) (default 0)
//   N11_TEST_ADAPTER=<part of an adapter's name>: both devices on that adapter.
#include "native/n11.cpp"
#include <d3d11sdklayers.h>
#include <cstdint>
#include <thread>
#include <mmsystem.h>
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "winmm.lib")

using Microsoft::WRL::ComPtr;
static ID3D11Device* g_debugDevice = nullptr;   // --debug: the Direct3D 11 debug layer's messages are printed when a call fails
static void Die(const char* f, ...)
{
    char b[2048]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); printf("FAILED: %s\n", b);
    ComPtr<ID3D11InfoQueue> q; if (g_debugDevice && SUCCEEDED(g_debugDevice->QueryInterface(IID_PPV_ARGS(&q)))) for (UINT64 i = 0, n = q->GetNumStoredMessages(); i < n; ++i) { SIZE_T len = 0; q->GetMessage(i, nullptr, &len); std::vector<char> m(len); if (SUCCEEDED(q->GetMessage(i, (D3D11_MESSAGE*)m.data(), &len))) printf("  d3d11: %s\n", ((D3D11_MESSAGE*)m.data())->pDescription); }
    exit(1);
}
#define HR(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) Die("line %d: %s -> 0x%08lx", __LINE__, #x, (unsigned long)hr_); } while (0)
static double Ms(LONGLONG ticks) { static LARGE_INTEGER f = {}; if (!f.QuadPart) QueryPerformanceFrequency(&f); return ticks * 1000.0 / f.QuadPart; }
static LONGLONG Now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
struct Rng { uint64_t s; uint32_t operator()() { s = s * 6364136223846793005ull + 1442695040888963407ull; return (uint32_t)(s >> 33); } uint32_t operator()(uint32_t n) { return (*this)() % n; } };
static void LogLine(const char* line) { printf("  [n11] %s\n", line); }
static double CpuMs() { FILETIME c, e, k, u; GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u); return ((((UINT64)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((UINT64)u.dwHighDateTime << 32) | u.dwLowDateTime)) / 10000.0; }

static IDXGIAdapter* TestAdapter()
{
    static ComPtr<IDXGIAdapter1> found; static bool looked = false; if (looked) return found.Get(); looked = true;
    char want[64] = ""; if (!GetEnvironmentVariableA("N11_TEST_ADAPTER", want, sizeof want) || !want[0]) return nullptr;
    ComPtr<IDXGIFactory1> f; CreateDXGIFactory1(IID_PPV_ARGS(&f));
    for (UINT i = 0; f && !found && f->EnumAdapters1(i, &found) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 d = {}; found->GetDesc1(&d); char name[128] = ""; WideCharToMultiByte(CP_ACP, 0, d.Description, -1, name, sizeof name, nullptr, nullptr);
        bool match = false; for (const char* s = name; *s && !match; ++s) match = _strnicmp(s, want, strlen(want)) == 0; if (!match) found.Reset();
    }
    if (!found) printf("N11_TEST_ADAPTER=%s: no such adapter; adapter 0 is used\n", want);
    return found.Get();
}
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }
static HWND MakeWindow(const char* title, int x)
{
    static bool reg = false; if (!reg) { WNDCLASSA wc = {}; wc.lpfnWndProc = WndProc; wc.hInstance = GetModuleHandleA(nullptr); wc.lpszClassName = "n11loadbench"; RegisterClassA(&wc); reg = true; }
    RECT r = { 0, 0, 320, 240 }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND h = CreateWindowA("n11loadbench", title, WS_OVERLAPPEDWINDOW, x, 60, r.right - r.left, r.bottom - r.top, nullptr, nullptr, GetModuleHandleA(nullptr), nullptr); ShowWindow(h, SW_SHOWNOACTIVATE); return h;
}
static DXGI_SWAP_CHAIN_DESC SwapDesc(HWND h)
{   // as the game asks for it
    DXGI_SWAP_CHAIN_DESC d = {}; d.BufferDesc.Width = 320; d.BufferDesc.Height = 240; d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.BufferDesc.RefreshRate.Numerator = 60; d.BufferDesc.RefreshRate.Denominator = 1; d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT | DXGI_USAGE_UNORDERED_ACCESS; d.BufferCount = 2; d.OutputWindow = h; d.Windowed = TRUE; d.SwapEffect = DXGI_SWAP_EFFECT_DISCARD; d.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH; return d;
}
static void Pump() { MSG m; while (PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); } }

struct Options { double scale = 1; int phase = 0, sleepMs = 0, sync = 0; bool debug = false, timer1 = false; };
struct Stat { std::atomic<LONGLONG> ticks{ 0 }, worst{ 0 }; std::atomic<long> n{ 0 }; void Add(LONGLONG t) { ticks += t; ++n; LONGLONG w = worst.load(); while (t > w && !worst.compare_exchange_weak(w, t)) {} }
              void Print(const char* what) const { long k = n.load(); if (k) printf("    %-44s %7ld calls, %9.1f ms in all, %8.1f us each, worst %7.2f ms\n", what, k, Ms(ticks), Ms(ticks) * 1000.0 / k, Ms(worst)); } };

static std::vector<unsigned char> g_blob;   // 8 MB of bytes that are not all the same
static const unsigned char* Blob(Rng& r, size_t bytes) { return g_blob.data() + (r((uint32_t)((g_blob.size() - bytes) / 64)) * 64); }

struct TexKind { DXGI_FORMAT format; UINT size, blockBytes; };
static const TexKind kKinds[3] = { { DXGI_FORMAT_BC1_UNORM, 256, 8 }, { DXGI_FORMAT_BC3_UNORM, 512, 16 }, { DXGI_FORMAT_BC7_UNORM, 1024, 16 } };
static const TexKind& PickKind(uint32_t i) { const uint32_t k = i % 10; return kKinds[k < 6 ? 0 : k < 9 ? 1 : 2]; }   // 60% 256 BC1, 30% 512 BC3, 10% 1024 BC7: 0.32 MB on average
static HRESULT MakeTexture(ID3D11Device* dev, const TexKind& k, bool withData, Rng& r, ID3D11Texture2D** tex, ID3D11ShaderResourceView** view)
{
    D3D11_TEXTURE2D_DESC d = {}; d.Width = d.Height = k.size; d.ArraySize = 1; d.Format = k.format; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init[16]; UINT mips = 0; const unsigned char* p = Blob(r, 2 << 20);
    for (UINT s = k.size; s; s >>= 1) { UINT blocks = s < 4 ? 1 : s / 4; init[mips].pSysMem = p; init[mips].SysMemPitch = blocks * k.blockBytes; init[mips].SysMemSlicePitch = 0; p += (size_t)blocks * blocks * k.blockBytes; ++mips; }
    d.MipLevels = mips;
    HRESULT hr = dev->CreateTexture2D(&d, withData ? init : nullptr, tex); if (FAILED(hr)) return hr;
    return view ? dev->CreateShaderResourceView(*tex, nullptr, view) : S_OK;
}
// Waits until the GPU has done everything submitted so far (the immediate context's thread).
static void Finish(ID3D11Device* dev, ID3D11DeviceContext* ctx, bool isN11)
{
    if (isN11) { n11::g_device->immediate->Submit(true); return; }
    D3D11_QUERY_DESC q = { D3D11_QUERY_EVENT, 0 }; ComPtr<ID3D11Query> e; HR(dev->CreateQuery(&q, &e)); ctx->End(e.Get()); ctx->Flush(); BOOL done = FALSE;
    while (ctx->GetData(e.Get(), &done, sizeof done, 0) != S_OK || !done) Sleep(0);
}

struct Presenter {
    CRITICAL_SECTION lock; std::atomic<bool> stop{ false }; std::atomic<unsigned> barrier{ 0 }; bool raise = false; /* barrier: the game's BSGraphics::PresentBarrier, up for the whole of Present when `raise` */ long frames = 0; LONGLONG held = 0, worst = 0; std::thread thread;
    void Start(ID3D11DeviceContext* ctx, IDXGISwapChain* swap, ID3D11RenderTargetView* target, const Options& o, void (*perFrame)(void*), void* arg)
    {
        InitializeCriticalSection(&lock);
        thread = std::thread([=] {
            while (!stop.load()) {
                EnterCriticalSection(&lock); LONGLONG t0 = Now();
                if (perFrame) perFrame(arg);
                const float c[4] = { 0.1f, (frames & 255) / 255.0f, 0.3f, 1 }; ctx->ClearRenderTargetView(target, c); ctx->OMSetRenderTargets(1, &target, nullptr);
                if (raise) barrier = 1; swap->Present((UINT)o.sync, 0); barrier = 0;
                LONGLONG t = Now() - t0; held += t; if (t > worst) worst = t; ++frames;
                LeaveCriticalSection(&lock);
                if (o.sleepMs) Sleep((DWORD)o.sleepMs);
            }
        });
    }
    void Stop() { stop = true; thread.join(); }
};

// ---------------------------------------------------------------------------------------------------------------------
static double Phase1(const char* name, ID3D11Device* dev, ID3D11DeviceContext* ctx, IDXGISwapChain* swap, const Options& o, bool isN11)
{
    const int buffers = (int)(50000 * o.scale), textures = (int)(5000 * o.scale);
    ComPtr<ID3D11Texture2D> back; HR(swap->GetBuffer(0, IID_PPV_ARGS(&back))); ComPtr<ID3D11RenderTargetView> target; HR(dev->CreateRenderTargetView(back.Get(), nullptr, &target));
    std::vector<ID3D11Buffer*> made(buffers); std::vector<ID3D11Texture2D*> tex(textures); std::vector<ID3D11ShaderResourceView*> views(textures);
    Stat sb, st; std::atomic<UINT64> bytesB{ 0 }, bytesT{ 0 };
    Presenter p; const double cpu0 = CpuMs(); LONGLONG t0 = Now(); p.Start(ctx, swap, target.Get(), o, nullptr, nullptr);
    auto work = [&](int which) {
        Rng r = { 0x1234567ull + which }; int ti = which;
        for (int i = which; i < buffers; i += 2) {
            D3D11_BUFFER_DESC d = {}; d.ByteWidth = 1024 + r(63 * 1024); d.ByteWidth &= ~3u; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = (i & 2) ? D3D11_BIND_INDEX_BUFFER : D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA init = { Blob(r, d.ByteWidth), 0, 0 };
            LONGLONG a = Now(); HR(dev->CreateBuffer(&d, &init, &made[i])); sb.Add(Now() - a); bytesB += d.ByteWidth;
            if ((i / 2) % 10 == 9 && ti < textures) {
                const TexKind& k = PickKind((uint32_t)ti); a = Now(); HR(MakeTexture(dev, k, true, r, &tex[ti], &views[ti])); st.Add(Now() - a);
                for (UINT s = k.size; s; s >>= 1) { UINT b = s < 4 ? 1 : s / 4; bytesT += (UINT64)b * b * k.blockBytes; } ti += 2;
            }
        }
        for (; ti < textures; ti += 2) { const TexKind& k = PickKind((uint32_t)ti); LONGLONG a = Now(); HR(MakeTexture(dev, k, true, r, &tex[ti], &views[ti])); st.Add(Now() - a); }
    };
    std::thread a(work, 0), b(work, 1); a.join(); b.join();
    const double created = Ms(Now() - t0);
    p.Stop(); LONGLONG tf = Now(); Finish(dev, ctx, isN11); const double finished = Ms(Now() - t0), finishOnly = Ms(Now() - tf);
    const long framesCreate = p.frames; const double heldMs = Ms(p.held), worstMs = Ms(p.worst);
    // release: as a cell unloading, from one thread, then a few frames so that deferred destruction runs
    LONGLONG r0 = Now(); for (auto* v : views) if (v) v->Release(); for (auto* t : tex) if (t) t->Release(); for (auto* m : made) if (m) m->Release();
    const double releaseCalls = Ms(Now() - r0);
    for (int i = 0; i < 4; ++i) { const float c[4] = { 0, 0, 0, 1 }; ctx->ClearRenderTargetView(target.Get(), c); swap->Present(0, 0); } Finish(dev, ctx, isN11);
    const double released = Ms(Now() - r0);
    printf("%s phase 1: %d buffers (%.0f MB) and %d textures (%.0f MB) from two threads: created in %.0f ms; GPU done %.0f ms later (%.0f ms in all); process CPU %.0f ms\n", name, buffers, bytesB / 1048576.0, textures, bytesT / 1048576.0, created, finishOnly, finished, CpuMs() - cpu0);
    sb.Print("CreateBuffer with initial data"); st.Print("CreateTexture2D with mips + view");
    printf("    presenting thread: %ld frames meanwhile, lock held %.2f ms a frame on average, worst %.1f ms\n", framesCreate, framesCreate ? heldMs / framesCreate : 0, worstMs);
    printf("    release: %.0f ms in the Release calls, %.0f ms until the GPU is done after four more frames\n", releaseCalls, released);
    if (isN11) printf("    n11: upload memory %.0f MB\n", n11::g_device->core.upload.bytes / 1048576.0);
    DeleteCriticalSection(&p.lock);
    return finished;
}

// ---------------------------------------------------------------------------------------------------------------------
struct Phase2 {
    ID3D11Device* dev; ID3D11DeviceContext* ctx; enum { kHeaps = 4, kHeapBytes = 128 << 20, kCopyBytes = 4 << 20 };
    ID3D11Buffer* heap[kHeaps] = {}; ID3D11Buffer* copy = nullptr; UINT copyUsed = 0; UINT64 heapUsed = 0;
    // pieces waiting to be uploaded (the game's AddBufferToCreate copies the data to a CPU block and queues it)
    struct Piece { const unsigned char* data; UINT bytes; }; std::mutex lock; std::deque<Piece> pending; long done = 0, total = 0; Stat flush, copies; long mostAFrame = 0;
    static void PerFrame(void* self) { static_cast<Phase2*>(self)->Flush(); }
    void Flush()
    {   // BSD3DResourceCreator::FlushCommands, from Renderer::Begin: everything pending, in runs of at most the copy buffer
        std::deque<Piece> now; { std::lock_guard<std::mutex> hold(lock); now.swap(pending); } if (now.empty()) return;
        LONGLONG t0 = Now(); long n = 0;
        while (!now.empty()) {
            if (copyUsed + now.front().bytes > kCopyBytes) copyUsed = 0;
            D3D11_MAPPED_SUBRESOURCE m; HR(ctx->Map(copy, 0, copyUsed ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD, 0, &m));
            UINT first = copyUsed; std::vector<Piece> run;
            while (!now.empty() && copyUsed + now.front().bytes <= kCopyBytes) { memcpy((unsigned char*)m.pData + copyUsed, now.front().data, now.front().bytes); copyUsed += now.front().bytes; run.push_back(now.front()); now.pop_front(); }
            ctx->Unmap(copy, 0);
            for (auto& p : run) {
                if (heapUsed % kHeapBytes + p.bytes > kHeapBytes) heapUsed = (heapUsed / kHeapBytes + 1) * kHeapBytes; if (heapUsed + p.bytes > (UINT64)kHeaps * kHeapBytes) heapUsed = 0;
                D3D11_BOX box = { first, 0, 0, first + p.bytes, 1, 1 }; LONGLONG c0 = Now();
                ctx->CopySubresourceRegion(heap[heapUsed / kHeapBytes], 0, (UINT)(heapUsed % kHeapBytes), 0, 0, copy, 0, &box); copies.Add(Now() - c0);
                first += p.bytes; heapUsed += p.bytes; ++n;
            }
        }
        flush.Add(Now() - t0); done += n; if (n > mostAFrame) mostAFrame = n;
    }
};
static double RunPhase2(const char* name, ID3D11Device* dev, ID3D11DeviceContext* ctx, IDXGISwapChain* swap, const Options& o, bool isN11)
{
    const int pieces = (int)(50000 * o.scale), textures = (int)(5000 * o.scale), rawViews = (int)(20000 * o.scale), structured = (int)(5000 * o.scale), upgrades = (int)(500 * o.scale);
    ComPtr<ID3D11Texture2D> back; HR(swap->GetBuffer(0, IID_PPV_ARGS(&back))); ComPtr<ID3D11RenderTargetView> target; HR(dev->CreateRenderTargetView(back.Get(), nullptr, &target));
    Phase2 g; g.dev = dev; g.ctx = ctx; g.total = pieces; LONGLONG h0 = Now();
    for (auto& h : g.heap) { D3D11_BUFFER_DESC d = {}; d.ByteWidth = Phase2::kHeapBytes; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS; d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS; HR(dev->CreateBuffer(&d, nullptr, &h)); }
    { D3D11_BUFFER_DESC d = {}; d.ByteWidth = Phase2::kCopyBytes; d.Usage = D3D11_USAGE_DYNAMIC; d.BindFlags = D3D11_BIND_VERTEX_BUFFER; d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE; HR(dev->CreateBuffer(&d, nullptr, &g.copy)); }
    const double heapsMs = Ms(Now() - h0);
    std::vector<ID3D11Texture2D*> tex(textures); std::vector<ID3D11ShaderResourceView*> views(textures), raw(rawViews), sviews(structured); std::vector<ID3D11Buffer*> sbuf(structured);
    Stat st, sr, ss, su, lockWait;
    Presenter p; const double cpu0 = CpuMs(); LONGLONG t0 = Now(); p.Start(ctx, swap, target.Get(), o, Phase2::PerFrame, &g);
    std::thread geometry([&] {   // the loading threads: hand pieces to the creator's queue, a few hundred at a time
        Rng r = { 0xabcdefull };
        for (int i = 0; i < pieces; ++i) { UINT bytes = (1024 + r(63 * 1024)) & ~3u; { std::lock_guard<std::mutex> hold(g.lock); g.pending.push_back({ Blob(r, bytes), bytes }); } if ((i & 255) == 255) Sleep(0); }
    });
    std::thread texturing([&] {   // the texture streaming thread with ImmediateTextureLoads: no lock
        Rng r = { 0x777ull };
        for (int i = 0; i < textures; ++i) { LONGLONG a = Now(); HR(MakeTexture(dev, PickKind((uint32_t)i), true, r, &tex[i], &views[i])); st.Add(Now() - a); }
    });
    std::thread viewing([&] {   // the creator thread: views on ranges of the big buffers, structured buffers with data
        Rng r = { 0x999ull };
        for (int i = 0; i < rawViews; ++i) {
            D3D11_SHADER_RESOURCE_VIEW_DESC d = {}; d.Format = DXGI_FORMAT_R32_UINT; d.ViewDimension = D3D11_SRV_DIMENSION_BUFFER; d.Buffer.FirstElement = r(30 << 20); d.Buffer.NumElements = 256 + r(16000);
            LONGLONG a = Now(); HR(dev->CreateShaderResourceView(g.heap[i % Phase2::kHeaps], &d, &raw[i])); sr.Add(Now() - a);
            if (i % 4 == 0 && i / 4 < structured) {
                const UINT stride = (i & 4) ? 80 : 100; D3D11_BUFFER_DESC b = {}; b.ByteWidth = stride * (16 + r(600)); b.Usage = D3D11_USAGE_DEFAULT; b.BindFlags = D3D11_BIND_SHADER_RESOURCE; b.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; b.StructureByteStride = stride;
                D3D11_SUBRESOURCE_DATA init = { Blob(r, b.ByteWidth), 0, 0 }; a = Now(); HR(dev->CreateBuffer(&b, &init, &sbuf[i / 4])); HR(dev->CreateShaderResourceView(sbuf[i / 4], nullptr, &sviews[i / 4])); ss.Add(Now() - a);
            }
        }
    });
    geometry.join(); texturing.join(); viewing.join();
    for (;;) { bool left; { std::lock_guard<std::mutex> hold(g.lock); left = !g.pending.empty(); } if (!left) break; Sleep(1); }
    const double created = Ms(Now() - t0); const long framesCreate = p.frames; const double heldCreate = Ms(p.held);
    // Part two, upgrades: a new texture without data, the old one's mips copied in with the lock held (LoadTextureData
    // 0x141d37190) while the presenting thread goes on taking the lock in its loop.
    LONGLONG u0 = Now();
    {
        Rng r = { 0x555ull };
        for (int i = 0; i < upgrades && i < textures; ++i) {
            const TexKind& k = PickKind((uint32_t)i); ID3D11Texture2D* fresh = nullptr; ID3D11ShaderResourceView* v = nullptr; LONGLONG a = Now(); HR(MakeTexture(dev, k, false, r, &fresh, &v));
            LONGLONG w0 = Now(); EnterCriticalSection(&p.lock); lockWait.Add(Now() - w0);
            UINT mips = 0; for (UINT s = k.size; s; s >>= 1) ++mips; for (UINT m = 0; m < mips; ++m) ctx->CopySubresourceRegion(fresh, m, 0, 0, 0, tex[i], m, nullptr);
            LeaveCriticalSection(&p.lock); su.Add(Now() - a);
            views[i]->Release(); tex[i]->Release(); tex[i] = fresh; views[i] = v;
        }
    }
    const double upgraded = Ms(Now() - u0);
    p.Stop(); LONGLONG tf = Now(); Finish(dev, ctx, isN11); const double finished = created + Ms(Now() - tf), finishOnly = Ms(Now() - tf);
    printf("%s phase 2: %d pieces into %d buffers of 128 MB (made in %.0f ms) through a 4 MB copy buffer, %d textures, %d views on the big buffers, %d structured buffers: done in %.0f ms; process CPU %.0f ms\n",
           name, pieces, (int)Phase2::kHeaps, heapsMs, textures, rawViews, structured, created, CpuMs() - cpu0);
    g.flush.Print("per-frame flush (Map, memcpy, copies)"); g.copies.Print("  CopySubresourceRegion into a 128 MB buffer"); st.Print("CreateTexture2D with mips + view"); sr.Print("view on a 128 MB buffer"); ss.Print("structured buffer with data + view");
    printf("    presenting thread: %ld frames meanwhile, lock held %.2f ms a frame on average; most pieces flushed in one frame: %ld\n", framesCreate, framesCreate ? heldCreate / framesCreate : 0, g.mostAFrame);
    printf("%s phase 2, lock hand-over: %d texture upgrades (new texture, lock, copy the mips, unlock) from another thread while the presenting thread loops: %.0f ms; GPU done %.0f ms later\n", name, upgrades, upgraded, finishOnly);
    su.Print("texture upgrade (create, lock, copy mips)"); lockWait.Print("  of which waiting for the lock");
    printf("    presenting thread: %ld frames in that time, lock held %.2f ms a frame on average, worst %.1f ms\n", p.frames - framesCreate, p.frames > framesCreate ? (Ms(p.held) - heldCreate) / (p.frames - framesCreate) : 0, Ms(p.worst));
    LONGLONG r0 = Now(); for (auto* v : views) if (v) v->Release(); for (auto* t : tex) if (t) t->Release(); for (auto* v : raw) if (v) v->Release(); for (auto* v : sviews) if (v) v->Release(); for (auto* b : sbuf) if (b) b->Release();
    for (auto* h : g.heap) h->Release(); g.copy->Release(); const double releaseCalls = Ms(Now() - r0);
    for (int i = 0; i < 4; ++i) { const float c[4] = { 0, 0, 0, 1 }; ctx->ClearRenderTargetView(target.Get(), c); swap->Present(0, 0); } Finish(dev, ctx, isN11);
    printf("    release: %.0f ms in the Release calls, %.0f ms until the GPU is done after four more frames\n", releaseCalls, Ms(Now() - r0));
    if (isN11) printf("    n11: upload memory %.0f MB\n", n11::g_device->core.upload.bytes / 1048576.0);
    DeleteCriticalSection(&p.lock);
    return finished;
}

// ---------------------------------------------------------------------------------------------------------------------
// Phase 3, the present barrier: the game sets a flag for the whole of Present, and its resource-creator thread does
// `while (flag) Sleep(1);` before every device call (DeviceProxy::operator->). Here a thread makes views that way while
// the presenting thread loops; then the same with the flag never raised.
static void Phase3(const char* name, ID3D11Device* dev, ID3D11DeviceContext* ctx, IDXGISwapChain* swap, const Options& o)
{
    ComPtr<ID3D11Texture2D> back; HR(swap->GetBuffer(0, IID_PPV_ARGS(&back))); ComPtr<ID3D11RenderTargetView> target; HR(dev->CreateRenderTargetView(back.Get(), nullptr, &target));
    Rng r = { 5 }; ComPtr<ID3D11Texture2D> tex; HR(MakeTexture(dev, kKinds[0], true, r, &tex, nullptr));
    for (int raised = 1; raised >= 0; --raised) {
        int calls = raised ? 300 : 3000; /* given up after 20 s: without --timer1 or a sleep in the loop hardly any call gets through */ Presenter p; p.raise = raised != 0; p.Start(ctx, swap, target.Get(), o, nullptr, nullptr); Sleep(50);
        Stat wait; LONGLONG t0 = Now(); std::vector<ID3D11ShaderResourceView*> views(calls);
        for (int i = 0; i < calls; ++i) { LONGLONG w0 = Now(); while (p.barrier.load()) Sleep(1); wait.Add(Now() - w0); HR(dev->CreateShaderResourceView(tex.Get(), nullptr, &views[i])); if (Ms(Now() - t0) > 20000) { calls = i + 1; break; } }
        const double ms = Ms(Now() - t0); p.Stop(); for (auto* v : views) if (v) v->Release(); DeleteCriticalSection(&p.lock);
        printf("%s phase 3, present barrier %s: %d device calls behind `while (barrier) Sleep(1)` took %.0f ms, %.2f ms each (%ld frames presented meanwhile, %.2f ms each)\n", name, raised ? "raised around Present" : "never raised", calls, ms, ms / calls, p.frames, p.frames ? Ms(p.held) / p.frames : 0);
        wait.Print("waiting for the barrier");
    }
}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    Options o; bool real = true, native = true;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--d3d11") native = false; else if (a == "--n11") real = false; else if (a == "--scale" && i + 1 < argc) o.scale = atof(argv[++i]); else if (a == "--phase" && i + 1 < argc) o.phase = atoi(argv[++i]);
        else if (a == "--sleep" && i + 1 < argc) o.sleepMs = atoi(argv[++i]); else if (a == "--sync" && i + 1 < argc) o.sync = atoi(argv[++i]); else if (a == "--debug") o.debug = true; else if (a == "--timer1") o.timer1 = true; else { printf("unknown option %s\n", a.c_str()); return 2; }
    }
    { ComPtr<IDXGIFactory1> f; ComPtr<IDXGIAdapter> a = TestAdapter(); const bool named = a != nullptr; if (a || (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) && SUCCEEDED(f->EnumAdapters(0, &a)))) { DXGI_ADAPTER_DESC d; a->GetDesc(&d); printf("%s: %ls\n", named ? "adapter (N11_TEST_ADAPTER)" : "adapter 0", d.Description); } }
    { char asked[64] = ""; if (!TestAdapter() && GetEnvironmentVariableA("N11_TEST_ADAPTER", asked, sizeof asked) && asked[0]) return 2; }
    if (o.timer1) timeBeginPeriod(1);
    printf("scale %.2f, presenting thread: Present(%d, 0), %d ms sleep outside the lock\n\n", o.scale, o.sync, o.sleepMs);
    g_blob.resize(8 << 20); { Rng r = { 42 }; for (size_t i = 0; i < g_blob.size(); i += 4) { uint32_t v = r(); memcpy(&g_blob[i], &v, 4); } }
    double d1 = 0, d2 = 0, n1 = 0, n2 = 0;
    if (real) {
        HWND w = MakeWindow("load bench: Direct3D 11", 40); DXGI_SWAP_CHAIN_DESC sd = SwapDesc(w); D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0, got; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; IDXGISwapChain* swap = nullptr;
        HR(D3D11CreateDeviceAndSwapChain(TestAdapter(), TestAdapter() ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, o.debug ? D3D11_CREATE_DEVICE_DEBUG : 0, &want, 1, D3D11_SDK_VERSION, &sd, &swap, &dev, &got, &ctx)); if (o.debug) g_debugDevice = dev;
        Pump(); if (o.phase == 0 || o.phase == 1) d1 = Phase1("d3d11", dev, ctx, swap, o, false); Pump(); if (o.phase == 0 || o.phase == 2) d2 = RunPhase2("d3d11", dev, ctx, swap, o, false); if (o.phase == 0 || o.phase == 3) Phase3("d3d11", dev, ctx, swap, o);
        swap->Release(); ctx->Release(); dev->Release(); DestroyWindow(w); printf("\n");
    }
    if (native) {
        N11_SetLog(LogLine);
        HWND w = MakeWindow("load bench: n11", 400); DXGI_SWAP_CHAIN_DESC sd = SwapDesc(w); D3D_FEATURE_LEVEL got; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; IDXGISwapChain* swap = nullptr;
        HR(N11_Create(TestAdapter(), 0, &sd, &swap, &dev, &got, &ctx));
        Pump(); if (o.phase == 0 || o.phase == 1) n1 = Phase1("n11  ", dev, ctx, swap, o, true); Pump(); if (o.phase == 0 || o.phase == 2) n2 = RunPhase2("n11  ", dev, ctx, swap, o, true); if (o.phase == 0 || o.phase == 3) Phase3("n11  ", dev, ctx, swap, o);
        swap->Release(); n11::g_device->immediate->Submit(true);   // the n11 device and swap chain stay for the life of the process
    }
    if (real && native) { if (d1 > 0) printf("\nphase 1, n11 / d3d11: %.2f (%.0f ms against %.0f ms)", n1 / d1, n1, d1); if (d2 > 0) printf("\nphase 2, n11 / d3d11: %.2f (%.0f ms against %.0f ms)", n2 / d2, n2, d2); printf("\n"); }
    return 0;
}

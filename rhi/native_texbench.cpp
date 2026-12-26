// native_texbench.cpp: what creating and destroying a texture costs a thread of the game while the frame thread keeps the
// GPU busy (docs\port\resource_creation.md). Three modes, one per run:
//
//   --raw     Direct3D 12 calls timed one by one on a second thread (the layer's device, none of its create paths):
//             committed textures of game sizes, a 64 MB heap zeroed and not zeroed, a placed texture in a heap that is
//             already there, an upload page with its Map, and the release of each.
//   --layer   the layer's CreateTexture2D + CreateShaderResourceView as the game's resource-creator thread calls them
//             while the player walks (BSD3DResourceCreator::CreateDeferredTextureCopyRequested: block-compressed, all
//             mips, the new mips given as initial data and the shared ones not; a few a frame), a ring of live textures
//             whose oldest are released. Reports the create call's time and the frame thread's frame times. The path is
//             chosen by the environment (F4RHI_PLACED and its sub-switches), so before and after are the same program.
//   --churn   thousands of small textures and buffers created and released a second for --seconds, contents read back
//             and compared, the "released while a list in flight still reads it" case every frame, memory watched.
//
// Meanwhile the first thread draws --heavy full-screen passes into a 3840x2160 target and presents, and (--as) a third
// builds bottom-level acceleration structures on the same queue without pause.
//
// Build and run: powershell -File rhi\bench_tex.ps1 [-NoBuild] --raw|--layer|--churn [--seconds N] [--heavy N] [--as] [--idle]
#include "native/n11.cpp"
#include <cstdint>
#include <thread>
#include <functional>
#include <psapi.h>
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "user32.lib")

using Microsoft::WRL::ComPtr;
static void Die(const char* f, ...) { char b[2048]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); printf("FAILED: %s\n", b); fflush(stdout); _exit(1); }
#define HR(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) Die("line %d: %s -> 0x%08lx", __LINE__, #x, (unsigned long)hr_); } while (0)
static double Ms(LONGLONG ticks) { static LARGE_INTEGER f = {}; if (!f.QuadPart) QueryPerformanceFrequency(&f); return ticks * 1000.0 / f.QuadPart; }
static LONGLONG Now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
struct Rng { uint64_t s; uint32_t operator()() { s = s * 6364136223846793005ull + 1442695040888963407ull; return (uint32_t)(s >> 33); } uint32_t operator()(uint32_t n) { return (*this)() % n; } };
static void LogLine(const char* line) { printf("  [n11] %s\n", line); }

struct Dist {
    std::vector<double> v; std::mutex m;
    void Add(double ms) { std::lock_guard<std::mutex> h(m); v.push_back(ms); }
    void Print(const char* what)
    {
        std::lock_guard<std::mutex> h(m); if (v.empty()) return; std::sort(v.begin(), v.end()); double sum = 0; for (double x : v) sum += x;
        auto at = [&](double q) { size_t i = (size_t)(q * (v.size() - 1) + 0.5); return v[i]; };
        printf("    %-52s n %6zu  median %8.3f  p90 %8.3f  p99 %8.3f  max %8.3f ms  (sum %.0f ms)\n", what, v.size(), at(0.5), at(0.9), at(0.99), v.back(), sum);
    }
};

static IDXGIAdapter* TestAdapter()
{
    static ComPtr<IDXGIAdapter1> found; static bool looked = false; if (looked) return found.Get(); looked = true;
    char want[64] = ""; if (!GetEnvironmentVariableA("N11_TEST_ADAPTER", want, sizeof want) || !want[0]) return nullptr;
    ComPtr<IDXGIFactory1> f; CreateDXGIFactory1(IID_PPV_ARGS(&f));
    for (UINT i = 0; f && !found && f->EnumAdapters1(i, &found) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 d = {}; found->GetDesc1(&d); char name[128] = ""; WideCharToMultiByte(CP_ACP, 0, d.Description, -1, name, sizeof name, nullptr, nullptr);
        bool match = false; for (const char* s = name; *s && !match; ++s) match = _strnicmp(s, want, strlen(want)) == 0; if (!match) found.Reset();
    }
    return found.Get();
}
static ComPtr<IDXGIAdapter3> g_adapter3;
static double VideoMb() { DXGI_QUERY_VIDEO_MEMORY_INFO i = {}; if (!g_adapter3 || FAILED(g_adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &i))) return 0; return i.CurrentUsage / 1048576.0; }
static double BudgetMb() { DXGI_QUERY_VIDEO_MEMORY_INFO i = {}; if (!g_adapter3 || FAILED(g_adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &i))) return 0; return i.Budget / 1048576.0; }
static double PrivateMb() { PROCESS_MEMORY_COUNTERS_EX c = {}; c.cb = sizeof c; GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&c, sizeof c); return c.PrivateUsage / 1048576.0; }

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }
static HWND MakeWindow()
{
    WNDCLASSA wc = {}; wc.lpfnWndProc = WndProc; wc.hInstance = GetModuleHandleA(nullptr); wc.lpszClassName = "n11texbench"; RegisterClassA(&wc);
    RECT r = { 0, 0, 320, 240 }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND h = CreateWindowExA(WS_EX_NOACTIVATE, "n11texbench", "texture bench", WS_OVERLAPPEDWINDOW, 40, 60, r.right - r.left, r.bottom - r.top, nullptr, nullptr, GetModuleHandleA(nullptr), nullptr); ShowWindow(h, SW_SHOWNOACTIVATE); return h;
}

struct Options { int mode = 0, seconds = 15, heavy = 6, perBurst = 3, burstMs = 8, live = 300; bool as = false, idle = false, full = false, pso = false; };
static Options o;
static std::vector<unsigned char> g_blob;   // 48 MB of bytes that are not all the same
static std::atomic<bool> g_stop{ false }; static std::atomic<int> g_phase{ 0 };   // g_phase: which of the frame thread's lists of frame times a frame goes to

// ---- the frame thread: a heavy frame through the layer ------------------------------------------------------------
struct Frame {
    ID3D11Device* dev; ID3D11DeviceContext* ctx; IDXGISwapChain* swap;
    ComPtr<ID3D11Texture2D> big, back; ComPtr<ID3D11RenderTargetView> bigView, backView; ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> ps;
    Dist times, phase[3], psoDraw; long frames = 0, psos = 0; std::vector<std::thread> helpers; std::mutex psLock; std::deque<ComPtr<ID3D11PixelShader>> fresh; std::vector<int> pending;
    void Setup()
    {
        static const char* src =
            "float4 vs(uint id : SV_VertexID) : SV_Position { return float4(float2((id << 1) & 2, id & 2) * 2 - 1, 0, 1); }\n"
            "float4 ps(float4 p : SV_Position) : SV_Target { float a = 0; for (int i = 0; i < 48; ++i) a += sin(p.x * 0.01 * i + a) * cos(p.y * 0.013 * i); return float4(a, a * 0.5, 0, 1); }\n";
        ComPtr<ID3DBlob> v, p, e;
        HR(D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &v, &e)); HR(D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &p, &e));
        HR(dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs)); HR(dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &ps));
        D3D11_TEXTURE2D_DESC d = {}; d.Width = 3840; d.Height = 2160; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        HR(dev->CreateTexture2D(&d, nullptr, &big)); HR(dev->CreateRenderTargetView(big.Get(), nullptr, &bigView));
        HR(swap->GetBuffer(0, IID_PPV_ARGS(&back))); HR(dev->CreateRenderTargetView(back.Get(), nullptr, &backView));
    }
    void One()
    {
        const LONGLONG t0 = Now();
        if (!o.idle) {
            ID3D11RenderTargetView* t = bigView.Get(); ctx->OMSetRenderTargets(1, &t, nullptr); D3D11_VIEWPORT vp = { 0, 0, 3840, 2160, 0, 1 }; ctx->RSSetViewports(1, &vp);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); ctx->IASetInputLayout(nullptr); ctx->VSSetShader(vs.Get(), nullptr, 0); ctx->PSSetShader(ps.Get(), nullptr, 0);
            for (int i = 0; i < o.heavy; ++i) ctx->Draw(3, 0);
            if (o.pso && pending.size() < 4) {   // --pso: pixel shaders never seen before, compiled by two helper threads; each makes the layer create a pipeline at its first draw
                if (helpers.empty()) for (int h = 0; h < 2; ++h) helpers.emplace_back([this, h] { for (int n = h; !g_stop.load(); n += 2) { char src[4000]; int at = snprintf(src, sizeof src, "float4 ps(float4 p : SV_Position) : SV_Target { float a = %d; ", n);
                    for (int k = 0; k < 24; ++k) at += snprintf(src + at, sizeof src - at, "a += sin(p.x * %d.5 + a) * cos(p.y * %d.25); ", n + k, k); snprintf(src + at, sizeof src - at, "return float4(a, a, 0, 1); }");
                    ComPtr<ID3DBlob> b, e; if (FAILED(D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &b, &e))) continue; ComPtr<ID3D11PixelShader> s; if (FAILED(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s))) continue;
                    for (;;) { { std::lock_guard<std::mutex> hold(psLock); if (fresh.size() < 8) { fresh.push_back(s); break; } } if (g_stop.load()) return; Sleep(1); } } });
                ComPtr<ID3D11PixelShader> s; { std::lock_guard<std::mutex> hold(psLock); if (!fresh.empty()) { s = fresh.front(); fresh.pop_front(); } }
                if (s) { D3D11_VIEWPORT tiny = { 0, 0, 64, 64, 0, 1 }; ctx->RSSetViewports(1, &tiny); ctx->PSSetShader(s.Get(), nullptr, 0); const LONGLONG p0 = Now(); ctx->Draw(3, 0); psoDraw.Add(Ms(Now() - p0)); ++psos; }
            }
        }
        ID3D11RenderTargetView* b = backView.Get(); const float c[4] = { 0.1f, (frames & 255) / 255.0f, 0.3f, 1 }; ctx->ClearRenderTargetView(b, c); ctx->OMSetRenderTargets(1, &b, nullptr);
        swap->Present(0, 0); if (o.idle) Sleep(8);
        MSG m; while (PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); }
        const double ms = Ms(Now() - t0); times.Add(ms); const int ph = g_phase.load(); if (ph > 0 && ph <= 3) phase[ph - 1].Add(ms); ++frames;
    }
};

// ---- the third thread: acceleration structures built without pause on the layer's queue ---------------------------
static std::atomic<long> g_builds{ 0 };
static void AsThread()
{
    ID3D12Device* d0 = N11_Device12(); ComPtr<ID3D12Device5> d; if (FAILED(d0->QueryInterface(IID_PPV_ARGS(&d)))) { printf("  no ID3D12Device5: no structures are built\n"); return; }
    const UINT n = 512, tris = n * n * 2; std::vector<float> v((size_t)tris * 9); Rng r = { 77 };
    for (UINT y = 0, k = 0; y < n; ++y) for (UINT x = 0; x < n; ++x) { float h[4]; for (auto& q : h) q = (r() & 1023) / 1023.0f; const float X = (float)x, Y = (float)y;
        const float t[18] = { X, Y, h[0], X + 1, Y, h[1], X, Y + 1, h[2], X + 1, Y, h[1], X + 1, Y + 1, h[3], X, Y + 1, h[2] }; memcpy(&v[(size_t)k * 9], t, sizeof t); k += 2; }
    auto buffer = [&](UINT64 bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state) { D3D12_HEAP_PROPERTIES hp = {}; hp.Type = heap; D3D12_RESOURCE_DESC b = n11::BufferDesc12(bytes, flags); ComPtr<ID3D12Resource> res; HR(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &b, state, nullptr, IID_PPV_ARGS(&res))); return res; };
    ComPtr<ID3D12Resource> vb = buffer(v.size() * 4, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ); void* cpu; HR(vb->Map(0, nullptr, &cpu)); memcpy(cpu, v.data(), v.size() * 4); vb->Unmap(0, nullptr);
    D3D12_RAYTRACING_GEOMETRY_DESC g = {}; g.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES; g.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE; g.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT; g.Triangles.VertexCount = tris * 3; g.Triangles.VertexBuffer.StartAddress = vb->GetGPUVirtualAddress(); g.Triangles.VertexBuffer.StrideInBytes = 12;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC b = {}; b.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL; b.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; b.Inputs.NumDescs = 1; b.Inputs.pGeometryDescs = &g; b.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info = {}; d->GetRaytracingAccelerationStructurePrebuildInfo(&b.Inputs, &info);
    ComPtr<ID3D12Resource> result = buffer(info.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE), scratch = buffer(info.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    b.DestAccelerationStructureData = result->GetGPUVirtualAddress(); b.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
    ComPtr<ID3D12CommandAllocator> alloc; HR(d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))); ComPtr<ID3D12GraphicsCommandList4> list; HR(d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list))); list->Close();
    ComPtr<ID3D12Fence> fence; HR(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))); HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr); UINT64 value = 0;
    printf("  structures: %u triangles a build, %.1f MB result, %.1f MB scratch\n", tris, info.ResultDataMaxSizeInBytes / 1048576.0, info.ScratchDataSizeInBytes / 1048576.0);
    while (!g_stop.load()) {
        HR(alloc->Reset()); HR(list->Reset(alloc.Get(), nullptr)); list->BuildRaytracingAccelerationStructure(&b, 0, nullptr); HR(list->Close());
        ID3D12CommandList* l[1] = { list.Get() }; N11_Queue12()->ExecuteCommandLists(1, l); N11_Queue12()->Signal(fence.Get(), ++value);
        fence->SetEventOnCompletion(value, ev); WaitForSingleObject(ev, 5000); ++g_builds;
    }
    CloseHandle(ev);
}

// ---- block-compressed textures of the game's sizes --------------------------------------------------------------------
struct Kind { const char* name; DXGI_FORMAT format; UINT size, blockBytes; };
static const Kind kKinds[] = { { "512 BC1", DXGI_FORMAT_BC1_UNORM, 512, 8 }, { "1024 BC3", DXGI_FORMAT_BC3_UNORM, 1024, 16 }, { "2048 BC1", DXGI_FORMAT_BC1_UNORM, 2048, 8 }, { "2048 BC7", DXGI_FORMAT_BC7_UNORM, 2048, 16 }, { "4096 BC1", DXGI_FORMAT_BC1_UNORM, 4096, 8 }, { "4096 BC7", DXGI_FORMAT_BC7_UNORM, 4096, 16 } };
static UINT64 BytesOf(const Kind& k) { UINT64 n = 0; for (UINT s = k.size; s; s >>= 1) { UINT b = s < 4 ? 1 : s / 4; n += (UINT64)b * b * k.blockBytes; } return n; }
static D3D12_RESOURCE_DESC Desc12(const Kind& k) { D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = k.size; d.Height = k.size; d.DepthOrArraySize = 1; UINT m = 0; for (UINT s = k.size; s; s >>= 1) ++m; d.MipLevels = (UINT16)m; d.Format = k.format; d.SampleDesc.Count = 1; return d; }

// ---- --raw ------------------------------------------------------------------------------------------------------------
static void Raw()
{
    ID3D12Device* d = N11_Device12(); D3D12_HEAP_PROPERTIES def = {}; def.Type = D3D12_HEAP_TYPE_DEFAULT; D3D12_HEAP_PROPERTIES up = {}; up.Type = D3D12_HEAP_TYPE_UPLOAD;
    { D3D12_FEATURE_DATA_D3D12_OPTIONS f = {}; d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &f, sizeof f); printf("  resource heap tier %d\n", (int)f.ResourceHeapTier); }
    enum { kCom512, kCom2048, kCom4096, kComNz2048, kHeapZ, kHeapNz, kHeapNz256, kPlaced2048, kPlaced4096, kUpload8, kBuf64k, kFoot, kN };
    static const char* names[kN] = { "committed texture 512 BC1 (0.2 MB)", "committed texture 2048 BC7 (5.6 MB)", "committed texture 4096 BC7 (22 MB)", "committed 2048 BC7, CREATE_NOT_ZEROED", "CreateHeap 64 MB, zeroed", "CreateHeap 64 MB, CREATE_NOT_ZEROED", "CreateHeap 256 MB, CREATE_NOT_ZEROED",
        "CreatePlacedResource 2048 BC7 (heap is there)", "CreatePlacedResource 4096 BC7 (heap is there)", "upload page 8 MB: committed + Map", "committed buffer 64 KB", "GetCopyableFootprints + GetResourceAllocationInfo" };
    Dist make[kN], drop[kN];
    D3D12_HEAP_DESC hd = {}; hd.SizeInBytes = 64ull << 20; hd.Properties = def; hd.Alignment = 65536; hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
    ComPtr<ID3D12Heap> keep; HR(d->CreateHeap(&hd, IID_PPV_ARGS(&keep)));
    const LONGLONG end = Now() + (LONGLONG)o.seconds * 10000000ll; int round = 0;
    while (Now() < end) {
        for (int k = 0; k < kN; ++k) {
            ComPtr<ID3D12Resource> r; ComPtr<ID3D12Heap> h; LONGLONG t0 = Now(); HRESULT hr = S_OK;
            auto tex = [&](int kind, D3D12_HEAP_FLAGS flags) { D3D12_RESOURCE_DESC x = Desc12(kKinds[kind]); hr = d->CreateCommittedResource(&def, flags, &x, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r)); };
            switch (k) {
            case kCom512: tex(0, D3D12_HEAP_FLAG_NONE); break; case kCom2048: tex(3, D3D12_HEAP_FLAG_NONE); break; case kCom4096: tex(5, D3D12_HEAP_FLAG_NONE); break; case kComNz2048: tex(3, D3D12_HEAP_FLAG_CREATE_NOT_ZEROED); break;
            case kHeapZ: hd.SizeInBytes = 64ull << 20; hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES; hr = d->CreateHeap(&hd, IID_PPV_ARGS(&h)); break;
            case kHeapNz: hd.SizeInBytes = 64ull << 20; hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES | D3D12_HEAP_FLAG_CREATE_NOT_ZEROED; hr = d->CreateHeap(&hd, IID_PPV_ARGS(&h)); break;
            case kHeapNz256: if (round % 4) continue; hd.SizeInBytes = 256ull << 20; hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES | D3D12_HEAP_FLAG_CREATE_NOT_ZEROED; hr = d->CreateHeap(&hd, IID_PPV_ARGS(&h)); break;
            case kPlaced2048: { D3D12_RESOURCE_DESC x = Desc12(kKinds[3]); hr = d->CreatePlacedResource(keep.Get(), 0, &x, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r)); } break;
            case kPlaced4096: { D3D12_RESOURCE_DESC x = Desc12(kKinds[5]); hr = d->CreatePlacedResource(keep.Get(), 0, &x, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r)); } break;
            case kUpload8: { D3D12_RESOURCE_DESC x = n11::BufferDesc12((8 << 20) + 65536); hr = d->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &x, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&r)); void* p = nullptr; if (SUCCEEDED(hr)) hr = r->Map(0, nullptr, &p); } break;
            case kBuf64k: { D3D12_RESOURCE_DESC x = n11::BufferDesc12(65536); hr = d->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &x, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r)); } break;
            case kFoot: { D3D12_RESOURCE_DESC x = Desc12(kKinds[3]); D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp[16]; UINT rows[16]; UINT64 rb[16], total; d->GetCopyableFootprints(&x, 0, x.MipLevels, 0, fp, rows, rb, &total); d->GetResourceAllocationInfo(0, 1, &x); } break;
            }
            make[k].Add(Ms(Now() - t0)); if (FAILED(hr)) Die("raw kind %d -> 0x%08lx", k, (unsigned long)hr);
            t0 = Now(); r.Reset(); h.Reset(); if (k != kFoot) drop[k].Add(Ms(Now() - t0));
            Sleep(1);
        }
        ++round;
    }
    printf("create (one call each, 1 ms apart):\n"); for (int k = 0; k < kN; ++k) make[k].Print(names[k]);
    printf("release of the same (final Release):\n"); for (int k = 0; k < kN; ++k) drop[k].Print(names[k]);
}

// ---- --raw2: the same calls while other threads of the process create or release committed resources -----------------
static void Raw2()
{
    ID3D12Device* d = N11_Device12(); D3D12_HEAP_PROPERTIES def = {}; def.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_HEAP_DESC hd = {}; hd.SizeInBytes = 64ull << 20; hd.Properties = def; hd.Alignment = 65536; hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
    ComPtr<ID3D12Heap> keep; HR(d->CreateHeap(&hd, IID_PPV_ARGS(&keep)));
    auto makeSmall = [&](std::vector<ComPtr<ID3D12Resource>>& out, int n) { for (int i = 0; i < n; ++i) { D3D12_RESOURCE_DESC x = (i & 1) ? Desc12(kKinds[0]) : n11::BufferDesc12(16384 + (i % 7) * 8192); ComPtr<ID3D12Resource> r; HR(d->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &x, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r))); out.push_back(std::move(r)); } };
    auto measure = [&](const char* phase, const std::function<bool()>& going, int most) {
        Dist com, placed, heap; int n = 0;
        while (going() && n++ < most) {
            { D3D12_RESOURCE_DESC x = Desc12(kKinds[3]); ComPtr<ID3D12Resource> r; LONGLONG t0 = Now(); HR(d->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &x, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r))); com.Add(Ms(Now() - t0)); }
            { D3D12_RESOURCE_DESC x = Desc12(kKinds[3]); ComPtr<ID3D12Resource> r; LONGLONG t0 = Now(); HR(d->CreatePlacedResource(keep.Get(), 0, &x, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r))); placed.Add(Ms(Now() - t0)); }
            if (n % 8 == 0) { ComPtr<ID3D12Heap> h; LONGLONG t0 = Now(); HR(d->CreateHeap(&hd, IID_PPV_ARGS(&h))); heap.Add(Ms(Now() - t0)); }
            Sleep(1);
        }
        printf("%s:\n", phase); com.Print("committed texture 2048 BC7 (5.6 MB)"); placed.Print("CreatePlacedResource 2048 BC7 (heap is there)"); heap.Print("CreateHeap 64 MB");
    };
    LONGLONG end = Now() + 30000000ll; measure("nothing else alive", [&] { return Now() < end; }, 100000);
    std::vector<ComPtr<ID3D12Resource>> many; LONGLONG t0 = Now(); makeSmall(many, 24000); printf("24,000 small committed resources made in %.0f ms (%.3f ms each); video memory %.0f MB\n", Ms(Now() - t0), Ms(Now() - t0) / 24000, VideoMb());
    end = Now() + 30000000ll; measure("24,000 committed resources alive", [&] { return Now() < end; }, 100000);
    { std::atomic<bool> busy{ true }; double took = 0; std::thread rel([&] { LONGLONG a = Now(); many.clear(); took = Ms(Now() - a); busy = false; });
      measure("another thread releases the 24,000 in a loop", [&] { return busy.load(); }, 100000); rel.join(); printf("  (the release of 24,000 took %.0f ms, %.3f ms each)\n", took, took / 24000); }
    { std::atomic<bool> busy{ true }; std::vector<ComPtr<ID3D12Resource>> more; std::thread mk([&] { makeSmall(more, 12000); busy = false; });
      measure("another thread creates 12,000 committed resources in a loop", [&] { return busy.load(); }, 100000); mk.join();
      std::atomic<bool> busy2{ true }; std::vector<ComPtr<ID3D12Resource>> half(std::make_move_iterator(more.begin() + 6000), std::make_move_iterator(more.end())); more.resize(6000);
      std::thread r1([&] { more.clear(); }), r2([&] { half.clear(); busy2 = false; });
      measure("two threads release 6,000 each", [&] { return busy2.load(); }, 100000); r1.join(); r2.join(); }
}

// ---- --commit: what the system's commit charge does when video memory is allocated -----------------------------------
static double CommitMb(double* limit) { PERFORMANCE_INFORMATION p = {}; p.cb = sizeof p; GetPerformanceInfo(&p, sizeof p); if (limit) *limit = (double)p.CommitLimit * p.PageSize / 1048576.0; return (double)p.CommitTotal * p.PageSize / 1048576.0; }
static void Commit()
{
    ID3D12Device* d = N11_Device12(); D3D12_HEAP_PROPERTIES def = {}; def.Type = D3D12_HEAP_TYPE_DEFAULT; double limit = 0; double c0 = CommitMb(&limit);
    printf("system commit %.0f MB of %.0f MB (%.0f MB left); this process: video memory %.0f MB, private bytes %.0f MB\n", c0, limit, limit - c0, VideoMb(), PrivateMb());
    if (limit - c0 < 900) { printf("less than 900 MB of commit left: nothing is allocated (other programs would be at risk)\n"); return; }
    { std::vector<ComPtr<ID3D12Resource>> v; Dist t; const double p0 = PrivateMb(), v0 = VideoMb();
      for (int i = 0; i < 40; ++i) { D3D12_RESOURCE_DESC x = Desc12(kKinds[3]); ComPtr<ID3D12Resource> r; LONGLONG t0 = Now(); HR(d->CreateCommittedResource(&def, D3D12_HEAP_FLAG_NONE, &x, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r))); t.Add(Ms(Now() - t0)); v.push_back(std::move(r)); }
      Sleep(300); const double c1 = CommitMb(nullptr); printf("40 committed textures of 5.6 MB (224 MB): system commit %+.0f MB, video memory %+.0f MB, private bytes %+.0f MB\n", c1 - c0, VideoMb() - v0, PrivateMb() - p0); t.Print("  CreateCommittedResource");
      v.clear(); Sleep(300); printf("  released: system commit %+.0f MB against the start\n", CommitMb(nullptr) - c0); }
    for (int nz = 0; nz < 2; ++nz) { std::vector<ComPtr<ID3D12Heap>> v; Dist t; const double a = CommitMb(nullptr), v0 = VideoMb();
      D3D12_HEAP_DESC hd = {}; hd.SizeInBytes = 64ull << 20; hd.Properties = def; hd.Alignment = 65536; hd.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES | (nz ? D3D12_HEAP_FLAG_CREATE_NOT_ZEROED : D3D12_HEAP_FLAG_NONE);
      for (int i = 0; i < 4; ++i) { ComPtr<ID3D12Heap> h; LONGLONG t0 = Now(); HR(d->CreateHeap(&hd, IID_PPV_ARGS(&h))); t.Add(Ms(Now() - t0)); v.push_back(std::move(h)); }
      const double p0 = PrivateMb(); for (int i = 0; i < 12; ++i) { ComPtr<ID3D12Heap> h; HR(d->CreateHeap(&hd, IID_PPV_ARGS(&h))); v.push_back(std::move(h)); }
      Sleep(300); printf("16 heaps of 64 MB%s (1024 MB): system commit %+.0f MB, video memory %+.0f MB, private bytes %+.0f MB (of the last 12: 768 MB)\n", nz ? ", CREATE_NOT_ZEROED" : "", CommitMb(nullptr) - a, VideoMb() - v0, PrivateMb() - p0); t.Print("  CreateHeap"); v.clear(); Sleep(300); }
    { D3D12_HEAP_PROPERTIES up = {}; up.Type = D3D12_HEAP_TYPE_UPLOAD; std::vector<ComPtr<ID3D12Resource>> v; const double a = CommitMb(nullptr), p0 = PrivateMb();
      for (int i = 0; i < 16; ++i) { D3D12_RESOURCE_DESC x = n11::BufferDesc12(8 << 20); ComPtr<ID3D12Resource> r; HR(d->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &x, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&r))); v.push_back(std::move(r)); }
      Sleep(300); printf("16 upload buffers of 8 MB (128 MB): system commit %+.0f MB, private bytes %+.0f MB\n", CommitMb(nullptr) - a, PrivateMb() - p0); }
}

// ---- --layer ----------------------------------------------------------------------------------------------------------
static HRESULT MakeTex(ID3D11Device* dev, const Kind& k, UINT firstGiven, UINT lastGiven, Rng& r, ID3D11Texture2D** tex, ID3D11ShaderResourceView** view)
{   // mips firstGiven..lastGiven come with data, the others without (the game: the mips the old texture already has are copied in on the frame thread)
    D3D11_TEXTURE2D_DESC d = {}; d.Width = d.Height = k.size; d.ArraySize = 1; d.Format = k.format; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init[16] = {}; UINT mips = 0; const unsigned char* p = g_blob.data() + (size_t)r(256) * 4096;
    for (UINT s = k.size; s; s >>= 1) { UINT blocks = s < 4 ? 1 : s / 4; if (mips >= firstGiven && mips <= lastGiven) { init[mips].pSysMem = p; init[mips].SysMemPitch = blocks * k.blockBytes; } p += (size_t)blocks * blocks * k.blockBytes; ++mips; }
    d.MipLevels = mips;
    HRESULT hr = dev->CreateTexture2D(&d, init, tex); if (FAILED(hr)) return hr;
    return dev->CreateShaderResourceView(*tex, nullptr, view);
}
static void PoolLine(const char* when);
static double CommitMb(double* limit);
static void Layer(ID3D11Device* dev)
{
    { double limit = 0; const double left = (CommitMb(&limit), limit - CommitMb(nullptr)), want = o.live * 6.5 + 6000; if (left < want) { const int was = o.live; o.live = left > 7000 ? (int)((left - 6000) / 6.5) : 100; printf("system commit left %.0f MB: %d textures are kept alive, not %d\n", left, o.live, was); } }
    PoolLine("before the first texture");
    // what a walk across cell borders asks for: mostly 2048 textures, some 1024 and 4096; two in three are upgrades whose
    // lower mips are not given (unless --full)
    static const int pick[10] = { 3, 3, 2, 3, 1, 2, 4, 3, 0, 5 };
    Dist all, byKind[6], rel; std::deque<std::pair<ID3D11Texture2D*, ID3D11ShaderResourceView*>> live; Rng r = { 0x51ull }; UINT64 bytes = 0; long made = 0;
    const LONGLONG end = Now() + (LONGLONG)o.seconds * 10000000ll;
    while (Now() < end) {
        for (int i = 0; i < o.perBurst; ++i) {
            const int ki = pick[r(10)]; const Kind& k = kKinds[ki]; const bool upgrade = !o.full && r(3) != 0; ID3D11Texture2D* t = nullptr; ID3D11ShaderResourceView* v = nullptr;
            const LONGLONG t0 = Now(); HR(MakeTex(dev, k, 0, upgrade ? 0 : 99, r, &t, &v)); const double ms = Ms(Now() - t0);
            all.Add(ms); byKind[ki].Add(ms); live.push_back({ t, v }); bytes += BytesOf(k); ++made;
        }
        while ((int)live.size() > o.live) { const LONGLONG t0 = Now(); live.front().second->Release(); live.front().first->Release(); rel.Add(Ms(Now() - t0)); live.pop_front(); }
        Sleep((DWORD)o.burstMs);
    }
    printf("layer: %ld textures (%.0f MB) created by the loader thread, %d every %d ms, %d kept alive:\n", made, bytes / 1048576.0, o.perBurst, o.burstMs, o.live);
    all.Print("CreateTexture2D + view, all"); for (int i = 0; i < 6; ++i) { char n[64]; snprintf(n, sizeof n, "  %s (%.1f MB)", kKinds[i].name, BytesOf(kKinds[i]) / 1048576.0); byKind[i].Print(n); }
    rel.Print("Release of texture and view (the calls)");
    PoolLine("at the end, textures alive");
    // a cell arriving and one leaving: 3,000 small textures and 3,000 buffers created as fast as the calls return, then
    // those and everything still alive released at once; the frame thread's frames meanwhile and in the second after
    {
        std::vector<ID3D11Texture2D*> t(3000); std::vector<ID3D11ShaderResourceView*> v(3000); std::vector<ID3D11Buffer*> b(3000); Dist mk; g_phase = 1; const LONGLONG a0 = Now();
        for (int i = 0; i < 3000; ++i) {
            LONGLONG t0 = Now(); HR(MakeTex(dev, kKinds[i % 7 == 0 ? 2 : i % 3 == 0 ? 1 : 0], 0, 99, r, &t[i], &v[i])); mk.Add(Ms(Now() - t0));
            D3D11_BUFFER_DESC d = {}; d.ByteWidth = (4096 + r(120 << 10)) & ~3u; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = (i & 1) ? D3D11_BIND_VERTEX_BUFFER : D3D11_BIND_SHADER_RESOURCE; if (!(i & 1)) { d.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; d.StructureByteStride = 16; d.ByteWidth &= ~15u; }
            D3D11_SUBRESOURCE_DATA init = { g_blob.data() + (size_t)r(256) * 4096, 0, 0 }; t0 = Now(); HR(dev->CreateBuffer(&d, &init, &b[i])); mk.Add(Ms(Now() - t0));
        }
        printf("burst: 3,000 textures and 3,000 buffers created in %.0f ms\n", Ms(Now() - a0)); mk.Print("create call in the burst"); PoolLine("after the burst"); Sleep(300);
        g_phase = 2; const LONGLONG r0 = Now();
        for (int i = 0; i < 3000; ++i) { v[i]->Release(); t[i]->Release(); b[i]->Release(); } for (auto& l : live) { l.second->Release(); l.first->Release(); }
        printf("release: %zu textures with their views and 3,000 buffers released at once, %.1f ms in the Release calls\n", 3000 + live.size(), Ms(Now() - r0)); live.clear(); Sleep(1500); g_phase = 0;
    }
}
static void PoolLine(const char* when)
{
    n11::Device& c = n11::g_device->core;
    double limit = 0; const double commit = CommitMb(&limit);
    printf("  %s: video memory %.0f MB, private bytes %.0f MB, system commit %.0f of %.0f MB, upload pool %.0f MB (%llu large pages given back); %s\n", when, VideoMb(), PrivateMb(), commit, limit, c.upload.bytes / 1048576.0, c.upload.pagesTrimmed.load(), n11::CreateStatLine().c_str()); printf("    %s; upload pages ahead %llu, on a calling thread %llu\n", c.pool.Line().c_str(), c.upload.pagesAhead.load(), c.upload.pagesInline.load());
    printf("    the layer holds: %s\n", n11::AccountLine().c_str());
    if (c.placed.on == 1) printf("    F4RHI_PLACED=1: %llu resources placed now (%llu MB) in %llu heaps of 64 MB (%llu MB), none ever released\n", c.placed.placedNow.load(), c.placed.unitsNow.load() >> 4, c.placed.heapsMade.load(), c.placed.heapsMade.load() * 64);
}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--raw") o.mode = 1; else if (a == "--raw2") o.mode = 4; else if (a == "--commit") o.mode = 5; else if (a == "--layer") o.mode = 2; else if (a == "--churn") o.mode = 3; else if (a == "--as") o.as = true; else if (a == "--idle") o.idle = true; else if (a == "--full") o.full = true; else if (a == "--pso") o.pso = true;
        else if (a == "--seconds" && i + 1 < argc) o.seconds = atoi(argv[++i]); else if (a == "--heavy" && i + 1 < argc) o.heavy = atoi(argv[++i]); else if (a == "--burst" && i + 1 < argc) o.perBurst = atoi(argv[++i]);
        else if (a == "--every" && i + 1 < argc) o.burstMs = atoi(argv[++i]); else if (a == "--live" && i + 1 < argc) o.live = atoi(argv[++i]); else { printf("unknown option %s\n", a.c_str()); return 2; }
    }
    if (!o.mode) { printf("one of --raw, --layer, --churn\n"); return 2; }
    if (o.seconds > 600) o.seconds = 600;
    { ComPtr<IDXGIFactory1> f; ComPtr<IDXGIAdapter> a = TestAdapter(); if (a || (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) && SUCCEEDED(f->EnumAdapters(0, &a)))) { DXGI_ADAPTER_DESC d; a->GetDesc(&d); printf("adapter: %ls\n", d.Description); a.As(&g_adapter3); } }
    { char e[64]; const char* names[] = { "F4RHI_PLACED", "F4RHI_PLACED_NODATA", "F4RHI_PLACED_ZEROED", "F4RHI_PLACED_AHEAD", "F4RHI_PLACED_MB", "F4RHI_PLACED_KEEPMB", "F4RHI_PLACED_UPLOAD", "F4RHI_RELEASETHREAD", "F4RHI_RELEASEMS" };
      printf("switches:"); bool any = false; for (auto* n : names) if (GetEnvironmentVariableA(n, e, sizeof e)) { printf(" %s=%s", n, e); any = true; } printf("%s\n", any ? "" : " none"); }
    printf("game running: %s; video memory in use by this process before the device %.0f MB, budget %.0f MB\n", FindWindowA("Fallout4", nullptr) ? "YES (timings are shared-GPU)" : "no", VideoMb(), BudgetMb());
    g_blob.resize(48 << 20); { Rng r = { 42 }; for (size_t i = 0; i < g_blob.size(); i += 4) { uint32_t v = r(); memcpy(&g_blob[i], &v, 4); } }
    N11_SetLog(LogLine); n11::g_createStatsOn = true;
    HWND w = MakeWindow(); DXGI_SWAP_CHAIN_DESC sd = {}; sd.BufferDesc.Width = 320; sd.BufferDesc.Height = 240; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 2; sd.OutputWindow = w; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL got; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; IDXGISwapChain* swap = nullptr;
    HR(N11_Create(TestAdapter(), 0, &sd, &swap, &dev, &got, &ctx));
    Frame f; f.dev = dev; f.ctx = ctx; f.swap = swap; f.Setup();
    for (int i = 0; i < 30; ++i) f.One(); { std::lock_guard<std::mutex> h(f.times.m); f.times.v.clear(); }
    printf("frame thread: %s%s\n", o.idle ? "idle (a present every 8 ms)" : "heavy frame at 3840x2160", o.as ? ", a third thread builds acceleration structures without pause" : "");
    std::thread as; if (o.as) as = std::thread(AsThread);
    std::thread work; extern void Churn(ID3D11Device*, ID3D11DeviceContext*, Frame&);
    if (o.mode == 1) work = std::thread(Raw); else if (o.mode == 4) work = std::thread(Raw2); else if (o.mode == 5) work = std::thread(Commit); else if (o.mode == 2) work = std::thread(Layer, dev);
    if (o.mode == 3) Churn(dev, ctx, f);
    else { std::atomic<bool> done{ false }; std::thread waiter([&] { work.join(); done = true; }); while (!done.load()) f.One(); waiter.join(); }
    g_stop = true; if (as.joinable()) as.join();
    f.times.Print("frame thread: frame time"); f.phase[0].Print("frame thread: frames during the burst of creates"); f.phase[1].Print("frame thread: frames in the 1.5 s after the release"); f.psoDraw.Print("frame thread: first draw with a new pixel shader"); for (auto& h : f.helpers) h.join(); printf("    frames %ld, structures built %ld\n", f.frames, g_builds.load());
    for (int i = 0; i < 8; ++i) f.One(); n11::g_device->immediate->Submit(true); n11::g_device->core.Collect(true);
    PoolLine("after everything was released");
    fflush(stdout); _exit(0);   // the device and the swap chain stay for the life of the process
}

// ---- --churn ----------------------------------------------------------------------------------------------------------
// Every resource carries a pattern made from its number; what is read back must be that pattern.
static void Fill(std::vector<unsigned char>& out, size_t bytes, UINT id) { out.resize(bytes); Rng r = { 0x9e3779b97f4a7c15ull ^ ((uint64_t)id << 20) }; size_t i = 0; for (; i + 4 <= bytes; i += 4) { uint32_t v = r(); memcpy(&out[i], &v, 4); } for (; i < bytes; ++i) out[i] = (unsigned char)r(); }
struct Made { ID3D11Texture2D* tex = nullptr; ID3D11Buffer* buf = nullptr; ID3D11ShaderResourceView* view = nullptr; UINT id = 0, size = 0, mips = 0, bytes = 0; bool data = true; };
static std::atomic<long> g_bad{ 0 }, g_checked{ 0 };
static void Bad(const char* what, const Made& m, UINT mip) { if (g_bad++ < 12) printf("  WRONG CONTENTS: %s, resource %u (%s, size %u, mip %u)\n", what, m.id, m.tex ? "texture" : "buffer", m.size, mip); }
static Made MakeOne(ID3D11Device* dev, UINT id, Rng& r)
{
    Made m; m.id = id; std::vector<unsigned char> bytes;
    if (r(3) == 0) {   // a buffer of 256 bytes to 256 KB
        m.bytes = (256 + r(r(4) ? 16 << 10 : 256 << 10)) & ~3u; Fill(bytes, m.bytes, id); D3D11_BUFFER_DESC d = {}; d.ByteWidth = m.bytes; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = (id & 1) ? D3D11_BIND_VERTEX_BUFFER : D3D11_BIND_INDEX_BUFFER;
        m.data = r(8) != 0; if (!m.data) d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_VERTEX_BUFFER; D3D11_SUBRESOURCE_DATA init = { bytes.data(), 0, 0 }; HR(dev->CreateBuffer(&d, m.data ? &init : nullptr, &m.buf)); return m;   // (without data: zeros)
    }
    static const UINT sizes[6] = { 64, 128, 256, 256, 512, 1024 }; m.size = sizes[r(6)]; m.data = r(8) != 0; for (UINT s = m.size; s; s >>= 1) ++m.mips;
    D3D11_TEXTURE2D_DESC d = {}; d.Width = d.Height = m.size; d.MipLevels = m.mips; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    size_t total = 0; for (UINT s = m.size; s; s >>= 1) total += (size_t)s * s * 4; Fill(bytes, total, id);
    D3D11_SUBRESOURCE_DATA init[12] = {}; size_t at = 0; UINT k = 0; for (UINT s = m.size; s; s >>= 1, ++k) { init[k].pSysMem = bytes.data() + at; init[k].SysMemPitch = s * 4; at += (size_t)s * s * 4; }
    HR(dev->CreateTexture2D(&d, m.data ? init : nullptr, &m.tex)); HR(dev->CreateShaderResourceView(m.tex, nullptr, &m.view)); return m;   // (without data: Direct3D 11 hands out zeros)
}
struct Check { Made m; ComPtr<ID3D11Texture2D> stagingTex; ComPtr<ID3D11Buffer> stagingBuf; };
// Records the copy of `m` into a staging resource (the immediate context's thread).
static Check CopyOut(ID3D11Device* dev, ID3D11DeviceContext* ctx, const Made& m)
{
    Check c; c.m = m;
    if (m.buf) { D3D11_BUFFER_DESC d = {}; d.ByteWidth = m.bytes; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; HR(dev->CreateBuffer(&d, nullptr, &c.stagingBuf)); ctx->CopyResource(c.stagingBuf.Get(), m.buf); }
    else { D3D11_TEXTURE2D_DESC d = {}; d.Width = d.Height = m.size; d.MipLevels = m.mips; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; HR(dev->CreateTexture2D(&d, nullptr, &c.stagingTex)); ctx->CopyResource(c.stagingTex.Get(), m.tex); }
    return c;
}
static void Verify(ID3D11DeviceContext* ctx, Check& c, const char* what)
{
    std::vector<unsigned char> want; ++g_checked;
    if (c.m.buf) { if (c.m.data) Fill(want, c.m.bytes, c.m.id); else want.assign(c.m.bytes, 0); D3D11_MAPPED_SUBRESOURCE map; HR(ctx->Map(c.stagingBuf.Get(), 0, D3D11_MAP_READ, 0, &map)); if (memcmp(map.pData, want.data(), c.m.bytes)) Bad(what, c.m, 0); ctx->Unmap(c.stagingBuf.Get(), 0); return; }
    size_t total = 0; for (UINT s = c.m.size; s; s >>= 1) total += (size_t)s * s * 4; if (c.m.data) Fill(want, total, c.m.id); else want.assign(total, 0);
    size_t at = 0; UINT k = 0;
    for (UINT s = c.m.size; s; s >>= 1, ++k) {
        D3D11_MAPPED_SUBRESOURCE map; HR(ctx->Map(c.stagingTex.Get(), k, D3D11_MAP_READ, 0, &map)); bool same = true;
        for (UINT y = 0; y < s && same; ++y) same = memcmp((const unsigned char*)map.pData + (size_t)y * map.RowPitch, want.data() + at + (size_t)y * s * 4, (size_t)s * 4) == 0;
        ctx->Unmap(c.stagingTex.Get(), k); if (!same) { Bad(what, c.m, k); break; } at += (size_t)s * s * 4;
    }
}
static void Drop(Made& m) { if (m.view) m.view->Release(); if (m.tex) m.tex->Release(); if (m.buf) m.buf->Release(); m = Made(); }
void Churn(ID3D11Device* dev, ID3D11DeviceContext* ctx, Frame& f)
{
    // two loader threads each keep a ring of resources alive and replace them as fast as --every allows; they hand a
    // share of what they retire to the frame thread, which reads it back before releasing it
    std::mutex lock; std::deque<Made> handed; std::atomic<UINT> nextId{ 1 }; std::atomic<long> created{ 0 }, released{ 0 }; Dist make;
    auto loader = [&](int which) {
        Rng r = { 0xc0ffeeull + which }; std::deque<Made> ring;
        while (!g_stop.load()) {
            for (int i = 0; i < o.perBurst * 8; ++i) { const LONGLONG t0 = Now(); ring.push_back(MakeOne(dev, nextId++, r)); make.Add(Ms(Now() - t0)); ++created; }
            while ((int)ring.size() > o.live * 4) {
                Made m = ring.front(); ring.pop_front();
                if (r(16) == 0) { std::lock_guard<std::mutex> h(lock); if (handed.size() < 64) { handed.push_back(m); continue; } }
                Drop(m); ++released;
            }
            if (o.burstMs) Sleep((DWORD)o.burstMs > 4 ? 4 : (DWORD)o.burstMs);
        }
        for (auto& m : ring) { Drop(m); ++released; }
    };
    std::thread a(loader, 0), b(loader, 1);
    const LONGLONG start = Now(), end = start + (LONGLONG)o.seconds * 10000000ll; LONGLONG nextLine = start; std::deque<Check> pending; Rng r = { 0xabcull }; double videoMax = 0, video0 = VideoMb();
    while (Now() < end) {
        // (1) what the loaders handed over: copy out, verify a frame later, then release
        std::deque<Made> mine; { std::lock_guard<std::mutex> h(lock); mine.swap(handed); }
        std::vector<Check> now; for (auto& m : mine) now.push_back(CopyOut(dev, ctx, m));
        // (2) released while a list in flight reads it: the copy is recorded, the resource released at once, and resources of
        //     the same description are created before anything is submitted. The copy must still read the first one.
        Made first = MakeOne(dev, nextId++, r); Check early = CopyOut(dev, ctx, first); Made gone = first; Drop(gone); ++released; ++created;
        Made again[4]; { Rng same = { 0xabcull }; for (auto& m : again) { m = MakeOne(dev, nextId++, r); ++created; } }
        f.One(); f.One();
        Verify(ctx, early, "released while its copy was in flight"); for (auto& c : now) { Verify(ctx, c, "live resource"); Made m = c.m; Drop(m); ++released; }
        for (auto& m : again) { Check c = CopyOut(dev, ctx, m); pending.push_back(std::move(c)); }
        while (pending.size() > 8) { Verify(ctx, pending.front(), "created right after a release"); Made m = pending.front().m; Drop(m); ++released; pending.pop_front(); }
        const double v = VideoMb(); if (v > videoMax) videoMax = v;
        if (Now() >= nextLine) { nextLine += 100000000ll; char w[64]; snprintf(w, sizeof w, "%4.0f s: %ld created, %ld released, %ld checked, %ld wrong", Ms(Now() - start) / 1000, created.load(), released.load(), g_checked.load(), g_bad.load()); PoolLine(w); }
    }
    g_stop = true; a.join(); b.join(); while (!pending.empty()) { Verify(ctx, pending.front(), "created right after a release"); Made m = pending.front().m; Drop(m); pending.pop_front(); }
    { std::lock_guard<std::mutex> h(lock); for (auto& m : handed) Drop(m); }
    const double secs = Ms(Now() - start) / 1000;
    printf("churn: %.0f s, %ld resources created (%.0f a second) and released, %ld read back and compared, %ld WRONG; video memory %.0f MB at the start, at most %.0f MB\n", secs, created.load(), created.load() / secs, g_checked.load(), g_bad.load(), video0, videoMax);
    make.Print("create call (buffer, or texture + view)");
    printf("%s\n", g_bad.load() ? "CHURN FAILED" : "CHURN PASS");
}

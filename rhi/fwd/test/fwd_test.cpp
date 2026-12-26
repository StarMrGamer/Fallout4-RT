// fwd_test.cpp: a blended quad drawn through the n11 layer with a pixel shader whose DXIL replacement traces a ray
// toward the sun (rhi\fwd\fwd_rt.hlsli), under a top-level acceleration structure with three occluders. Checks R8, L6;
// docs\port\rt_forward.md.
//
// The picture is 96 x 64. Rows 0-55: the quad with the "sun" shader (16 strips of two triangles, one draw each); rows
// 56-63: a quad with a second shader whose replacement has no bindings in register space 1. The scene space is the
// pixel grid (pixelToScene is the identity), the sun stands straight in front of the picture, and in front of the quad
// hang: an opaque occluder over columns 0-23, an alpha-tested one (mask 0x02) over 24-47, a glass one (mask 0x04,
// tint 0.5 / 1 / 0.25) over 48-71; columns 72-95 see the sun.
//
// Build:  powershell -File rhi\fwd\test\build.ps1 [-Run]      (output in .local\fwd_test\)
// Run:    .local\fwd_test\fwd_test.exe      N11_TEST_ADAPTER=<part of an adapter's name>; FWD_TEST_LOG=1 prints the layer's log
//         fwd_test.exe --bench            cost of a full-screen blended layer with the ray query at 2560 x 1440
//         fwd_test.exe --pso <list>       the game's rebuilt shaders against the layer's root signature (devtools\shaders\fwd.py pso)
#define _CRT_SECURE_NO_WARNINGS
#include "../../native/n11.cpp"
#include "../fwd_rt.h"
#include <cstdint>
#include <string>
#include <vector>
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "user32.lib")

using Microsoft::WRL::ComPtr;
typedef std::vector<unsigned char> Bytes;

static int g_failed = 0, g_checksDone = 0;
static std::vector<std::string> g_log; static std::mutex g_logLock; static bool g_echo = false;
static void LayerLog(const char* line) { std::lock_guard<std::mutex> hold(g_logLock); g_log.push_back(line); if (g_echo) printf("      n11: %s\n", line); }
static int LogCount(const char* part) { std::lock_guard<std::mutex> hold(g_logLock); int n = 0; for (auto& l : g_log) if (l.find(part) != std::string::npos) ++n; return n; }
static void LogClear() { std::lock_guard<std::mutex> hold(g_logLock); g_log.clear(); }
static void Check(bool ok, const char* fmt, ...)
{
    char b[1024]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
    ++g_checksDone; if (!ok) ++g_failed; printf("    %s  %s\n", ok ? "ok  " : "FAIL", b); fflush(stdout);
}
#define HR(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { printf("FATAL: %s -> 0x%08lx\n", #x, (unsigned long)hr_); exit(3); } } while (0)

static std::wstring g_dir;
static Bytes ReadFileBytes(const std::wstring& name)
{
    Bytes out; HANDLE h = CreateFileW((g_dir + name).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) { printf("FATAL: %ls not found (run build.ps1)\n", (g_dir + name).c_str()); exit(3); }
    LARGE_INTEGER size = {}; GetFileSizeEx(h, &size); out.resize((size_t)size.QuadPart); DWORD n = 0; if (!out.empty()) ReadFile(h, out.data(), (DWORD)out.size(), &n, nullptr); CloseHandle(h); out.resize(n); return out;
}
static long long FileSize(const std::wstring& path) { WIN32_FILE_ATTRIBUTE_DATA fa = {}; if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return -1; return ((long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow; }

// ---- the package writer (the format of native\n11_dxil.h) ----
struct PackIn { const Bytes* original; const Bytes* dxil; UINT stage; unsigned short flags; unsigned char extra; };
static std::wstring WritePackage(const wchar_t* name, std::vector<PackIn> in)
{
    using n11::ShaderTable;
    struct Row { ShaderTable::Entry e; const Bytes* dxil; }; std::vector<Row> rows;
    for (const PackIn& p : in) {
        Row r = {}; r.e.key = n11::HashBytes(p.original->data(), p.original->size()); r.e.originalSize = (UINT32)p.original->size(); memcpy(r.e.originalSum, p.original->data() + 4, 16);
        const n11::ShaderInfo info = n11::ParseShader(p.original->data(), p.original->size());   // space 0: what the original declares
        r.e.cbMask = info.cbMask; r.e.srvMask = info.srvMask; r.e.samplerMask = info.samplerMask; r.e.uavMask = info.uavMask; r.e.stage = (unsigned char)p.stage; r.e.family = 1; r.e.dxilSize = (UINT32)p.dxil->size(); r.dxil = p.dxil;
        r.e.flags = p.flags; r.e.extra = p.extra;
        rows.push_back(r);
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.e.key < b.e.key; });
    Bytes file(sizeof(ShaderTable::Header) + rows.size() * sizeof(ShaderTable::Entry), 0);
    for (Row& r : rows) { r.e.dxilOffset = (UINT32)file.size(); file.insert(file.end(), r.dxil->begin(), r.dxil->end()); file.resize((file.size() + 7) & ~(size_t)7, 0); }
    for (size_t i = 0; i < rows.size(); ++i) memcpy(file.data() + sizeof(ShaderTable::Header) + i * sizeof(ShaderTable::Entry), &rows[i].e, sizeof(ShaderTable::Entry));
    ShaderTable::Header h = {}; memcpy(h.magic, "N11SHD\0", 8); h.version = ShaderTable::kVersion; h.entries = (UINT32)rows.size(); h.shaderModel = 0x65; strncpy(h.build, "-Od", sizeof h.build - 1);
    h.contentHash = n11::HashWords(file.data() + sizeof h, file.size() - sizeof h); memcpy(file.data(), &h, sizeof h);
    std::wstring path = g_dir + L"run\\" + name; HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { printf("FATAL: cannot write %ls\n", path.c_str()); exit(3); }
    DWORD n = 0; WriteFile(f, file.data(), (DWORD)file.size(), &n, nullptr); CloseHandle(f); return path;
}

static ComPtr<IDXGIAdapter1> g_adapter; static char g_adapterName[128] = "?";
static void PickAdapter()
{
    char want[64] = ""; GetEnvironmentVariableA("N11_TEST_ADAPTER", want, sizeof want);
    ComPtr<IDXGIFactory1> f; HR(CreateDXGIFactory1(IID_PPV_ARGS(&f)));
    for (UINT i = 0; !g_adapter && f->EnumAdapters1(i, &g_adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 d = {}; g_adapter->GetDesc1(&d); WideCharToMultiByte(CP_ACP, 0, d.Description, -1, g_adapterName, sizeof g_adapterName, nullptr, nullptr);
        bool match = !want[0]; for (const char* s = g_adapterName; *s && !match; ++s) match = _strnicmp(s, want, strlen(want)) == 0; if (!match) g_adapter.Reset();
    }
    if (!g_adapter) { printf("N11_TEST_ADAPTER=%s: no such adapter\n", want); exit(2); }
}

// ---- the ray tracing scene, made with Direct3D 12 directly on the layer's device, as f4rhi.cpp makes its own ----
enum { kW = 96, kH = 64, kSunRows = 56, kStrips = 14, kBlocks = 8 };
struct RtScene {
    ComPtr<ID3D12Resource> blas, tlas, scratch, quad, instances, records, constants; unsigned char* constantsAt = nullptr; bool ok = false;
    D3D12_GPU_VIRTUAL_ADDRESS Block(UINT i) const { return constants->GetGPUVirtualAddress() + i * 256; }
    void Set(UINT i, unsigned flags) {
        fwd::Constants c = {}; const float identity[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }; memcpy(c.pixelToScene, identity, sizeof identity);
        c.toSun[2] = -1; c.flags = flags; c.depthMin = 0.01f; c.bias = 0.01f; c.rayLength = 100; c.floorEffect = 0.25f; c.floorLighting = 0; c.floorWater = 0;
        memcpy(constantsAt + i * 256, &c, sizeof c);
    }
};
static ComPtr<ID3D12Resource> Buffer12(ID3D12Device* d, UINT64 bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE)
{
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = heap; D3D12_RESOURCE_DESC rd = {}; rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; rd.Width = bytes; rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; rd.Flags = flags;
    ComPtr<ID3D12Resource> r; HR(d->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr, IID_PPV_ARGS(&r))); return r;
}
static bool BuildScene(RtScene& s)
{
    ID3D12Device* d = N11_Device12(); ComPtr<ID3D12Device5> d5; if (FAILED(d->QueryInterface(IID_PPV_ARGS(&d5)))) return false;
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 o = {}; if (FAILED(d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o, sizeof o)) || o.RaytracingTier < D3D12_RAYTRACING_TIER_1_1) return false;
    // a unit quad in the plane z = 0
    const float v[18] = { 0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0 };
    s.quad = Buffer12(d, sizeof v, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ); { void* p; HR(s.quad->Map(0, nullptr, &p)); memcpy(p, v, sizeof v); s.quad->Unmap(0, nullptr); }
    D3D12_RAYTRACING_GEOMETRY_DESC g = {}; g.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES; g.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
    g.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT; g.Triangles.VertexCount = 6; g.Triangles.VertexBuffer.StartAddress = s.quad->GetGPUVirtualAddress(); g.Triangles.VertexBuffer.StrideInBytes = 12;
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS bi = {}; bi.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL; bi.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; bi.NumDescs = 1; bi.pGeometryDescs = &g;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO bp = {}; d5->GetRaytracingAccelerationStructurePrebuildInfo(&bi, &bp);
    // instances: columns 0-23 opaque, 24-47 a cut-out, 48-71 glass; all 5 units in front of the quad (toward the sun)
    D3D12_RAYTRACING_INSTANCE_DESC inst[3] = {};
    for (int i = 0; i < 3; ++i) {
        inst[i].Transform[0][0] = 24; inst[i].Transform[0][3] = 24.0f * i; inst[i].Transform[1][1] = (float)kH; inst[i].Transform[2][2] = 1; inst[i].Transform[2][3] = -4.5f;
        inst[i].InstanceMask = i == 0 ? 0x01 : i == 1 ? 0x02 : 0x04; inst[i].Flags = i ? D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE : 0; inst[i].InstanceID = i;
    }
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS ti = {}; ti.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL; ti.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; ti.NumDescs = 3;
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tp = {}; d5->GetRaytracingAccelerationStructurePrebuildInfo(&ti, &tp);
    s.blas = Buffer12(d, bp.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    s.tlas = Buffer12(d, tp.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    s.scratch = Buffer12(d, bp.ScratchDataSizeInBytes > tp.ScratchDataSizeInBytes ? bp.ScratchDataSizeInBytes : tp.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    for (int i = 0; i < 3; ++i) inst[i].AccelerationStructure = s.blas->GetGPUVirtualAddress();
    s.instances = Buffer12(d, sizeof inst, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ); { void* p; HR(s.instances->Map(0, nullptr, &p)); memcpy(p, inst, sizeof inst); s.instances->Unmap(0, nullptr); }
    // the records of rt_common.hlsli (RtInstance), in instance order: flags 1 cut-out, 2 glass; glass: tint and opacity
    struct Record { UINT attrBase, tex; float alphaRef; UINT flags; float uvRect[4]; float albedo[3], pad0; float emissive[3], pad1; } rec[3] = {};
    for (int i = 0; i < 3; ++i) { rec[i].attrBase = rec[i].tex = ~0u; rec[i].albedo[0] = rec[i].albedo[1] = rec[i].albedo[2] = 1; }
    rec[1].flags = 1; rec[1].alphaRef = 0.5f; rec[2].flags = 2; rec[2].alphaRef = 1.0f; rec[2].albedo[0] = 0.5f; rec[2].albedo[1] = 1.0f; rec[2].albedo[2] = 0.25f;
    static_assert(sizeof(Record) == 64, "RtInstance");
    s.records = Buffer12(d, sizeof rec, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ); { void* p; HR(s.records->Map(0, nullptr, &p)); memcpy(p, rec, sizeof rec); s.records->Unmap(0, nullptr); }
    s.constants = Buffer12(d, 256 * kBlocks, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ); { void* p; HR(s.constants->Map(0, nullptr, &p)); s.constantsAt = (unsigned char*)p; memset(p, 0, 256 * kBlocks); }
    ComPtr<ID3D12CommandAllocator> alloc; ComPtr<ID3D12GraphicsCommandList4> list; ComPtr<ID3D12Fence> fence;
    HR(d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))); HR(d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list))); HR(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bd = {}; bd.Inputs = bi; bd.DestAccelerationStructureData = s.blas->GetGPUVirtualAddress(); bd.ScratchAccelerationStructureData = s.scratch->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&bd, 0, nullptr);
    D3D12_RESOURCE_BARRIER wait = {}; wait.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; wait.UAV.pResource = nullptr; list->ResourceBarrier(1, &wait);
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC td = {}; td.Inputs = ti; td.Inputs.InstanceDescs = s.instances->GetGPUVirtualAddress(); td.DestAccelerationStructureData = s.tlas->GetGPUVirtualAddress(); td.ScratchAccelerationStructureData = s.scratch->GetGPUVirtualAddress();
    list->BuildRaytracingAccelerationStructure(&td, 0, nullptr); HR(list->Close());
    ID3D12CommandList* run[1] = { list.Get() }; N11_Queue12()->ExecuteCommandLists(1, run); HR(N11_Queue12()->Signal(fence.Get(), 1));
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr); HR(fence->SetEventOnCompletion(1, ev)); WaitForSingleObject(ev, 20000); CloseHandle(ev);
    s.ok = fence->GetCompletedValue() >= 1; return s.ok;
}

// ---- the picture ----
static Bytes g_vs, g_sun, g_plain;   // the DXBC builds: what the "game" gives the layer
struct Result {
    std::vector<uint32_t> px; long created = 0, dxil = 0, partial = 0, fallbacks = 0, matched = 0, off = 0, refused = 0; bool deviceDxil = false, extras = false, scene = false, lost = false;
    unsigned long long workerPackets = 0;
};
// how: 0 ordinary draw calls, 1 draw packets (N11_GeoBegin ..), recorded on worker threads when F4RHI_GEO_WORKERS says so.
// flagsTop / flagsBottom: the constants the upper seven and the lower seven strips of the sun quad are drawn with (the
// change in between goes through N11_SetExtra); bind: 0 nothing is handed to the layer, 1 the constants only, 2 all three.
static Result RunScene(int how, int bind, unsigned flagsTop, unsigned flagsBottom)
{
    Result r; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; D3D_FEATURE_LEVEL got;
    HRESULT hr = N11_Create(g_adapter.Get(), 0, nullptr, nullptr, &dev, &got, &ctx); if (FAILED(hr) || !dev || !ctx) { printf("FATAL: N11_Create -> 0x%08lx\n", (unsigned long)hr); exit(3); }
    n11::DeviceCom* N = static_cast<n11::DeviceCom*>(dev); r.deviceDxil = N->core.dxil; r.extras = N11_Extras() != 0;
    {
        RtScene scene; if (bind) { r.scene = BuildScene(scene); if (!r.scene && bind == 2) bind = 0; }
        if (bind && scene.constants) { scene.Set(0, flagsTop); scene.Set(1, flagsBottom); }
        else if (bind) { scene.constants = Buffer12(N11_Device12(), 256 * kBlocks, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ); void* p; HR(scene.constants->Map(0, nullptr, &p)); scene.constantsAt = (unsigned char*)p; memset(p, 0, 256 * kBlocks); scene.Set(0, flagsTop); scene.Set(1, flagsBottom); }
        ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> sun, plain; ComPtr<ID3D11InputLayout> layout;
        HR(dev->CreateVertexShader(g_vs.data(), g_vs.size(), nullptr, &vs)); HR(dev->CreatePixelShader(g_sun.data(), g_sun.size(), nullptr, &sun)); HR(dev->CreatePixelShader(g_plain.data(), g_plain.size(), nullptr, &plain));
        const D3D11_INPUT_ELEMENT_DESC el[1] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
        HR(dev->CreateInputLayout(el, 1, g_vs.data(), g_vs.size(), &layout));
        D3D11_TEXTURE2D_DESC td = {}; td.Width = kW; td.Height = kH; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> target, staging; ComPtr<ID3D11RenderTargetView> rtv; HR(dev->CreateTexture2D(&td, nullptr, &target)); HR(dev->CreateRenderTargetView(target.Get(), nullptr, &rtv));
        td.BindFlags = 0; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; HR(dev->CreateTexture2D(&td, nullptr, &staging));
        // strips: kStrips of four rows each for the sun quad, then one of eight rows for the plain quad; depth 0.5
        float verts[(kStrips + 1) * 4 * 3]; unsigned short idx[(kStrips + 1) * 6];
        for (int s = 0; s <= kStrips; ++s) {
            const float y0 = 1.0f - 2.0f * (s * 4) / kH, y1 = 1.0f - 2.0f * (s == kStrips ? kH : (s + 1) * 4) / kH; const float p[4][2] = { { -1, y0 }, { 1, y0 }, { -1, y1 }, { 1, y1 } };
            for (int i = 0; i < 4; ++i) { verts[(s * 4 + i) * 3] = p[i][0]; verts[(s * 4 + i) * 3 + 1] = p[i][1]; verts[(s * 4 + i) * 3 + 2] = 0.5f; }
            const unsigned short q[6] = { 0, 1, 2, 2, 1, 3 }; for (int i = 0; i < 6; ++i) idx[s * 6 + i] = (unsigned short)(s * 4 + q[i]);
        }
        D3D11_BUFFER_DESC bd = {}; bd.ByteWidth = sizeof verts; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; D3D11_SUBRESOURCE_DATA vi = { verts, 0, 0 }; ComPtr<ID3D11Buffer> vb, ib, cb; HR(dev->CreateBuffer(&bd, &vi, &vb));
        bd.ByteWidth = sizeof idx; bd.BindFlags = D3D11_BIND_INDEX_BUFFER; D3D11_SUBRESOURCE_DATA ii = { idx, 0, 0 }; HR(dev->CreateBuffer(&bd, &ii, &ib));
        float rows[13][4] = {}; rows[0][3] = 1.0f; rows[12][0] = 0.8f; rows[12][1] = 0.6f; rows[12][2] = 0.4f; rows[12][3] = 1.0f;   // alpha 1; the sun colour
        bd.ByteWidth = sizeof rows; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bd.Usage = D3D11_USAGE_DYNAMIC; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE; D3D11_SUBRESOURCE_DATA ci = { rows, 0, 0 }; HR(dev->CreateBuffer(&bd, &ci, &cb));
        D3D11_BLEND_DESC bl = {}; bl.RenderTarget[0].BlendEnable = TRUE; bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA; bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO; bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD; bl.RenderTarget[0].RenderTargetWriteMask = 15;
        ComPtr<ID3D11BlendState> blend; HR(dev->CreateBlendState(&bl, &blend));
        D3D11_RASTERIZER_DESC rd = {}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE; ComPtr<ID3D11RasterizerState> rs; HR(dev->CreateRasterizerState(&rd, &rs));
        if (bind) { N11_SetExtra(fwd::SLOT_CONSTANTS, scene.Block(0)); if (bind == 2) { N11_SetExtra(fwd::SLOT_SCENE, scene.tlas->GetGPUVirtualAddress()); N11_SetExtra(fwd::SLOT_INSTANCES, scene.records->GetGPUVirtualAddress()); } }
        const float clear[4] = { 0, 0, 0, 1 }, factor[4] = { 1, 1, 1, 1 }; ctx->ClearRenderTargetView(rtv.Get(), clear); ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        D3D11_VIEWPORT vp = { 0, 0, (float)kW, (float)kH, 0, 1 }; ctx->RSSetViewports(1, &vp);
        UINT stride = 12, offset = 0; ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); ctx->RSSetState(rs.Get()); ctx->OMSetBlendState(blend.Get(), factor, 0xffffffff);
        ctx->VSSetShader(vs.Get(), nullptr, 0); ctx->PSSetShader(sun.Get(), nullptr, 0); ctx->PSSetConstantBuffers(2, 1, cb.GetAddressOf());
        for (int half = 0; half < 2; ++half) {
            if (half && bind) N11_SetExtra(fwd::SLOT_CONSTANTS, scene.Block(1));   // between two runs: draws from here on see the other constants
            const int first = half * (kStrips / 2), end = first + kStrips / 2;
            if (how == 0) {
                ctx->IASetInputLayout(layout.Get()); ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset); ctx->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R16_UINT, 0);
                for (int s = first; s < end; ++s) { D3D11_MAPPED_SUBRESOURCE m = {}; HR(ctx->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m)); memcpy(m.pData, rows, sizeof rows); ctx->Unmap(cb.Get(), 0); ctx->DrawIndexed(6, s * 6, 0); }
            } else {
                F4GeoRun run = { 1, 1u, ctx, factor }; if (!N11_GeoBegin(&run)) { printf("FATAL: N11_GeoBegin answered 0\n"); exit(3); }
                for (int s = first; s < end; ++s) {
                    F4GeoDraw p; memset(&p, 0, sizeof p); const unsigned count = 6, start = (unsigned)s * 6;
                    p.set = F4GEO_SET_IB | (s == first ? F4GEO_SET_LAYOUT : 0); p.inputLayout = layout.Get(); p.ib = ib.Get(); p.ibFormat = DXGI_FORMAT_R16_UINT;
                    p.vb0 = vb.Get(); p.vbStride0 = 12; p.psGeomData = rows; p.psGeomBytes = sizeof rows; p.drawCount = 1; p.indexCount = &count; p.startIndex = &start;
                    N11_GeoDraw(&p);
                }
                N11_GeoEnd();
            }
        }
        ctx->IASetInputLayout(layout.Get()); ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset); ctx->IASetIndexBuffer(ib.Get(), DXGI_FORMAT_R16_UINT, 0);
        ctx->PSSetShader(plain.Get(), nullptr, 0); ctx->DrawIndexed(6, kStrips * 6, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr); ctx->CopyResource(staging.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE m = {}; hr = ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m);
        r.px.assign(kW * kH, 0); if (SUCCEEDED(hr)) { for (UINT y = 0; y < kH; ++y) memcpy(&r.px[y * kW], (const unsigned char*)m.pData + (size_t)y * m.RowPitch, kW * 4); ctx->Unmap(staging.Get(), 0); }
        r.lost = FAILED(hr) || FAILED(N11_Device12()->GetDeviceRemovedReason());
        n11::Device& c = N->core; { std::lock_guard<std::mutex> hold(c.psoLock); r.created = c.psoCreated; r.dxil = c.dxilPipelines; r.partial = c.dxilPartial; r.fallbacks = c.dxilFallbacks; }
        r.matched = n11::g_shaders.matched.load(); r.off = n11::g_shaders.off.load(); r.refused = n11::g_shaders.refused.load();
        unsigned long long w[7] = {}; N11_GeoWorkerStats(w); r.workerPackets = w[0];
        N11_SetExtra(0, 0); N11_SetExtra(1, 0); N11_SetExtra(2, 0);
        ctx->ClearState(); ctx->Flush();
        // (the scene's buffers go with this block; the layer has waited for the GPU in the Map above)
    }
    ctx->Release(); dev->Release();
    return r;
}

// What a column of the sun quad shows, and of the plain quad, as RGB bytes.
struct Rgb { int r, g, b; };
static Rgb At(const Result& r, int x, int y) { uint32_t v = r.px[y * kW + x]; return { (int)(v & 255), (int)(v >> 8 & 255), (int)(v >> 16 & 255) }; }
static bool Near(Rgb a, Rgb b) { return abs(a.r - b.r) <= 1 && abs(a.g - b.g) <= 1 && abs(a.b - b.b) <= 1; }
static const Rgb kLit = { 204, 153, 102 }, kShadow = { 51, 38, 26 }, kGlass = { 128, 153, 45 }, kPlain = { 51, 77, 102 };
// Every pixel of rows y0..y1 in the four bands is the colour named (a band's two edge columns left out).
static int Wrong(const Result& r, int y0, int y1, const Rgb want[4])
{
    int wrong = 0; for (int y = y0; y < y1; ++y) for (int x = 0; x < kW; ++x) { const int band = x / 24, in = x % 24; if (in < 1 || in > 22) continue; if (!Near(At(r, x, y), want[band])) ++wrong; }
    return wrong;
}
static void Expect(const Result& r, const char* what, const Rgb top[4], const Rgb bottom[4])
{
    const Rgb plain[4] = { kPlain, kPlain, kPlain, kPlain };
    const int a = Wrong(r, 0, kSunRows / 2, top), b = Wrong(r, kSunRows / 2, kSunRows, bottom), c = Wrong(r, kSunRows, kH, plain);
    const Rgb s0 = At(r, 12, 10), s1 = At(r, 36, 10), s2 = At(r, 60, 10), s3 = At(r, 84, 10);
    Check(!r.lost && a == 0 && b == 0 && c == 0, "%s (wrong pixels: upper half %d, lower half %d, plain quad %d; row 10 reads %d,%d,%d | %d,%d,%d | %d,%d,%d | %d,%d,%d)%s", what, a, b, c,
          s0.r, s0.g, s0.b, s1.r, s1.g, s1.b, s2.r, s2.g, s2.b, s3.r, s3.g, s3.b, r.lost ? " DEVICE LOST" : "");
}
static void Section(const char* name) { printf("\n[%s]\n", name); LogClear(); }

// --pso <list>: the game's own pixel shaders as fwd.py rebuilt them (DXIL with the ray query), each made into a pipeline
// with the layer's root signature: with the space-1 parameters Direct3D 12 has to accept every one, without them refuse
// every one. The list is written by `fwd.py pso` (game data, under .local): a line per shader,
//   <name>|<pixel shader file>|<vertex shader file>|<semantic> <index> <float|uint|sint>;...|<target slot> <type>;...
// The vertex shader is the harness's feeder for that pixel shader (it passes its inputs through).
static std::vector<std::string> Split(const std::string& s, char c) { std::vector<std::string> out; size_t a = 0; for (;;) { size_t b = s.find(c, a); out.push_back(s.substr(a, b == std::string::npos ? b : b - a)); if (b == std::string::npos) break; a = b + 1; } return out; }
static Bytes ReadAny(const std::string& path) { Bytes out; FILE* f = fopen(path.c_str(), "rb"); if (!f) return out; fseek(f, 0, SEEK_END); out.resize((size_t)ftell(f)); fseek(f, 0, SEEK_SET); if (!out.empty() && fread(out.data(), 1, out.size(), f) != out.size()) out.clear(); fclose(f); return out; }
static int PsoList(const char* listPath)
{
    FILE* f = fopen(listPath, "r"); if (!f) { printf("FATAL: %s not found\n", listPath); return 3; }
    std::vector<std::string> lines; { char buf[8192]; while (fgets(buf, sizeof buf, f)) { std::string l = buf; while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back(); if (!l.empty()) lines.push_back(l); } fclose(f); }
    N11_SetShaderPackage(nullptr); ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; D3D_FEATURE_LEVEL got;
    HR(N11_Create(g_adapter.Get(), 0, nullptr, nullptr, &dev, &got, &ctx)); n11::DeviceCom* N = static_cast<n11::DeviceCom*>(dev); ID3D12Device* d = N->core.d12.Get();
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 o = {}; d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o, sizeof o);
    if (o.RaytracingTier < D3D12_RAYTRACING_TIER_1_1) { printf("this adapter has no inline ray tracing: nothing to check\n"); ctx->Release(); dev->Release(); return 0; }
    long made[2] = {}, refused[2] = {}, unread = 0; std::vector<std::string> bad;
    for (int with = 0; with < 2; ++with) {
        HR(N->core.MakeGraphicsRoot(with != 0));
        for (const std::string& line : lines) {
            const std::vector<std::string> part = Split(line, '|'); if (part.size() < 5) { ++unread; continue; }
            const Bytes ps = ReadAny(part[1]), vs = ReadAny(part[2]); if (ps.empty() || vs.empty()) { ++unread; continue; }
            std::vector<std::string> names; std::vector<D3D12_INPUT_ELEMENT_DESC> el; const std::vector<std::string> ia = Split(part[3], ';'); names.reserve(ia.size());
            for (const std::string& e : ia) { char sem[64] = ""; unsigned index = 0; char kind[16] = ""; if (sscanf(e.c_str(), "%63s %u %15s", sem, &index, kind) != 3) continue; names.push_back(sem);
                D3D12_INPUT_ELEMENT_DESC x = {}; x.SemanticIndex = index; x.Format = !strcmp(kind, "uint") ? DXGI_FORMAT_R32G32B32A32_UINT : !strcmp(kind, "sint") ? DXGI_FORMAT_R32G32B32A32_SINT : DXGI_FORMAT_R32G32B32A32_FLOAT; x.AlignedByteOffset = (UINT)el.size() * 16; el.push_back(x); }
            for (size_t i = 0; i < el.size(); ++i) el[i].SemanticName = names[i].c_str();
            D3D12_GRAPHICS_PIPELINE_STATE_DESC p = {}; p.pRootSignature = N->core.rootGraphics.Get(); p.VS = { vs.data(), vs.size() }; p.PS = { ps.data(), ps.size() };
            p.InputLayout.pInputElementDescs = el.data(); p.InputLayout.NumElements = (UINT)el.size(); p.SampleMask = ~0u; p.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; p.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
            p.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; p.SampleDesc.Count = 1;
            for (int i = 0; i < 8; ++i) p.BlendState.RenderTarget[i].RenderTargetWriteMask = 15;
            for (const std::string& t : Split(part[4], ';')) { unsigned slot = 0; char kind[16] = ""; if (sscanf(t.c_str(), "%u %15s", &slot, kind) != 2 || slot > 7) continue; p.RTVFormats[slot] = !strcmp(kind, "uint") ? DXGI_FORMAT_R32G32B32A32_UINT : !strcmp(kind, "sint") ? DXGI_FORMAT_R32G32B32A32_SINT : DXGI_FORMAT_R32G32B32A32_FLOAT; if (slot + 1 > p.NumRenderTargets) p.NumRenderTargets = slot + 1; }
            ComPtr<ID3D12PipelineState> pso; const HRESULT hr = d->CreateGraphicsPipelineState(&p, IID_PPV_ARGS(&pso));
            if (SUCCEEDED(hr)) ++made[with]; else { ++refused[with]; if (with && bad.size() < 12) { char b[160]; snprintf(b, sizeof b, "%s -> 0x%08lx", part[0].c_str(), (unsigned long)hr); bad.push_back(b); } }
        }
    }
    printf("%zu shaders in the list (%ld lines or files unreadable)\n", lines.size(), unread);
    printf("root signature without the space-1 parameters: %ld pipelines made, %ld refused\n", made[0], refused[0]);
    printf("root signature with them:                      %ld pipelines made, %ld refused\n", made[1], refused[1]);
    for (auto& b : bad) printf("    refused: %s\n", b.c_str());
    const bool ok = !lines.empty() && !unread && made[0] == 0 && refused[1] == 0 && made[1] == (long)lines.size();
    printf("%s (%s)\n", ok ? "PASSED: every ray-query build makes a pipeline with the layer's extended root signature, none without" : "FAILED", g_adapterName);
    ctx->Release(); dev->Release(); return ok ? 0 : 1;
}

// --bench: what one full-screen layer of blended pixels costs with the ray query, at 2560 x 1440. The same quad is drawn
// `layers` times a frame with the plain DXIL build of the test's pixel shader and with the ray-query build, under a
// scene of `instances` copies of an 8,192-triangle bumpy sheet scattered between the picture and the sun (all opaque).
// Times are wall-clock per frame with the GPU waited for (the frame ends in a 1 x 1 read-back), so they hold the draw
// itself too; the difference between the two builds is the rays.
static int Bench(const std::wstring& plainPack, const std::wstring& fwdPack)
{
    enum { BW = 2560, BH = 1440, kLayers = 8, kFrames = 40 };
    printf("\n[bench: %d x %d, %d blended layers a frame, %d frames each]\n", (int)BW, (int)BH, (int)kLayers, (int)kFrames);
    for (int instances : { 3, 2000, 20000 }) for (int pass = 0; pass < 3; ++pass) {
        // pass 0: plain build; 1: ray-query build, tracing off (flags 0); 2: tracing
        SetEnvironmentVariableA("F4RHI_DXIL_RT", pass ? "1" : nullptr); N11_SetShaderPackage(pass ? fwdPack.c_str() : plainPack.c_str());
        ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; D3D_FEATURE_LEVEL got; HR(N11_Create(g_adapter.Get(), 0, nullptr, nullptr, &dev, &got, &ctx));
        if (pass && !N11_Extras()) { printf("    no inline ray tracing on this adapter\n"); ctx->Release(); dev->Release(); return 0; }
        double ms = 0, lit = 0;
        {
            ID3D12Device* d = N11_Device12(); ComPtr<ID3D12Device5> d5; HR(d->QueryInterface(IID_PPV_ARGS(&d5)));
            // the sheet: 64 x 64 cells over the unit square, heights from a hash
            std::vector<float> v; v.reserve(64 * 64 * 18); auto hgt = [](int x, int y) { unsigned h = (unsigned)x * 73856093u ^ (unsigned)y * 19349663u; h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15; return (h & 1023) / 1023.0f * 0.08f; };
            for (int y = 0; y < 64; ++y) for (int x = 0; x < 64; ++x) { const int q[6][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 0 }, { 1, 1 }, { 0, 1 } }; for (auto& c : q) { v.push_back((x + c[0]) / 64.0f); v.push_back((y + c[1]) / 64.0f); v.push_back(hgt(x + c[0], y + c[1])); } }
            ComPtr<ID3D12Resource> vb = Buffer12(d, v.size() * 4, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ); { void* p; HR(vb->Map(0, nullptr, &p)); memcpy(p, v.data(), v.size() * 4); vb->Unmap(0, nullptr); }
            D3D12_RAYTRACING_GEOMETRY_DESC g = {}; g.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES; g.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE; g.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT; g.Triangles.VertexCount = (UINT)v.size() / 3; g.Triangles.VertexBuffer.StartAddress = vb->GetGPUVirtualAddress(); g.Triangles.VertexBuffer.StrideInBytes = 12;
            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS bi = {}; bi.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL; bi.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; bi.NumDescs = 1; bi.pGeometryDescs = &g; bi.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO bp = {}; d5->GetRaytracingAccelerationStructurePrebuildInfo(&bi, &bp);
            // instances: sheets of 40 to 200 pixels, turned and tilted, anywhere over the picture, 20 to 3000 units toward the sun
            std::vector<D3D12_RAYTRACING_INSTANCE_DESC> inst((size_t)instances); unsigned seed = 12345; auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / 16777216.0f; };
            for (auto& i : inst) { i = {}; const float size = 40 + 160 * rnd(), a = rnd() * 6.2831853f, tilt = (rnd() - 0.5f) * 1.2f, cx = rnd() * BW, cy = rnd() * BH, cz = -(20 + 2980 * rnd());
                const float ca = cosf(a) * size, sa = sinf(a) * size; i.Transform[0][0] = ca; i.Transform[0][1] = -sa; i.Transform[0][3] = cx; i.Transform[1][0] = sa; i.Transform[1][1] = ca; i.Transform[1][3] = cy;
                i.Transform[2][0] = tilt * size; i.Transform[2][2] = size; i.Transform[2][3] = cz; i.InstanceMask = 1; }
            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS ti = {}; ti.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL; ti.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY; ti.NumDescs = (UINT)inst.size(); ti.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tp = {}; d5->GetRaytracingAccelerationStructurePrebuildInfo(&ti, &tp);
            ComPtr<ID3D12Resource> blas = Buffer12(d, bp.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            ComPtr<ID3D12Resource> tlas = Buffer12(d, tp.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            ComPtr<ID3D12Resource> scratch = Buffer12(d, bp.ScratchDataSizeInBytes > tp.ScratchDataSizeInBytes ? bp.ScratchDataSizeInBytes : tp.ScratchDataSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            for (auto& i : inst) i.AccelerationStructure = blas->GetGPUVirtualAddress();
            ComPtr<ID3D12Resource> ib = Buffer12(d, inst.size() * sizeof inst[0], D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ); { void* p; HR(ib->Map(0, nullptr, &p)); memcpy(p, inst.data(), inst.size() * sizeof inst[0]); ib->Unmap(0, nullptr); }
            ComPtr<ID3D12CommandAllocator> alloc; ComPtr<ID3D12GraphicsCommandList4> list; ComPtr<ID3D12Fence> fence;
            HR(d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))); HR(d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list))); HR(d->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bd = {}; bd.Inputs = bi; bd.DestAccelerationStructureData = blas->GetGPUVirtualAddress(); bd.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress(); list->BuildRaytracingAccelerationStructure(&bd, 0, nullptr);
            D3D12_RESOURCE_BARRIER wait = {}; wait.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; list->ResourceBarrier(1, &wait);
            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC td = {}; td.Inputs = ti; td.Inputs.InstanceDescs = ib->GetGPUVirtualAddress(); td.DestAccelerationStructureData = tlas->GetGPUVirtualAddress(); td.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress(); list->BuildRaytracingAccelerationStructure(&td, 0, nullptr); HR(list->Close());
            ID3D12CommandList* run[1] = { list.Get() }; N11_Queue12()->ExecuteCommandLists(1, run); HR(N11_Queue12()->Signal(fence.Get(), 1)); { HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr); HR(fence->SetEventOnCompletion(1, ev)); WaitForSingleObject(ev, 60000); CloseHandle(ev); }
            ComPtr<ID3D12Resource> consts = Buffer12(d, 256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
            { fwd::Constants c = {}; c.pixelToScene[0] = c.pixelToScene[5] = c.pixelToScene[10] = c.pixelToScene[15] = 1; const float s[3] = { 0.30f, 0.20f, -0.93f }, n = sqrtf(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]); for (int i = 0; i < 3; ++i) c.toSun[i] = s[i] / n;
              c.flags = pass == 2 ? fwd::FLAG_ON : 0; c.depthMin = 0.01f; c.bias = 0.01f; c.rayLength = 10000; c.floorEffect = 0; void* p; HR(consts->Map(0, nullptr, &p)); memset(p, 0, 256); memcpy(p, &c, sizeof c); consts->Unmap(0, nullptr); }
            if (pass) { N11_SetExtra(fwd::SLOT_SCENE, tlas->GetGPUVirtualAddress()); N11_SetExtra(fwd::SLOT_CONSTANTS, consts->GetGPUVirtualAddress()); }
            // the Direct3D 11 side
            ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> sun; ComPtr<ID3D11InputLayout> layout; HR(dev->CreateVertexShader(g_vs.data(), g_vs.size(), nullptr, &vs)); HR(dev->CreatePixelShader(g_sun.data(), g_sun.size(), nullptr, &sun));
            const D3D11_INPUT_ELEMENT_DESC el[1] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 } }; HR(dev->CreateInputLayout(el, 1, g_vs.data(), g_vs.size(), &layout));
            D3D11_TEXTURE2D_DESC td2 = {}; td2.Width = BW; td2.Height = BH; td2.MipLevels = 1; td2.ArraySize = 1; td2.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td2.SampleDesc.Count = 1; td2.BindFlags = D3D11_BIND_RENDER_TARGET;
            ComPtr<ID3D11Texture2D> target, staging, whole; ComPtr<ID3D11RenderTargetView> rtv; HR(dev->CreateTexture2D(&td2, nullptr, &target)); HR(dev->CreateRenderTargetView(target.Get(), nullptr, &rtv));
            td2.BindFlags = 0; td2.Usage = D3D11_USAGE_STAGING; td2.CPUAccessFlags = D3D11_CPU_ACCESS_READ; HR(dev->CreateTexture2D(&td2, nullptr, &whole)); td2.Width = td2.Height = 1; HR(dev->CreateTexture2D(&td2, nullptr, &staging));
            const float verts[18] = { -1, 1, 0.5f, 1, 1, 0.5f, -1, -1, 0.5f, -1, -1, 0.5f, 1, 1, 0.5f, 1, -1, 0.5f };
            D3D11_BUFFER_DESC bdesc = {}; bdesc.ByteWidth = sizeof verts; bdesc.BindFlags = D3D11_BIND_VERTEX_BUFFER; D3D11_SUBRESOURCE_DATA vi = { verts, 0, 0 }; ComPtr<ID3D11Buffer> vb11, cb; HR(dev->CreateBuffer(&bdesc, &vi, &vb11));
            float rows[13][4] = {}; rows[0][3] = 0.5f; rows[12][0] = 0.8f; rows[12][1] = 0.6f; rows[12][2] = 0.4f; bdesc.ByteWidth = sizeof rows; bdesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER; D3D11_SUBRESOURCE_DATA ci = { rows, 0, 0 }; HR(dev->CreateBuffer(&bdesc, &ci, &cb));
            D3D11_BLEND_DESC bl = {}; bl.RenderTarget[0].BlendEnable = TRUE; bl.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA; bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD; bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO; bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD; bl.RenderTarget[0].RenderTargetWriteMask = 15;
            ComPtr<ID3D11BlendState> blend; HR(dev->CreateBlendState(&bl, &blend)); D3D11_RASTERIZER_DESC rd = {}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE; ComPtr<ID3D11RasterizerState> rs; HR(dev->CreateRasterizerState(&rd, &rs));
            const float clear[4] = { 0, 0, 0, 1 }, factor[4] = { 1, 1, 1, 1 }; D3D11_VIEWPORT vp = { 0, 0, (float)BW, (float)BH, 0, 1 }; UINT stride = 12, offset = 0; D3D11_BOX one = { 0, 0, 0, 1, 1, 1 };
            LARGE_INTEGER t0 = {}, t1, fq; QueryPerformanceFrequency(&fq);
            for (int frame = -5; frame < kFrames; ++frame) {   // (five frames first, not timed: pipelines, first use)
                if (frame == 0) QueryPerformanceCounter(&t0);
                ctx->ClearRenderTargetView(rtv.Get(), clear); ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr); ctx->RSSetViewports(1, &vp); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); ctx->RSSetState(rs.Get()); ctx->OMSetBlendState(blend.Get(), factor, 0xffffffff);
                ctx->IASetInputLayout(layout.Get()); ctx->IASetVertexBuffers(0, 1, vb11.GetAddressOf(), &stride, &offset); ctx->VSSetShader(vs.Get(), nullptr, 0); ctx->PSSetShader(sun.Get(), nullptr, 0); ctx->PSSetConstantBuffers(2, 1, cb.GetAddressOf());
                for (int l = 0; l < kLayers; ++l) ctx->Draw(6, 0);
                ctx->OMSetRenderTargets(0, nullptr, nullptr); ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, target.Get(), 0, &one);
                D3D11_MAPPED_SUBRESOURCE m = {}; HR(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)); ctx->Unmap(staging.Get(), 0);
            }
            QueryPerformanceCounter(&t1); ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / fq.QuadPart / kFrames;
            // how much of the picture is lit: one layer over black without blending, read whole
            ctx->ClearRenderTargetView(rtv.Get(), clear); ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr); ctx->OMSetBlendState(nullptr, factor, 0xffffffff); ctx->Draw(6, 0); ctx->OMSetRenderTargets(0, nullptr, nullptr); ctx->CopyResource(whole.Get(), target.Get());
            { D3D11_MAPPED_SUBRESOURCE m = {}; HR(ctx->Map(whole.Get(), 0, D3D11_MAP_READ, 0, &m)); long n = 0; for (UINT y = 0; y < BH; y += 4) { const uint32_t* row = (const uint32_t*)((const unsigned char*)m.pData + (size_t)y * m.RowPitch); for (UINT x = 0; x < BW; x += 4) if (row[x] & 0xff) ++n; } ctx->Unmap(whole.Get(), 0); lit = n / double((BW / 4) * (BH / 4)); }
            N11_SetExtra(0, 0); N11_SetExtra(1, 0); N11_SetExtra(2, 0); ctx->ClearState(); ctx->Flush();
        }
        ctx->Release(); dev->Release();
        static double base = 0, off = 0; if (pass == 0) base = ms; if (pass == 1) off = ms;
        static const char* names[3] = { "plain DXIL build", "ray-query build, tracing off", "ray-query build, tracing" };
        printf("    %5d instances (%6.2f M triangles instanced)  %-30s %7.3f ms a frame, %6.3f ms a layer", instances, instances * 8192 / 1e6, names[pass], ms, ms / kLayers);
        if (pass == 1) printf("  (%+.3f ms a layer against the plain build)", (ms - base) / kLayers);
        if (pass == 2) printf("  (%+.3f ms a layer against the plain build, %+.3f against tracing off; %.0f%% of the pixels lit)", (ms - base) / kLayers, (ms - off) / kLayers, lit * 100);
        printf("\n"); fflush(stdout);
    }
    SetEnvironmentVariableA("F4RHI_DXIL_RT", nullptr); N11_SetShaderPackage(nullptr); return 0;
}

int main(int argc, char** argv)
{
    { wchar_t exe[MAX_PATH]; DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH); while (n && exe[n - 1] != L'\\') --n; exe[n] = 0; g_dir = exe; }
    CreateDirectoryW((g_dir + L"run").c_str(), nullptr);
    N11_SetLog(LayerLog); { char e[8]; g_echo = GetEnvironmentVariableA("FWD_TEST_LOG", e, sizeof e) && e[0] == '1'; }
    PickAdapter(); printf("adapter: %s\n", g_adapterName);
    if (argc > 2 && strcmp(argv[1], "--pso") == 0) return PsoList(argv[2]);
    for (const char* v : { "F4RHI_DXIL", "F4RHI_DXIL_PACKAGE", "F4RHI_DXIL_FAMILY", "F4RHI_DXIL_RANGE", "F4RHI_DXIL_PSO", "F4RHI_DXIL_LOG", "F4RHI_DXIL_RT", "N11_PIPELINE_CACHE", "N11_PREBUILD", "F4RHI_GEO_WORKERS", "F4RHI_GEO_SPLIT", "F4RHI_GEO_MINRUN", "F4RHI_GEO_CHUNK" }) SetEnvironmentVariableA(v, nullptr);
    g_vs = ReadFileBytes(L"VSMain.dxbc"); g_sun = ReadFileBytes(L"PSSun.dxbc"); g_plain = ReadFileBytes(L"PSPlain.dxbc");
    const Bytes vsD = ReadFileBytes(L"VSMain.dxil"), sunD = ReadFileBytes(L"PSSun.dxil"), sunFwd = ReadFileBytes(L"PSSun_fwd.dxil"), sunOff = ReadFileBytes(L"PSSun_off.dxil"), plainD = ReadFileBytes(L"PSPlain.dxil");
    using n11::ShaderTable; const UINT VS = n11::kVS, PS = n11::kPS;
    const std::wstring plainPack = WritePackage(L"plain.bin", { { &g_vs, &vsD, VS, 0, 0 }, { &g_sun, &sunD, PS, 0, 0 }, { &g_plain, &plainD, PS, 0, 0 } });
    const std::wstring offPack = WritePackage(L"off.bin", { { &g_vs, &vsD, VS, 0, 0 }, { &g_sun, &sunOff, PS, 0, 0 }, { &g_plain, &plainD, PS, 0, 0 } });
    const std::wstring fwdPack = WritePackage(L"fwd.bin", { { &g_vs, &vsD, VS, 0, 0 }, { &g_sun, &sunFwd, PS, ShaderTable::kFlagExtra, 7 }, { &g_plain, &plainD, PS, 0, 0 } });
    const std::wstring unmarked = WritePackage(L"unmarked.bin", { { &g_vs, &vsD, VS, 0, 0 }, { &g_sun, &sunFwd, PS, 0, 0 }, { &g_plain, &plainD, PS, 0, 0 } });
    const std::wstring future = WritePackage(L"future.bin", { { &g_vs, &vsD, VS, 0, 0 }, { &g_sun, &sunFwd, PS, 2, 0 }, { &g_plain, &plainD, PS, 0, 0 } });
    const std::wstring badExtra = WritePackage(L"badextra.bin", { { &g_vs, &vsD, VS, 0, 0 }, { &g_sun, &sunFwd, PS, ShaderTable::kFlagExtra, 8 }, { &g_plain, &plainD, PS, 0, 0 } });
    if (argc > 1 && strcmp(argv[1], "--bench") == 0) return Bench(plainPack, fwdPack);
    const Rgb lit[4] = { kLit, kLit, kLit, kLit }, opaque[4] = { kShadow, kLit, kLit, kLit }, solid[4] = { kShadow, kShadow, kLit, kLit }, glass[4] = { kShadow, kLit, kGlass, kLit }, all[4] = { kShadow, kShadow, kGlass, kLit };
    const unsigned ON = fwd::FLAG_ON, G = fwd::FLAG_GLASS, C = fwd::FLAG_CUTOUT_SOLID;

    Section("1. no package: the game's DXBC shaders (the reference)");
    N11_SetShaderPackage(nullptr); const Result A = RunScene(0, 0, 0, 0);
    Check(!A.deviceDxil && !A.extras && A.dxil == 0, "no replacement, no space-1 parameters"); Expect(A, "the quad is lit everywhere", lit, lit);
    { const Result p = RunScene(1, 0, 0, 0); Check(p.px == A.px, "draw packets give the same picture"); }

    Section("2. plain DXIL rebuilds, and the edited shader built with F4FWD_OFF");
    N11_SetShaderPackage(plainPack.c_str()); { const Result r = RunScene(0, 0, 0, 0); Check(r.deviceDxil && !r.extras && r.dxil == 2 && r.px == A.px, "plain package: 2 pipelines on DXIL, the reference picture, the root signature unchanged"); }
    N11_SetShaderPackage(offPack.c_str()); { const Result r = RunScene(0, 0, 0, 0); Check(r.dxil == 2 && r.px == A.px, "F4FWD_OFF build: the reference picture (it declares nothing in space 1)"); }

    Section("3. the ray-query shader in the package, F4RHI_DXIL_RT not set (the default)");
    N11_SetShaderPackage(fwdPack.c_str());
    { const Result r = RunScene(0, 2, ON | G | C, ON | G | C);
      Check(r.deviceDxil && !r.extras && r.off == 1 && r.matched == 2, "the marked entry is switched off (2 of 3 shaders have a replacement); the root signature has no space-1 parameters");
      Check(r.dxil == 1 && r.partial == 1 && r.fallbacks == 0, "the sun pipeline stays on the game's bytecode, the plain one is on DXIL"); Check(r.px == A.px, "the reference picture, although a scene and constants were handed over");
      Check(LogCount("not used without F4RHI_DXIL_RT=1") == 1, "the log says so"); }

    Section("4. guards");
    SetEnvironmentVariableA("F4RHI_DXIL_RT", "1");
    N11_SetShaderPackage(unmarked.c_str()); { const Result r = RunScene(0, 0, 0, 0); Check(!r.extras && r.fallbacks == 1 && r.px == A.px && !r.lost, "a ray-query shader whose entry is not marked: Direct3D 12 refuses the pipeline (no such register in the root signature), the layer falls back, the reference picture"); }
    N11_SetShaderPackage(future.c_str()); { const Result r = RunScene(0, 0, 0, 0); Check(!r.extras && r.refused == 1 && r.px == A.px, "an entry with a flag this build does not know is refused"); }
    N11_SetShaderPackage(badExtra.c_str()); { const Result r = RunScene(0, 0, 0, 0); Check(!r.deviceDxil && r.px == A.px && LogCount("space-1 bindings are not ones this build has") == 1, "an entry naming a space-1 binding the layer has no parameter for: the package is not used"); }
    N11_SetShaderPackage(plainPack.c_str()); { const Result r = RunScene(0, 0, 0, 0); Check(r.deviceDxil && !r.extras && r.dxil == 2 && r.px == A.px, "F4RHI_DXIL_RT=1 with a package that has no such shader: nothing changes"); }

    Section("5. F4RHI_DXIL_RT=1");
    N11_SetShaderPackage(fwdPack.c_str());
    Result first = RunScene(0, 0, 0, 0);
    if (!first.extras) {
        Check(LogCount("no inline ray tracing") >= 1 && first.px == A.px && first.off == 1, "this adapter has no inline ray tracing: the layer says so, keeps the sun pipeline on the game's bytecode, the reference picture");
        printf("    (the traced checks are skipped on this adapter)\n");
    } else {
        Check(first.dxil == 2 && first.partial == 0 && first.fallbacks == 0 && first.matched == 3, "the device has the space-1 parameters; both pipelines on DXIL");
        Expect(first, "nothing handed to the layer: lit everywhere (constants read as zeros, no ray is traced)", lit, lit);
        for (int mode = 0; mode < 3; ++mode) {
            static const char* names[3] = { "draw calls", "draw packets", "draw packets on 2 worker threads" };
            if (mode == 2) { SetEnvironmentVariableA("F4RHI_GEO_WORKERS", "2"); SetEnvironmentVariableA("F4RHI_GEO_SPLIT", "0"); SetEnvironmentVariableA("F4RHI_GEO_MINRUN", "0"); SetEnvironmentVariableA("F4RHI_GEO_CHUNK", "2"); }
            printf("  -- %s\n", names[mode]); const int how = mode ? 1 : 0; char what[160];
            { const Result r = RunScene(how, 1, ON | G | C, ON); Expect(r, "constants say trace, but no scene is bound: the layer gives the shaders zeros instead, lit everywhere", lit, lit); }
            { const Result r = RunScene(how, 2, 0, 0); Expect(r, "scene bound, flags 0: lit everywhere", lit, lit); }
            { const Result r = RunScene(how, 2, ON, ON); Expect(r, "tracing: shadowed behind the opaque occluder (a quarter of the sun term stays: the effect floor), lit elsewhere; the plain quad untouched", opaque, opaque);
              if (mode == 2) Check(r.workerPackets > 0, "packets went to worker threads (%llu)", r.workerPackets); else Check(r.workerPackets == 0, "no packet went to a worker thread"); }
            { const Result r = RunScene(how, 2, ON | C, ON | G); snprintf(what, sizeof what, "upper half with cut-outs as solid cards, lower half with glass tinting: the change between two runs arrives"); Expect(r, what, solid, glass); }
            { const Result r = RunScene(how, 2, ON | G | C, 0); Expect(r, "upper half everything, lower half switched off", all, lit); }
        }
        for (const char* v : { "F4RHI_GEO_WORKERS", "F4RHI_GEO_SPLIT", "F4RHI_GEO_MINRUN", "F4RHI_GEO_CHUNK" }) SetEnvironmentVariableA(v, nullptr);

        Section("6. the pipeline cache with the space-1 parameters");
        const std::wstring cache = g_dir + L"run\\pipelines.bin"; for (const wchar_t* e : { L"", L".dxil", L".dxil.rt" }) DeleteFileW((cache + e).c_str());
        N11_SetPipelineCache(cache.c_str()); SetEnvironmentVariableA("N11_PREBUILD", "0");
        { const Result r = RunScene(0, 2, ON, ON); Expect(r, "first run with a cache file", opaque, opaque); }
        Check(FileSize(cache + L".dxil.rt") > 0 && FileSize(cache + L".dxil") < 0 && FileSize(cache) < 0, "the records went to a file of their own (.dxil.rt): %lld bytes", FileSize(cache + L".dxil.rt"));
        { const Result r = RunScene(0, 2, ON | G | C, ON | G | C); Expect(r, "second run, pipelines from the file", all, all); Check(LogCount("started again") == 0, "the file was accepted"); }
        SetEnvironmentVariableA("F4RHI_DXIL_RT", nullptr); N11_SetShaderPackage(fwdPack.c_str());   // (the switch is read when the package is)
        { const Result r = RunScene(0, 2, ON, ON); Check(r.px == A.px && !r.extras, "F4RHI_DXIL_RT unset again: the reference picture"); Check(FileSize(cache + L".dxil") > 0, "and the other root signature's pipelines in the .dxil file"); }
        N11_SetPipelineCache(nullptr);
    }
    printf("\n%d checks, %d failed (%s)\n", g_checksDone, g_failed, g_adapterName);
    return g_failed ? 1 : 0;
}

// dxil_test.cpp: draws through the n11 layer (rhi\native itself since the integration branch; docs\port\shaders_dxc_stage1.md) with the
// game-style DXBC shaders and with a shader package that replaces them by DXIL, and compares what comes out.
//
// The shaders are this test's own (shaders\test.hlsl), built by build.ps1 with fxc and dxc from the same source. The test
// hands the layer the DXBC builds, as the game does, and writes package files itself.
//
// Build:  powershell -File rhi\dxil_test\build.ps1        (output in .local\dxil_test\)
// Run:    .local\dxil_test\dxil_test.exe                  (the files build.ps1 made are read from beside the exe)
//   N11_TEST_ADAPTER=<part of an adapter's name> picks the adapter (default: the system's first).
//   DXIL_TEST_LOG=1 prints the layer's log lines. --bench times reading a package of the real size (no device).
//   --package <file> <folder of original .dxbc blobs>: checks a real package against the layer's own parser (no device).
#include "../native/n11.cpp"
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

static int g_failed = 0, g_checks = 0;
static std::vector<std::string> g_log; static std::mutex g_logLock; static bool g_echo = false;
static void LayerLog(const char* line) { std::lock_guard<std::mutex> hold(g_logLock); g_log.push_back(line); if (g_echo) printf("      n11: %s\n", line); }
static int LogCount(const char* part) { std::lock_guard<std::mutex> hold(g_logLock); int n = 0; for (auto& l : g_log) if (l.find(part) != std::string::npos) ++n; return n; }
static void LogClear() { std::lock_guard<std::mutex> hold(g_logLock); g_log.clear(); }
static void Check(bool ok, const char* fmt, ...)
{
    char b[1024]; va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
    ++g_checks; if (!ok) ++g_failed; printf("    %s  %s\n", ok ? "ok  " : "FAIL", b); fflush(stdout);
}
#define HR(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { printf("FATAL: %s -> 0x%08lx\n", #x, (unsigned long)hr_); exit(3); } } while (0)

static std::wstring g_dir;   // where the exe and the compiled shaders are
static Bytes ReadFileBytes(const std::wstring& name, bool must = true)
{
    Bytes out; HANDLE h = CreateFileW((g_dir + name).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) { if (must) { printf("FATAL: %ls not found (run build.ps1)\n", (g_dir + name).c_str()); exit(3); } return out; }
    LARGE_INTEGER size = {}; GetFileSizeEx(h, &size); out.resize((size_t)size.QuadPart); DWORD n = 0; if (!out.empty()) ReadFile(h, out.data(), (DWORD)out.size(), &n, nullptr); CloseHandle(h); out.resize(n); return out;
}
static long long FileSize(const std::wstring& path) { WIN32_FILE_ATTRIBUTE_DATA fa = {}; if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return -1; return ((long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow; }

// ---- the package writer (the format of native\n11_dxil.h) ----
struct PackIn { const Bytes* original; const Bytes* dxil; UINT stage; UINT family; int spoil; };   // spoil: 1 one more resource register than the original has, 2 a wrong checksum, 3 another stage
static std::wstring WritePackage(const wchar_t* name, std::vector<PackIn> in, const char* build)
{
    using n11::ShaderTable;
    struct Row { ShaderTable::Entry e; const Bytes* dxil; }; std::vector<Row> rows;
    for (const PackIn& p : in) {
        Row r = {}; r.e.key = n11::HashBytes(p.original->data(), p.original->size()); r.e.originalSize = (UINT32)p.original->size(); memcpy(r.e.originalSum, p.original->data() + 4, 16);
        const n11::ShaderInfo info = n11::ParseShader(p.original->data(), p.original->size());   // (the test's DXIL comes from the same source: it declares what the original declares, or less)
        r.e.cbMask = info.cbMask; r.e.srvMask = info.srvMask; r.e.samplerMask = info.samplerMask; r.e.uavMask = info.uavMask; r.e.stage = (unsigned char)p.stage; r.e.family = p.family; r.e.dxilSize = (UINT32)p.dxil->size(); r.dxil = p.dxil;
        if (p.spoil == 1) r.e.srvMask |= 1ull << 40; if (p.spoil == 2) r.e.originalSum[3] ^= 0x55; if (p.spoil == 3) r.e.stage = (unsigned char)((p.stage + 1) % 5);
        rows.push_back(r);
    }
    std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.e.key < b.e.key; });
    Bytes file(sizeof(ShaderTable::Header) + rows.size() * sizeof(ShaderTable::Entry), 0);
    for (Row& r : rows) { r.e.dxilOffset = (UINT32)file.size(); file.insert(file.end(), r.dxil->begin(), r.dxil->end()); file.resize((file.size() + 7) & ~(size_t)7, 0); }
    for (size_t i = 0; i < rows.size(); ++i) memcpy(file.data() + sizeof(ShaderTable::Header) + i * sizeof(ShaderTable::Entry), &rows[i].e, sizeof(ShaderTable::Entry));
    ShaderTable::Header h = {}; memcpy(h.magic, "N11SHD\0", 8); h.version = ShaderTable::kVersion; h.entries = (UINT32)rows.size(); h.shaderModel = 0x65; strncpy(h.build, build, sizeof h.build - 1);
    h.contentHash = n11::HashWords(file.data() + sizeof h, file.size() - sizeof h); memcpy(file.data(), &h, sizeof h);
    std::wstring path = g_dir + L"run\\" + name; HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { printf("FATAL: cannot write %ls\n", path.c_str()); exit(3); }
    DWORD n = 0; WriteFile(f, file.data(), (DWORD)file.size(), &n, nullptr); CloseHandle(f); return path;
}

// ---- the adapter ----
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

// ---- the scene ----
static Bytes g_vs, g_ps, g_mark, g_cs;   // the DXBC builds: what the "game" gives the layer
struct Result {
    bool made = false; std::vector<uint32_t> px; std::vector<uint32_t> words;
    long created = 0, dxil = 0, partial = 0, fallbacks = 0, loaded = 0, aheadUsed = 0, aheadMade = 0, matched = 0, refused = 0, seen = 0; bool deviceDxil = false; ULONG left = 0;
};
enum { kW = 64, kH = 64, kWords = 64 };
struct Vtx { float pos[3], uv[2], col[4]; };
// One device; the picture (a textured, tinted quad on the left three quarters, the marker quad on the right quarter) and
// the compute shader's output; then the device is destroyed. waitAhead: wait for the cache's threads before drawing.
static Result RunScene(bool waitAhead = false)
{
    Result r; ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; D3D_FEATURE_LEVEL got;
    HRESULT hr = N11_Create(g_adapter.Get(), 0, nullptr, nullptr, &dev, &got, &ctx); if (FAILED(hr) || !dev || !ctx) { printf("FATAL: N11_Create -> 0x%08lx\n", (unsigned long)hr); exit(3); }
    n11::DeviceCom* N = static_cast<n11::DeviceCom*>(dev); r.made = true; r.deviceDxil = N->core.dxil;
    if (waitAhead) { n11::PipelineCache& c = N->core.psoCache; for (int i = 0; i < 20000 && c.aheadRunning.load(); ++i) Sleep(1); }
    {
        ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> ps, mark; ComPtr<ID3D11ComputeShader> cs; ComPtr<ID3D11InputLayout> layout;
        HR(dev->CreateVertexShader(g_vs.data(), g_vs.size(), nullptr, &vs)); HR(dev->CreatePixelShader(g_ps.data(), g_ps.size(), nullptr, &ps)); HR(dev->CreatePixelShader(g_mark.data(), g_mark.size(), nullptr, &mark)); HR(dev->CreateComputeShader(g_cs.data(), g_cs.size(), nullptr, &cs));
        const D3D11_INPUT_ELEMENT_DESC el[3] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }, { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 }, { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
        HR(dev->CreateInputLayout(el, 3, g_vs.data(), g_vs.size(), &layout));
        // target
        D3D11_TEXTURE2D_DESC td = {}; td.Width = kW; td.Height = kH; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_RENDER_TARGET;
        ComPtr<ID3D11Texture2D> target, staging, tex; ComPtr<ID3D11RenderTargetView> rtv; HR(dev->CreateTexture2D(&td, nullptr, &target)); HR(dev->CreateRenderTargetView(target.Get(), nullptr, &rtv));
        td.BindFlags = 0; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; HR(dev->CreateTexture2D(&td, nullptr, &staging));
        // an 8x8 texture, every texel another colour
        uint32_t texels[64]; for (int i = 0; i < 64; ++i) texels[i] = 0xff000000u | (uint32_t)(i * 4) | (uint32_t)(255 - i * 3) << 8 | (uint32_t)((i * 37) & 255) << 16;
        D3D11_TEXTURE2D_DESC xd = {}; xd.Width = 8; xd.Height = 8; xd.MipLevels = 1; xd.ArraySize = 1; xd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; xd.SampleDesc.Count = 1; xd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init = { texels, 32, 0 }; ComPtr<ID3D11ShaderResourceView> srv; HR(dev->CreateTexture2D(&xd, &init, &tex)); HR(dev->CreateShaderResourceView(tex.Get(), nullptr, &srv));
        D3D11_SAMPLER_DESC sd = {}; sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP; sd.MaxLOD = D3D11_FLOAT32_MAX; sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        ComPtr<ID3D11SamplerState> sampler; HR(dev->CreateSamplerState(&sd, &sampler));
        // two quads in one vertex buffer
        auto quad = [](Vtx* v, float x0, float x1) {
            const float p[6][2] = { { x0, -1 }, { x0, 1 }, { x1, 1 }, { x0, -1 }, { x1, 1 }, { x1, -1 } };
            for (int i = 0; i < 6; ++i) { v[i] = {}; v[i].pos[0] = p[i][0]; v[i].pos[1] = p[i][1]; v[i].pos[2] = 0.5f; v[i].uv[0] = (p[i][0] + 1) * 0.5f; v[i].uv[1] = (1 - p[i][1]) * 0.5f; v[i].col[0] = 0.25f + 0.75f * v[i].uv[0]; v[i].col[1] = 1.0f - 0.5f * v[i].uv[1]; v[i].col[2] = 0.9f; v[i].col[3] = 1; }
        };
        Vtx verts[12]; quad(verts, -1.0f, 0.5f); quad(verts + 6, 0.5f, 1.0f);
        D3D11_BUFFER_DESC bd = {}; bd.ByteWidth = sizeof verts; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; D3D11_SUBRESOURCE_DATA vi = { verts, 0, 0 }; ComPtr<ID3D11Buffer> vb; HR(dev->CreateBuffer(&bd, &vi, &vb));
        const float vsc[8] = { 0.97f, 0.93f, 0.01f, -0.02f, 1.7f, 2.3f, 0.11f, 0.07f }, psc[8] = { 0.9f, 0.8f, 0.7f, 1.0f, 0.03f, 0.05f, 0.02f, 0.0f }; const UINT csc[4] = { 2654435761u, 12345u, 3u, 0u };
        auto constants = [&](const void* data, UINT bytes) { D3D11_BUFFER_DESC d = {}; d.ByteWidth = bytes; d.BindFlags = D3D11_BIND_CONSTANT_BUFFER; D3D11_SUBRESOURCE_DATA i = { data, 0, 0 }; ComPtr<ID3D11Buffer> b; HR(dev->CreateBuffer(&d, &i, &b)); return b; };
        ComPtr<ID3D11Buffer> vcb = constants(vsc, sizeof vsc), pcb = constants(psc, sizeof psc), ccb = constants(csc, sizeof csc);
        // draw
        const float clear[4] = { 0.1f, 0.2f, 0.3f, 1 }; ctx->ClearRenderTargetView(rtv.Get(), clear); ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        D3D11_VIEWPORT vp = { 0, 0, (float)kW, (float)kH, 0, 1 }; ctx->RSSetViewports(1, &vp);
        UINT stride = sizeof(Vtx), offset = 0; ctx->IASetInputLayout(layout.Get()); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
        ctx->VSSetShader(vs.Get(), nullptr, 0); ctx->VSSetConstantBuffers(1, 1, vcb.GetAddressOf()); ctx->PSSetConstantBuffers(3, 1, pcb.GetAddressOf()); ctx->PSSetShaderResources(0, 1, srv.GetAddressOf()); ctx->PSSetSamplers(0, 1, sampler.GetAddressOf());
        D3D11_RASTERIZER_DESC rd = {}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE; ComPtr<ID3D11RasterizerState> rs; HR(dev->CreateRasterizerState(&rd, &rs)); ctx->RSSetState(rs.Get());
        ctx->PSSetShader(ps.Get(), nullptr, 0); ctx->Draw(6, 0);
        ctx->PSSetShader(mark.Get(), nullptr, 0); ctx->Draw(6, 6);
        // compute
        D3D11_BUFFER_DESC od = {}; od.ByteWidth = kWords * 4; od.BindFlags = D3D11_BIND_UNORDERED_ACCESS; od.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; od.StructureByteStride = 4; ComPtr<ID3D11Buffer> ob, os; HR(dev->CreateBuffer(&od, nullptr, &ob));
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud = {}; ud.Format = DXGI_FORMAT_UNKNOWN; ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER; ud.Buffer.NumElements = kWords; ComPtr<ID3D11UnorderedAccessView> uav; HR(dev->CreateUnorderedAccessView(ob.Get(), &ud, &uav));
        ID3D11UnorderedAccessView* none = nullptr; ctx->CSSetShader(cs.Get(), nullptr, 0); ctx->CSSetConstantBuffers(0, 1, ccb.GetAddressOf()); ctx->CSSetUnorderedAccessViews(0, 1, uav.GetAddressOf(), nullptr); ctx->Dispatch(kWords / 16, 1, 1); ctx->CSSetUnorderedAccessViews(0, 1, &none, nullptr);
        od.BindFlags = 0; od.MiscFlags = 0; od.StructureByteStride = 0; od.Usage = D3D11_USAGE_STAGING; od.CPUAccessFlags = D3D11_CPU_ACCESS_READ; HR(dev->CreateBuffer(&od, nullptr, &os)); ctx->CopyResource(os.Get(), ob.Get());
        // read back
        ctx->OMSetRenderTargets(0, nullptr, nullptr); ctx->CopyResource(staging.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE m = {}; HR(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m)); r.px.resize(kW * kH); for (UINT y = 0; y < kH; ++y) memcpy(&r.px[y * kW], (const unsigned char*)m.pData + (size_t)y * m.RowPitch, kW * 4); ctx->Unmap(staging.Get(), 0);
        HR(ctx->Map(os.Get(), 0, D3D11_MAP_READ, 0, &m)); r.words.resize(kWords); memcpy(r.words.data(), m.pData, kWords * 4); ctx->Unmap(os.Get(), 0);
        n11::Device& c = N->core;
        { std::lock_guard<std::mutex> hold(c.psoLock); r.created = c.psoCreated; r.dxil = c.dxilPipelines; r.partial = c.dxilPartial; r.fallbacks = c.dxilFallbacks; r.loaded = c.psoCache.loaded; }
        { std::lock_guard<std::mutex> hold(c.psoCache.aheadLock); r.aheadUsed = c.psoCache.aheadUsed; r.aheadMade = c.psoCache.aheadMade; }
        r.matched = n11::g_shaders.matched.load(); r.refused = n11::g_shaders.refused.load(); r.seen = n11::g_shaders.seen.load();
        ctx->ClearState(); ctx->Flush();
    }
    ID3D12Device* d12 = N->core.d12.Get(); d12->AddRef(); ctx->Release(); dev->Release(); r.left = d12->Release();
    return r;
}
// The left three quarters (the textured quad) and the right quarter (the marker) apart. x < 46 / x >= 50: the columns in between hold the edge.
struct Diff { int differ = 0, worst = 0; };
static Diff CompareMain(const Result& a, const Result& b) { Diff d; for (UINT y = 0; y < kH; ++y) for (UINT x = 0; x < 46; ++x) { uint32_t u = a.px[y * kW + x], v = b.px[y * kW + x]; if (u != v) { ++d.differ; for (int c = 0; c < 4; ++c) { int e = abs((int)(u >> (c * 8) & 255) - (int)(v >> (c * 8) & 255)); if (e > d.worst) d.worst = e; } } } return d; }
static const char* Marker(const Result& r) { int red = 0, green = 0, n = 0; for (UINT y = 4; y < kH - 4; ++y) for (UINT x = 50; x < kW - 2; ++x) { uint32_t v = r.px[y * kW + x]; ++n; if (v == 0xff0000ffu) ++red; if (v == 0xff00ff00u) ++green; } return red == n ? "red (DXBC)" : green == n ? "green (DXIL)" : "neither"; }
static bool Red(const Result& r) { return strcmp(Marker(r), "red (DXBC)") == 0; } static bool Green(const Result& r) { return strcmp(Marker(r), "green (DXIL)") == 0; }
static void Counts(const Result& r, const char* what) { printf("    %s: %ld pipelines created, %ld on DXIL, %ld kept on DXBC for a missing stage, %ld fell back; shaders %ld of %ld have a replacement, %ld entries refused; cache: %ld from stored blobs, %ld made ahead used; marker %s; %lu Direct3D 12 references left\n", what, r.created, r.dxil, r.partial, r.fallbacks, r.matched, r.seen, r.refused, r.loaded, r.aheadUsed, Marker(r), r.left); }
static void Section(const char* name) { printf("\n[%s]\n", name); LogClear(); }

// Direct3D 12 itself: a pipeline with the DXBC vertex shader and the DXIL pixel shader, and the reverse.
static void MixedProbe(const Bytes& vsDxil, const Bytes& psDxil)
{
    ID3D11Device* dev = nullptr; ID3D11DeviceContext* ctx = nullptr; D3D_FEATURE_LEVEL got; HR(N11_Create(g_adapter.Get(), 0, nullptr, nullptr, &dev, &got, &ctx)); n11::DeviceCom* N = static_cast<n11::DeviceCom*>(dev);
    const D3D12_INPUT_ELEMENT_DESC el[3] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }, { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }, { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 20, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 } };
    auto make = [&](const Bytes& v, const Bytes& p) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {}; d.pRootSignature = N->core.rootGraphics.Get(); d.VS = { v.data(), v.size() }; d.PS = { p.data(), p.size() }; d.SampleMask = ~0u; d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        d.BlendState.RenderTarget[0].RenderTargetWriteMask = 15; d.InputLayout = { el, 3 }; d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; d.NumRenderTargets = 1; d.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1;
        ComPtr<ID3D12PipelineState> pso; return N->core.d12->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&pso));
    };
    const HRESULT a = make(g_vs, g_ps), b = make(vsDxil, psDxil), c = make(g_vs, psDxil), e = make(vsDxil, g_ps);
    printf("    CreateGraphicsPipelineState with the layer's root signature: DXBC+DXBC 0x%08lx, DXIL+DXIL 0x%08lx, DXBC vs + DXIL ps 0x%08lx, DXIL vs + DXBC ps 0x%08lx\n", (unsigned long)a, (unsigned long)b, (unsigned long)c, (unsigned long)e);
    Check(SUCCEEDED(a) && SUCCEEDED(b), "both unmixed pipelines are accepted with the layer's root signature unchanged");
    Check(FAILED(c) && FAILED(e), "both mixed pipelines are refused (the reason for the all-or-nothing rule)");
    ctx->Release(); dev->Release();
}

// --bench: a package the size of the real one (2,013 entries, 18.4 MB of made-up blobs): how long reading it takes, and a lookup.
static int Bench()
{
    const UINT count = 2013, blob = 9144; std::vector<Bytes> originals(count), blobs(count); std::vector<PackIn> in; UINT64 x = 88172645463325252ull;
    for (UINT i = 0; i < count; ++i) {
        originals[i].resize(64); blobs[i].resize(blob); memcpy(originals[i].data(), "DXBC", 4); memcpy(blobs[i].data(), "DXBC", 4);
        for (size_t k = 4; k < 64; ++k) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; originals[i][k] = (unsigned char)x; } for (size_t k = 4; k < blob; k += 8) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; memcpy(&blobs[i][k], &x, blob - k < 8 ? blob - k : 8); }
        in.push_back({ &originals[i], &blobs[i], n11::kVS, 1, 0 });
    }
    const std::wstring path = WritePackage(L"bench.bin", in, "bench"); LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f);
    for (int pass = 0; pass < 3; ++pass) { QueryPerformanceCounter(&t0); n11::g_shaders.Load(path.c_str()); QueryPerformanceCounter(&t1); printf("Load, pass %d: %.1f ms for %lld bytes, %u entries, active %d\n", pass, (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart, FileSize(path), n11::g_shaders.count, (int)n11::g_shaders.active); }
    std::vector<n11::ShaderCore> cores(3932); for (size_t i = 0; i < cores.size(); ++i) { const Bytes& o = originals[(i * 7) % count]; cores[i].bytes = o; cores[i].key = (i & 1) ? n11::HashBytes(o.data(), o.size()) : n11::HashBytes(&i, sizeof i); cores[i].info.parsed = true; }
    QueryPerformanceCounter(&t0); for (auto& c : cores) n11::g_shaders.Attach(c, n11::kVS); QueryPerformanceCounter(&t1);
    printf("Attach: %zu shaders in %.3f ms (%.0f ns each); %ld have a replacement, %ld refused\n", cores.size(), (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart, (t1.QuadPart - t0.QuadPart) * 1e9 / f.QuadPart / cores.size(), n11::g_shaders.matched.load(), n11::g_shaders.refused.load());
    Bytes game(6984240 / 2027); QueryPerformanceCounter(&t0); UINT64 h = 0; for (int i = 0; i < 3932; ++i) h ^= n11::HashBytes(game.data(), game.size()); QueryPerformanceCounter(&t1);
    printf("HashBytes (what ShaderId already does): 3932 blobs of %zu bytes in %.1f ms (%llx)\n", game.size(), (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart, (unsigned long long)h);
    n11::g_shaders.Load(nullptr); DeleteFileW(path.c_str()); return 0;
}

// --package <file> <folder of original .dxbc blobs>: a real package (devtools\shaders\package.py) read by the layer's own
// loader, and every original blob put through the layer's own ParseShader and ShaderTable::Attach, as MakeShader does.
// No device. Shows that the builder's keys, checksums, stages and register masks are what the layer computes itself:
// an entry the layer refuses here would be refused in the game. (Both inputs are game data under .local\.)
static int StageOfBlob(const Bytes& b)   // n11::Stage from the program-type field of the code chunk; -1 if there is none
{
    if (b.size() < 32 || memcmp(b.data(), "DXBC", 4) != 0) return -1;
    UINT32 count; memcpy(&count, b.data() + 28, 4);
    for (UINT32 i = 0; i < count && 32 + (size_t)i * 4 + 4 <= b.size(); ++i) {
        UINT32 at; memcpy(&at, b.data() + 32 + (size_t)i * 4, 4); if ((size_t)at + 12 > b.size()) return -1;
        if (memcmp(b.data() + at, "SHEX", 4) != 0 && memcmp(b.data() + at, "SHDR", 4) != 0) continue;
        UINT32 version; memcpy(&version, b.data() + at + 8, 4);
        switch (version >> 16) { case 0: return n11::kPS; case 1: return n11::kVS; case 2: return n11::kGS; case 3: return n11::kHS; case 4: return n11::kDS; case 5: return n11::kCS; default: return -1; }
    }
    return -1;
}
static int CheckPackage(const char* file, const char* folder)
{
    wchar_t wfile[MAX_PATH], wfolder[MAX_PATH]; MultiByteToWideChar(CP_ACP, 0, file, -1, wfile, MAX_PATH); MultiByteToWideChar(CP_ACP, 0, folder, -1, wfolder, MAX_PATH);
    n11::g_shaders.Load(wfile);
    if (!n11::g_shaders.active) { printf("FAILED: the layer does not take %s\n", file); return 1; }
    // Entries with bindings in register space 1 (ray queries, docs\port\rt_forward.md): used only with F4RHI_DXIL_RT=1 on a
    // device that traces rays inline. There is no device here: with the variable set they are taken as on such a device,
    // without it they have to come out as "switched off".
    n11::g_shaders.extraOn = n11::g_shaders.extraWanted; const long marked = (long)n11::g_shaders.extraEntries, expectOff = n11::g_shaders.extraOn ? 0 : marked;
    const std::wstring saved = g_dir; g_dir = std::wstring(wfolder) + L"\\";
    WIN32_FIND_DATAW fd; HANDLE find = FindFirstFileW((g_dir + L"*.dxbc").c_str(), &fd); long blobs = 0, unreadable = 0, none[6] = {};
    if (find != INVALID_HANDLE_VALUE) do {
        Bytes b = ReadFileBytes(fd.cFileName, false); const int stage = StageOfBlob(b); ++blobs;
        if (stage < 0) { ++unreadable; continue; }
        n11::ShaderCore core; core.bytes = b; core.info = n11::ParseShader(b.data(), b.size()); core.key = n11::HashBytes(b.data(), b.size());
        n11::g_shaders.Attach(core, (UINT)stage); if (!core.dxil) ++none[stage];
    } while (FindNextFileW(find, &fd));
    if (find != INVALID_HANDLE_VALUE) FindClose(find);
    g_dir = saved;
    const long matched = n11::g_shaders.matched.load(), refused = n11::g_shaders.refused.load();
    printf("%ld original blobs in %s (%ld without a code chunk); the package has %u entries\n", blobs, folder, unreadable, n11::g_shaders.count);
    printf("given a replacement by the layer: %ld; refused by the layer: %ld; switched off: %ld\n", matched, refused, n11::g_shaders.off.load());
    printf("without a replacement, by stage: vs %ld, ps %ld, hs %ld, ds %ld, gs %ld, cs %ld\n", none[n11::kVS], none[n11::kPS], none[n11::kHS], none[n11::kDS], none[n11::kGS], none[n11::kCS]);
    if (marked) printf("entries with bindings in register space 1: %ld, %s\n", marked, expectOff ? "switched off (F4RHI_DXIL_RT is not 1)" : "taken (F4RHI_DXIL_RT=1)");
    const bool ok = blobs > 0 && refused == 0 && matched == (long)n11::g_shaders.count - expectOff && n11::g_shaders.off.load() == expectOff;
    printf("%s: %s\n", ok ? "PASSED" : "FAILED", ok ? "every entry of the package was accepted for its original" : "entries were refused or found no original (lines above)");
    n11::g_shaders.Load(nullptr); return ok ? 0 : 1;
}

int main(int argc, char** argv)
{
    { wchar_t exe[MAX_PATH]; DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH); while (n && exe[n - 1] != L'\\') --n; exe[n] = 0; g_dir = exe; }
    CreateDirectoryW((g_dir + L"run").c_str(), nullptr);
    if (argc > 1 && strcmp(argv[1], "--bench") == 0) { N11_SetLog(LayerLog); g_echo = true; return Bench(); }
    if (argc > 3 && strcmp(argv[1], "--package") == 0) { N11_SetLog(LayerLog); g_echo = true; for (const char* v : { "F4RHI_DXIL", "F4RHI_DXIL_FAMILY", "F4RHI_DXIL_RANGE", "F4RHI_DXIL_PSO", "F4RHI_DXIL_LOG" }) SetEnvironmentVariableA(v, nullptr); /* (F4RHI_DXIL_RT is left as the caller set it) */ return CheckPackage(argv[2], argv[3]); }
    N11_SetLog(LayerLog); { char e[8]; g_echo = GetEnvironmentVariableA("DXIL_TEST_LOG", e, sizeof e) && e[0] == '1'; }
    PickAdapter(); printf("adapter: %s\n", g_adapterName);
    for (const char* v : { "F4RHI_DXIL", "F4RHI_DXIL_PACKAGE", "F4RHI_DXIL_FAMILY", "F4RHI_DXIL_RANGE", "F4RHI_DXIL_PSO", "F4RHI_DXIL_LOG", "F4RHI_DXIL_RT", "N11_PIPELINE_CACHE", "N11_PREBUILD" }) SetEnvironmentVariableA(v, nullptr);
    g_vs = ReadFileBytes(L"VSMain.dxbc"); g_ps = ReadFileBytes(L"PSMain.dxbc"); g_mark = ReadFileBytes(L"PSMark.dxbc"); g_cs = ReadFileBytes(L"CSMain.dxbc");
    const Bytes vsOd = ReadFileBytes(L"od\\VSMain.dxil"), psOd = ReadFileBytes(L"od\\PSMain.dxil"), markOd = ReadFileBytes(L"od\\PSMark.dxil"), badOd = ReadFileBytes(L"od\\PSBad.dxil"), csOd = ReadFileBytes(L"od\\CSMain.dxil");
    const Bytes vsO3 = ReadFileBytes(L"o3\\VSMain.dxil"), psO3 = ReadFileBytes(L"o3\\PSMain.dxil"), markO3 = ReadFileBytes(L"o3\\PSMark.dxil"), csO3 = ReadFileBytes(L"o3\\CSMain.dxil");
    printf("shaders (bytes): vs %zu DXBC / %zu DXIL -Od / %zu DXIL -O3; ps %zu / %zu / %zu; marker ps %zu / %zu / %zu; cs %zu / %zu / %zu\n", g_vs.size(), vsOd.size(), vsO3.size(), g_ps.size(), psOd.size(), psO3.size(), g_mark.size(), markOd.size(), markO3.size(), g_cs.size(), csOd.size(), csO3.size());
    const UINT VS = n11::kVS, PS = n11::kPS, CS = n11::kCS;
    const std::wstring full = WritePackage(L"full_od.bin", { { &g_vs, &vsOd, VS, 1, 0 }, { &g_ps, &psOd, PS, 2, 0 }, { &g_mark, &markOd, PS, 4, 0 }, { &g_cs, &csOd, CS, 8, 0 } }, "-Od -DMARK");
    const std::wstring fullO3 = WritePackage(L"full_o3.bin", { { &g_vs, &vsO3, VS, 1, 0 }, { &g_ps, &psO3, PS, 2, 0 }, { &g_mark, &markO3, PS, 4, 0 }, { &g_cs, &csO3, CS, 8, 0 } }, "-O3 -DMARK");
    const std::wstring psOnly = WritePackage(L"ps_only.bin", { { &g_ps, &psOd, PS, 2, 0 }, { &g_mark, &markOd, PS, 4, 0 } }, "-Od -DMARK");
    const std::wstring vsOnly = WritePackage(L"vs_only.bin", { { &g_vs, &vsOd, VS, 1, 0 } }, "-Od -DMARK");
    const std::wstring vsPs = WritePackage(L"vs_ps.bin", { { &g_vs, &vsOd, VS, 1, 0 }, { &g_ps, &psOd, PS, 2, 0 } }, "-Od -DMARK");
    const std::wstring bad = WritePackage(L"bad_ps.bin", { { &g_vs, &vsOd, VS, 1, 0 }, { &g_ps, &badOd, PS, 2, 0 }, { &g_mark, &markOd, PS, 4, 0 } }, "-Od -DMARK");
    const std::wstring guards = WritePackage(L"guards.bin", { { &g_vs, &vsOd, VS, 1, 1 }, { &g_ps, &psOd, PS, 2, 2 }, { &g_mark, &markOd, PS, 4, 0 }, { &g_cs, &csOd, CS, 8, 3 } }, "-Od -DMARK");
    const std::wstring empty = WritePackage(L"empty.bin", {}, "none");
    Bytes cut = ReadFileBytes(L"run\\full_od.bin"); cut[cut.size() - 9] ^= 1; { HANDLE f = CreateFileW((g_dir + L"run\\damaged.bin").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr); DWORD n = 0; WriteFile(f, cut.data(), (DWORD)cut.size(), &n, nullptr); CloseHandle(f); }

    Section("0. Direct3D 12 on this adapter: mixed pipelines");
    N11_SetShaderPackage(nullptr); MixedProbe(vsOd, psOd);

    Section("1. no package: the DXBC pipelines (the reference)");
    N11_SetShaderPackage(nullptr); const Result A = RunScene(); Counts(A, "reference");
    Check(A.created == 3 && A.dxil == 0 && A.partial == 0 && A.fallbacks == 0 && !A.deviceDxil, "3 pipelines (2 graphics, 1 compute), none on DXIL");
    Check(Red(A), "the marker is red: the DXBC pixel shader ran"); Check(A.left == 0, "nothing of Direct3D 12 outlives the device");
    { const Result A2 = RunScene(); Diff d = CompareMain(A, A2); Check(A2.px == A.px && A2.words == A.words, "a second DXBC run gives the same picture and the same compute output (%d pixels differ)", d.differ); }

    Section("2. package with every shader: every pipeline on DXIL");
    N11_SetShaderPackage(full.c_str()); const Result B = RunScene(); Counts(B, "all replaced");
    Check(B.deviceDxil && B.matched == 4 && B.refused == 0, "4 of 4 shaders have a replacement");
    Check(B.created == 3 && B.dxil == 3 && B.partial == 0 && B.fallbacks == 0, "3 pipelines, all 3 on DXIL, no fallback");
    Check(Green(B), "the marker is green: the DXIL pixel shader ran");
    { Diff d = CompareMain(A, B); printf("    textured quad, DXIL (-Od) against DXBC: %d of %d pixels differ, largest channel difference %d of 255\n", d.differ, 46 * kH, d.worst); Check(d.differ == 0, "the textured quad is bit-identical between the DXBC and the DXIL pipeline"); }
    Check(B.words == A.words, "the compute shader's %d output words are identical", (int)kWords); Check(B.left == 0, "nothing of Direct3D 12 outlives the device");

    Section("3. package with the pixel shaders only: all or nothing");
    N11_SetShaderPackage(psOnly.c_str()); { const Result r = RunScene(); Counts(r, "ps only");
        Check(r.matched == 2 && r.created == 3 && r.dxil == 0 && r.partial == 2 && r.fallbacks == 0, "2 shaders have a replacement, no pipeline uses one (2 graphics pipelines kept on DXBC for a missing stage)");
        Check(r.px == A.px && r.words == A.words && Red(r), "picture and compute output are exactly the reference's"); }

    Section("4. package with the vertex shader only: all or nothing");
    N11_SetShaderPackage(vsOnly.c_str()); { const Result r = RunScene(); Counts(r, "vs only");
        Check(r.matched == 1 && r.dxil == 0 && r.partial == 2 && r.fallbacks == 0, "1 shader has a replacement, no pipeline uses it");
        Check(r.px == A.px && Red(r), "the picture is exactly the reference's"); }

    Section("5. vertex shader and one of the two pixel shaders: decided per pipeline");
    N11_SetShaderPackage(vsPs.c_str()); { const Result r = RunScene(); Counts(r, "vs + ps");
        Check(r.dxil == 1 && r.partial == 1 && r.fallbacks == 0, "one pipeline on DXIL, the other (same vertex shader, pixel shader without replacement) on DXBC");
        Check(r.px == A.px && Red(r), "the picture is exactly the reference's (marker from DXBC, quad identical either way)"); }

    Section("6. a replacement Direct3D 12 refuses: fall back to the originals, one log line");
    N11_SetShaderPackage(bad.c_str()); { const Result r = RunScene(); Counts(r, "bad ps"); const int lines = LogCount("made from the original shaders instead");
        Check(r.fallbacks == 1 && r.dxil == 1 && r.created == 3, "one pipeline fell back, the other graphics pipeline is on DXIL, 3 pipelines exist");
        Check(lines == 1, "the fallback was logged once (%d lines)", lines);
        Diff d = CompareMain(A, r); Check(d.differ == 0 && Green(r), "the quad is drawn (by the DXBC pipeline), identical to the reference; the marker is green"); }

    Section("7. entries that do not fit the shader are refused");
    N11_SetShaderPackage(guards.c_str()); { const Result r = RunScene(); Counts(r, "guards"); const int lines = LogCount("is not used:");
        Check(r.matched == 1 && r.refused == 3 && lines == 3, "3 entries refused (one more register than the original, another checksum, another stage), each logged; 1 accepted");
        Check(r.dxil == 0 && r.px == A.px && r.words == A.words, "no pipeline on DXIL; picture and compute output are the reference's"); }

    Section("8. a damaged package, an empty package, F4RHI_DXIL=0");
    N11_SetShaderPackage((g_dir + L"run\\damaged.bin").c_str()); { const Result r = RunScene(); Check(!r.deviceDxil && r.dxil == 0 && r.px == A.px && LogCount("content hash does not match") == 1, "damaged (one bit): not used, logged, the reference picture"); }
    N11_SetShaderPackage(empty.c_str()); { const Result r = RunScene(); Check(!r.deviceDxil && r.dxil == 0 && r.px == A.px, "empty: nothing replaced, the reference picture"); }
    SetEnvironmentVariableA("F4RHI_DXIL", "0"); N11_SetShaderPackage(full.c_str()); { const Result r = RunScene(); Check(!r.deviceDxil && r.dxil == 0 && r.px == A.px && Red(r), "F4RHI_DXIL=0 with the full package: nothing replaced"); } SetEnvironmentVariableA("F4RHI_DXIL", nullptr);

    Section("9. bisect switches");
    SetEnvironmentVariableA("F4RHI_DXIL_FAMILY", "3"); N11_SetShaderPackage(full.c_str()); { const Result r = RunScene(); Counts(r, "family mask 3 (vs, ps)"); Check(r.matched == 2 && r.dxil == 1 && r.partial == 1 && Red(r), "F4RHI_DXIL_FAMILY=3: the vertex shader and the first pixel shader only; 1 pipeline on DXIL"); } SetEnvironmentVariableA("F4RHI_DXIL_FAMILY", nullptr);
    long sum = 0; for (int half = 0; half < 2; ++half) { SetEnvironmentVariableA("F4RHI_DXIL_RANGE", half ? "2-4" : "0-2"); N11_SetShaderPackage(full.c_str()); const Result r = RunScene(); Counts(r, half ? "entries 2-3" : "entries 0-1"); sum += r.matched; Check(r.matched == 2, "F4RHI_DXIL_RANGE=%s: 2 of the 4 entries are in use", half ? "2-4" : "0-2"); } SetEnvironmentVariableA("F4RHI_DXIL_RANGE", nullptr);
    Check(sum == 4, "the two halves of the entry range cover the 4 entries");
    long psoSum = 0; for (int half = 0; half < 2; ++half) { SetEnvironmentVariableA("F4RHI_DXIL_PSO", half ? "8000-ffff" : "0-7fff"); N11_SetShaderPackage(full.c_str()); const Result r = RunScene(); Counts(r, half ? "pipeline keys 8000-ffff" : "pipeline keys 0000-7fff"); psoSum += r.dxil; Check(r.matched == 4 && r.fallbacks == 0 && r.created == 3, "F4RHI_DXIL_PSO=%s: %ld of 3 pipelines on DXIL", half ? "8000-ffff" : "0-7fff", r.dxil); } SetEnvironmentVariableA("F4RHI_DXIL_PSO", nullptr);
    Check(psoSum == 3, "the two halves of the pipeline key range cover the 3 pipelines exactly once");

    Section("10. the pipeline cache file with replaced pipelines");
    const std::wstring cache = g_dir + L"run\\pipelines.bin", cacheDxil = cache + L".dxil"; DeleteFileW(cache.c_str()); DeleteFileW(cacheDxil.c_str());
    N11_SetPipelineCache(cache.c_str()); N11_SetShaderPackage(full.c_str());
    { const Result r = RunScene(); Counts(r, "first run"); Check(r.created == 3 && r.dxil == 3 && r.loaded == 0 && r.aheadUsed == 0, "first run: 3 pipelines created on DXIL, none from the file"); Check(r.px == B.px && r.words == B.words, "same output as without a cache file"); }
    const long long size1 = FileSize(cacheDxil); printf("    %ls: %lld bytes; plain file: %lld\n", cacheDxil.c_str(), size1, FileSize(cache));
    Check(size1 > 0 && FileSize(cache) < 0, "the records went to the package's own file (.dxil); the plain cache file was not created");
    SetEnvironmentVariableA("N11_PREBUILD", "0");
    { const Result r = RunScene(); Counts(r, "second run, N11_PREBUILD=0"); Check(r.created == 3 && r.loaded == 3 && r.dxil == 3 && r.fallbacks == 0, "second run: the file is accepted; 3 pipelines made from stored blobs, all 3 on DXIL"); Check(r.px == B.px && r.words == B.words && Green(r), "same output (marker green: the stored pipeline is the DXIL one)"); Check(LogCount("started again") == 0 && LogCount("refused a stored pipeline") == 0, "the file was neither restarted nor refused"); }
    SetEnvironmentVariableA("N11_PREBUILD", nullptr);
    { const Result r = RunScene(true); Counts(r, "third run, pipelines made ahead"); Check(r.created == 0 && r.aheadUsed == 3 && r.dxil == 3, "third run: all 3 pipelines were made ahead by the cache's threads from the file's own shader records and used; counted as DXIL"); Check(r.px == B.px && r.words == B.words && Green(r), "same output"); Check(r.left == 0, "nothing of Direct3D 12 outlives the device"); }
    const long long size3 = FileSize(cacheDxil); Check(size3 == size1, "nothing was added to the file by the second and third run (%lld bytes)", size3);

    Section("11. same cache path, partial package (same content hash rule: another package, another tag)");
    N11_SetShaderPackage(vsPs.c_str()); SetEnvironmentVariableA("N11_PREBUILD", "0");
    { const Result r = RunScene(); Counts(r, "another package"); Check(LogCount("started again") == 1, "the file written with the full package is started again for another package"); Check(r.loaded == 0 && r.created == 3 && r.dxil == 1 && r.partial == 1, "nothing is taken from the old file; 1 pipeline on DXIL, 1 on DXBC for a missing stage"); Check(r.px == A.px && Red(r), "the reference picture"); }
    { const Result r = RunScene(); Counts(r, "another package, again"); Check(r.loaded == 3 && r.dxil == 1 && LogCount("started again") == 1, "its second run takes all 3 (1 DXIL, 2 DXBC) from the file"); Check(r.px == A.px, "the reference picture"); }

    Section("12. same cache path, the package built with other flags (-O3)");
    N11_SetShaderPackage(fullO3.c_str());
    { const Result r = RunScene(); Counts(r, "-O3 package"); Check(LogCount("started again") == 1 && r.loaded == 0 && r.created == 3 && r.dxil == 3, "new package: the file is started again, 3 pipelines created on DXIL, none from stored blobs");
      Diff d = CompareMain(A, r); printf("    textured quad, DXIL (-O3) against DXBC: %d of %d pixels differ, largest channel difference %d of 255\n", d.differ, 46 * kH, d.worst); Check(d.differ == 0 && Green(r) && r.words == A.words, "output identical to the reference outside the marker"); }

    Section("13. same cache path, no package: the plain file, the package's file untouched");
    const long long before = FileSize(cacheDxil); N11_SetShaderPackage(nullptr);
    { const Result r = RunScene(); Counts(r, "no package, first"); Check(r.created == 3 && r.dxil == 0 && r.loaded == 0 && r.px == A.px && r.words == A.words, "3 DXBC pipelines created; the reference output"); }
    { const Result r = RunScene(); Counts(r, "no package, second"); Check(r.loaded == 3 && r.dxil == 0 && r.px == A.px, "second run: 3 from the plain file"); }
    Check(FileSize(cache) > 0 && FileSize(cacheDxil) == before, "the plain file exists now (%lld bytes); the package's file is unchanged (%lld bytes)", FileSize(cache), before);
    SetEnvironmentVariableA("N11_PREBUILD", nullptr); N11_SetPipelineCache(nullptr);

    printf("\n%s: %d checks, %d failed (adapter: %s)\n", g_failed ? "FAILED" : "PASSED", g_checks, g_failed, g_adapterName);
    return g_failed ? 1 : 0;
}

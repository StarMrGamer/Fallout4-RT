// native_gpu4k.cpp: what the layer's own full-target work costs the GPU at the game's 4K sizes, measured with the layer's
// GPU profile (F4RHI_GPUPROF, rhi\native\n11_gpuprof.h), which this program also checks against the wall clock.
// docs/port/gpu_cost_4k.md, section "Measured offline".
//
// Every frame does each operation below once (xN: N times), each into a target of its own so that the profile lists it
// on a line of its own, then presents. "full": the whole 3840x2160 target. "scaled": the top-left 0.667 x 0.667 of it
// (2561x1440), which is where the game draws with DLSS quality.
//   clear       ClearRenderTargetView of the formats the game clears every frame (26 R11G11B10F, 28 RGBA8, 34 RG16F),
//               ClearDepthStencilView (D24S8, depth and stencil)
//   copy        CopyResource (full) and CopySubresourceRegion with a box (scaled) for formats 26, 28, 35 (RG16), 34;
//               CopyResource of the depth texture
//   draw 1tex   a full-screen triangle whose pixel shader reads one texture (a copy / a simple image-space effect)
//   draw taa    reads five textures, writes two targets (the shape of the game's temporal anti-aliasing pass)
//   draw 16tap  reads one texture 16 times (a blur or an occlusion pass)
//   draw gbuf   one triangle over the target into five targets and depth (the fill cost of the G-buffer, no overdraw)
//   draw blend  eight blended layers over the target (overdraw: particles, glass)
//   present     the layer's copy of its back buffer into the swap chain's and Present(0)
//
// Build and run (from the repository root, in a VS2022 x64 environment; rhi\gpu4k.ps1 does both):
//   cl /nologo /std:c++17 /O2 /MT /EHsc /W3 rhi\native_gpu4k.cpp /Fo"rhi\out\\" /Fe"rhi\out\native_gpu4k.exe" /link d3d12.lib dxgi.lib d3d11.lib d3dcompiler.lib user32.lib
//   rhi\out\native_gpu4k.exe [--frames N] [--width W --height H] [--scale S] [--nopresent] [--repeat N] [--only clear,copy,draw] [--seq <letters>] [--prof 0|1|2]
//   --seq: instead of the frame above, the operations named by the letters, in that order (see the switch in main)
//   --prof: F4RHI_GPUPROF (default 2); 0: no profile, only the wall-clock figure (what the profile itself costs is the difference)
//   --repeat N: every operation N times a frame (the table then shows N times the cost of one); --nopresent: F4RHI_NOPRESENT=1
//   N11_TEST_ADAPTER=<part of an adapter's name>: the adapter (default: the first)
#include "native/n11.cpp"
#include <d3dcompiler.h>
#include <cmath>
#include <string>
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "user32.lib")
using Microsoft::WRL::ComPtr;

static void Die(const char* what, HRESULT hr = 0) { printf("FAILED: %s (0x%08lx)\n", what, hr); exit(1); }
#define HR(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) Die(#x, hr_); } while (0)
static void LogLine(const char* s) { if (!strncmp(s, "gpuprof:", 8) || strstr(s, "GPUPROF") || strstr(s, "NOT IMPLEMENTED") || strstr(s, "lost")) printf("%s\n", s); }
static double NowMs() { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return t.QuadPart * 1000.0 / f.QuadPart; }
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }

static ID3D11Device* dev; static ID3D11DeviceContext* ctx; static IDXGISwapChain* swap;
static UINT W = 3840, H = 2160; static float scale = 0.667f;

struct Tex { ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11RenderTargetView> rtv; ComPtr<ID3D11ShaderResourceView> srv; ComPtr<ID3D11DepthStencilView> dsv; };
static Tex Make(const char* label, DXGI_FORMAT f, bool depth = false)
{
    Tex x; D3D11_TEXTURE2D_DESC d = {}; d.Width = W; d.Height = H; d.MipLevels = 1; d.ArraySize = 1; d.Format = f; d.SampleDesc.Count = 1;
    d.BindFlags = (depth ? D3D11_BIND_DEPTH_STENCIL : D3D11_BIND_RENDER_TARGET) | D3D11_BIND_SHADER_RESOURCE;
    HR(dev->CreateTexture2D(&d, nullptr, &x.t));
    if (depth) {
        D3D11_DEPTH_STENCIL_VIEW_DESC v = {}; v.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; v.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D; HR(dev->CreateDepthStencilView(x.t.Get(), &v, &x.dsv));
        D3D11_SHADER_RESOURCE_VIEW_DESC s = {}; s.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; s.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; s.Texture2D.MipLevels = 1; HR(dev->CreateShaderResourceView(x.t.Get(), &s, &x.srv));
    } else { HR(dev->CreateRenderTargetView(x.t.Get(), nullptr, &x.rtv)); HR(dev->CreateShaderResourceView(x.t.Get(), nullptr, &x.srv)); }
    N11_GpuProfLabel(x.t.Get(), label); return x;
}
static ComPtr<ID3DBlob> Compile(const char* src, const char* target)
{
    ComPtr<ID3DBlob> code, err; if (FAILED(D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err))) { printf("%s\n", err ? (const char*)err->GetBufferPointer() : "?"); Die("shader"); }
    return code;
}
static ComPtr<ID3D11PixelShader> Ps(const char* src) { ComPtr<ID3DBlob> b = Compile(src, "ps_5_0"); ComPtr<ID3D11PixelShader> p; HR(dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &p)); return p; }

int main(int argc, char** argv)
{
    int frames = 300, repeat = 1; bool noPresent = false; const char* only = ""; const char* seq = nullptr; const char* profMode = "2";
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc) frames = atoi(argv[++i]); else if (!strcmp(argv[i], "--width") && i + 1 < argc) W = (UINT)atoi(argv[++i]); else if (!strcmp(argv[i], "--height") && i + 1 < argc) H = (UINT)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--scale") && i + 1 < argc) scale = (float)atof(argv[++i]); else if (!strcmp(argv[i], "--nopresent")) noPresent = true; else if (!strcmp(argv[i], "--repeat") && i + 1 < argc) repeat = atoi(argv[++i]); else if (!strcmp(argv[i], "--only") && i + 1 < argc) only = argv[++i]; else if (!strcmp(argv[i], "--seq") && i + 1 < argc) seq = argv[++i]; else if (!strcmp(argv[i], "--prof") && i + 1 < argc) profMode = argv[++i];
    }
    if (frames < 60) frames = 60;
    const int measured = frames - 20;   // the profile's table comes after `measured` presents; the first 10 frames are left out of the wall-clock figure too
    SetEnvironmentVariableA("F4RHI_GPUPROF", profMode); { char n[16]; sprintf_s(n, "%d", measured); SetEnvironmentVariableA("F4RHI_GPUPROF_FRAMES", n); }
    if (noPresent) SetEnvironmentVariableA("F4RHI_NOPRESENT", "1");
    ComPtr<IDXGIAdapter1> adapter; { char want[64] = ""; if (GetEnvironmentVariableA("N11_TEST_ADAPTER", want, sizeof want) && want[0]) { ComPtr<IDXGIFactory1> f; CreateDXGIFactory1(IID_PPV_ARGS(&f));
        for (UINT i = 0; f && !adapter && f->EnumAdapters1(i, &adapter) == S_OK; ++i) { DXGI_ADAPTER_DESC1 d = {}; adapter->GetDesc1(&d); char name[128] = ""; WideCharToMultiByte(CP_ACP, 0, d.Description, -1, name, sizeof name, nullptr, nullptr); bool match = false; for (const char* s = name; *s && !match; ++s) match = _strnicmp(s, want, strlen(want)) == 0; if (match) printf("adapter: %s\n", name); else adapter.Reset(); }
        if (!adapter) { printf("N11_TEST_ADAPTER=%s: no such adapter\n", want); return 2; } } }
    WNDCLASSA wc = {}; wc.lpfnWndProc = WndProc; wc.hInstance = GetModuleHandleA(nullptr); wc.lpszClassName = "n11gpu4k"; RegisterClassA(&wc);
    HWND wnd = CreateWindowA("n11gpu4k", "gpu4k", WS_OVERLAPPEDWINDOW, 100, 100, 640, 360, nullptr, nullptr, wc.hInstance, nullptr); ShowWindow(wnd, SW_SHOWNOACTIVATE);
    DXGI_SWAP_CHAIN_DESC sd = {}; sd.BufferDesc.Width = W; sd.BufferDesc.Height = H; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.BufferDesc.RefreshRate.Numerator = 60; sd.BufferDesc.RefreshRate.Denominator = 1; sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT | DXGI_USAGE_UNORDERED_ACCESS; sd.BufferCount = 2; sd.OutputWindow = wnd; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD; sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    N11_SetLog(LogLine); D3D_FEATURE_LEVEL got; HR(N11_Create(adapter.Get(), 0, &sd, &swap, &dev, &got, &ctx));
    if (!N11_GpuProf() && atoi(profMode) > 0) Die("the GPU profile is not on");
    const UINT sw = (UINT)floorf(W * scale), sh = (UINT)floorf(H * scale);
    printf("targets %ux%u, scaled rectangle %ux%u (%.3f); %d frames, %d measured; every operation %d time(s) a frame\n", W, H, sw, sh, scale, frames, measured, repeat);

    const DXGI_FORMAT kF26 = DXGI_FORMAT_R11G11B10_FLOAT, kF28 = DXGI_FORMAT_R8G8B8A8_UNORM, kF29 = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, kF34 = DXGI_FORMAT_R16G16_FLOAT, kF35 = DXGI_FORMAT_R16G16_UNORM;
    Tex clear26 = Make("clear f26", kF26), clear28 = Make("clear f28", kF28), clear34 = Make("clear f34", kF34), clearDs = Make("clear d24s8", DXGI_FORMAT_R24G8_TYPELESS, true);
    Tex src26 = Make("src f26", kF26), src28 = Make("src f28", kF28), src35 = Make("src f35", kF35), src34 = Make("src f34", kF34), srcDs = Make("src d24s8", DXGI_FORMAT_R24G8_TYPELESS, true);
    Tex full26 = Make("copy full f26", kF26), full28 = Make("copy full f28", kF28), full35 = Make("copy full f35", kF35), full34 = Make("copy full f34", kF34), fullDs = Make("copy full d24s8", DXGI_FORMAT_R24G8_TYPELESS, true);
    Tex box26 = Make("copy scaled f26", kF26), box28 = Make("copy scaled f28", kF28), box35 = Make("copy scaled f35", kF35), box34 = Make("copy scaled f34", kF34);
    Tex one[2] = { Make("1tex full", kF26), Make("1tex scaled", kF26) }, taa[2] = { Make("taa full", kF28), Make("taa scaled", kF28) }, taaHist[2] = { Make("taa hist", kF28), Make("taa hist s", kF28) };
    Tex tap[2] = { Make("16tap full", kF28), Make("16tap scaled", kF28) }, blend[2] = { Make("blend8 full", kF26), Make("blend8 scaled", kF26) };
    Tex gb[2][5]; Tex gbDs[2]; const DXGI_FORMAT gf[5] = { kF29, kF35, kF28, kF28, kF34 };
    for (int v = 0; v < 2; ++v) { for (int i = 0; i < 5; ++i) gb[v][i] = Make(v ? "gbuf scaled" : "gbuf full", gf[i]); gbDs[v] = Make(v ? "gbuf ds s" : "gbuf ds", DXGI_FORMAT_R24G8_TYPELESS, true); }

    ComPtr<ID3DBlob> vsb = Compile("void main(uint id : SV_VertexID, out float4 p : SV_Position, out float2 uv : TEXCOORD0) { uv = float2((id << 1) & 2, id & 2); p = float4(uv * float2(2, -2) + float2(-1, 1), 0.5, 1); }", "vs_5_0");
    ComPtr<ID3D11VertexShader> vs; HR(dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs));
    ComPtr<ID3D11PixelShader> psOne = Ps("Texture2D t0 : register(t0); SamplerState s : register(s0); float4 main(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target { return t0.Sample(s, uv); }");
    ComPtr<ID3D11PixelShader> psTaa = Ps("Texture2D t0 : register(t0); Texture2D t1 : register(t1); Texture2D t2 : register(t2); Texture2D t3 : register(t3); Texture2D t4 : register(t4); SamplerState s : register(s0);\n"
        "struct O { float4 a : SV_Target0; float4 b : SV_Target1; };\n"
        "O main(float4 p : SV_Position, float2 uv : TEXCOORD0) { float2 mv = t2.Sample(s, uv).xy; float4 c = t0.Sample(s, uv), h = t1.Sample(s, uv + mv * 0.001); float z = t3.Sample(s, uv).x; float m = t4.Sample(s, uv).x;\n"
        "  float4 lo = c, hi = c; for (int y = -1; y <= 1; ++y) for (int x = -1; x <= 1; ++x) { float4 n = t0.Load(int3(p.xy, 0), int2(x, y)); lo = min(lo, n); hi = max(hi, n); }\n"
        "  O o; o.a = lerp(c, clamp(h, lo, hi), 0.9 * saturate(1 - m) * (z < 1)); o.b = o.a; return o; }");
    ComPtr<ID3D11PixelShader> psTap = Ps("Texture2D t0 : register(t0); SamplerState s : register(s0); float4 main(float4 p : SV_Position, float2 uv : TEXCOORD0) : SV_Target { float4 a = 0; for (int i = 0; i < 16; ++i) a += t0.Sample(s, uv + float2(cos(i * 2.4), sin(i * 2.4)) * (i + 1) * 0.0005); return a / 16; }");
    ComPtr<ID3D11PixelShader> psGb = Ps("Texture2D t0 : register(t0); Texture2D t1 : register(t1); SamplerState s : register(s0); struct O { float4 a : SV_Target0; float4 b : SV_Target1; float4 c : SV_Target2; float4 d : SV_Target3; float4 e : SV_Target4; };\n"
        "O main(float4 p : SV_Position, float2 uv : TEXCOORD0) { O o; o.a = t0.Sample(s, uv * 8); o.b = t1.Sample(s, uv * 8); o.c = o.a.bgra; o.d = o.b; o.e = float4(uv, 0, 0); return o; }");
    ComPtr<ID3D11SamplerState> samp; { D3D11_SAMPLER_DESC d = {}; d.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; d.AddressU = d.AddressV = d.AddressW = D3D11_TEXTURE_ADDRESS_WRAP; d.MaxLOD = D3D11_FLOAT32_MAX; HR(dev->CreateSamplerState(&d, &samp)); }
    ComPtr<ID3D11BlendState> alpha; { D3D11_BLEND_DESC d = {}; d.RenderTarget[0].BlendEnable = TRUE; d.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA; d.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA; d.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO; d.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD; d.RenderTarget[0].RenderTargetWriteMask = 15; HR(dev->CreateBlendState(&d, &alpha)); }
    ComPtr<ID3D11DepthStencilState> depthOn, depthOff; { D3D11_DEPTH_STENCIL_DESC d = {}; d.DepthEnable = TRUE; d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; d.DepthFunc = D3D11_COMPARISON_LESS_EQUAL; HR(dev->CreateDepthStencilState(&d, &depthOn)); d.DepthEnable = FALSE; d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; HR(dev->CreateDepthStencilState(&d, &depthOff)); }
    ComPtr<ID3D11Texture2D> back; HR(swap->GetBuffer(0, IID_PPV_ARGS(&back))); ComPtr<ID3D11RenderTargetView> backRtv; HR(dev->CreateRenderTargetView(back.Get(), nullptr, &backRtv)); N11_GpuProfLabel(back.Get(), "back buffer");

    ctx->VSSetShader(vs.Get(), nullptr, 0); ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); ID3D11SamplerState* ss = samp.Get(); ctx->PSSetSamplers(0, 1, &ss);
    const float grey[4] = { 0.25f, 0.5f, 0.75f, 1 }; const D3D11_BOX box = { 0, 0, 0, sw, sh, 1 };
    for (Tex* t : { &src26, &src28, &src35, &src34 }) ctx->ClearRenderTargetView(t->rtv.Get(), grey); ctx->ClearDepthStencilView(srcDs.dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0);
    auto view = [&](int v) { D3D11_VIEWPORT vp = { 0, 0, v ? (float)sw : (float)W, v ? (float)sh : (float)H, 0, 1 }; ctx->RSSetViewports(1, &vp); };
    auto srvs = [&](std::initializer_list<ID3D11ShaderResourceView*> l) { ctx->PSSetShaderResources(0, (UINT)l.size(), l.begin()); };
    ID3D11ShaderResourceView* none[5] = {};
    double wall0 = 0, last = 0; int wallFrames = 0; std::vector<double> each;
    for (int f = 0; f < frames; ++f) {
        MSG m; while (PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
        if (f == 10) { n11::g_device->immediate->Submit(true); wall0 = NowMs(); }
        for (int rep = 0; rep < repeat && seq; ++rep) {   // --seq: the named operations in the given order, to see what one costs after another
            N11_GpuProfStage("seq"); ctx->OMSetDepthStencilState(depthOff.Get(), 0); ctx->OMSetBlendState(nullptr, nullptr, ~0u); view(0);
            for (const char* s = seq; *s; ++s) switch (*s) {
            case 'c': ctx->ClearRenderTargetView(clear26.rtv.Get(), grey); break;
            case 'z': ctx->ClearDepthStencilView(clearDs.dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0); break;
            case 'k': ctx->CopyResource(full26.t.Get(), src26.t.Get()); break;
            case 'K': ctx->CopyResource(full28.t.Get(), one[0].t.Get()); break;   // of the target the draw 'o' wrote (formats differ in name only for the copy's cost: both 4 bytes)
            case 'b': ctx->CopySubresourceRegion(box26.t.Get(), 0, 0, 0, 0, src26.t.Get(), 0, &box); break;
            case 'd': ctx->CopyResource(fullDs.t.Get(), srcDs.t.Get()); break;
            case 'o': { ID3D11RenderTargetView* r = one[0].rtv.Get(); ctx->OMSetRenderTargets(1, &r, nullptr); ctx->PSSetShader(psOne.Get(), nullptr, 0); srvs({ src28.srv.Get() }); ctx->Draw(3, 0); break; }
            case 't': { ID3D11RenderTargetView* r[2] = { taa[0].rtv.Get(), taaHist[0].rtv.Get() }; ctx->OMSetRenderTargets(2, r, nullptr); ctx->PSSetShader(psTaa.Get(), nullptr, 0); srvs({ src28.srv.Get(), full28.srv.Get(), src34.srv.Get(), srcDs.srv.Get(), box28.srv.Get() }); ctx->Draw(3, 0); ctx->PSSetShaderResources(0, 5, none); break; }
            case 'g': { ID3D11RenderTargetView* r[5]; for (int i = 0; i < 5; ++i) r[i] = gb[0][i].rtv.Get(); ctx->OMSetRenderTargets(5, r, gbDs[0].dsv.Get()); ctx->OMSetDepthStencilState(depthOn.Get(), 0); ctx->PSSetShader(psGb.Get(), nullptr, 0); srvs({ src28.srv.Get(), src35.srv.Get() }); ctx->Draw(3, 0); ctx->OMSetDepthStencilState(depthOff.Get(), 0); break; }
            case 'G': ctx->ClearDepthStencilView(gbDs[0].dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0); break;
            case 'l': { ID3D11RenderTargetView* r = blend[0].rtv.Get(); ctx->OMSetRenderTargets(1, &r, nullptr); ctx->OMSetBlendState(alpha.Get(), nullptr, ~0u); ctx->PSSetShader(psOne.Get(), nullptr, 0); srvs({ src28.srv.Get() }); for (int i = 0; i < 8; ++i) ctx->Draw(3, 0); ctx->OMSetBlendState(nullptr, nullptr, ~0u); break; }
            }
        }
        for (int rep = 0; rep < repeat && !seq; ++rep) {
        if (!only[0] || strstr(only, "clear")) {
        N11_GpuProfStage("clear");
        ctx->ClearRenderTargetView(clear26.rtv.Get(), grey); ctx->ClearRenderTargetView(clear28.rtv.Get(), grey); ctx->ClearRenderTargetView(clear34.rtv.Get(), grey); ctx->ClearDepthStencilView(clearDs.dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0);
        }
        if (!only[0] || strstr(only, "copy")) {
        N11_GpuProfStage("copy");
        ctx->CopyResource(full26.t.Get(), src26.t.Get()); ctx->CopyResource(full28.t.Get(), src28.t.Get()); ctx->CopyResource(full35.t.Get(), src35.t.Get()); ctx->CopyResource(full34.t.Get(), src34.t.Get()); ctx->CopyResource(fullDs.t.Get(), srcDs.t.Get());
        ctx->CopySubresourceRegion(box26.t.Get(), 0, 0, 0, 0, src26.t.Get(), 0, &box); ctx->CopySubresourceRegion(box28.t.Get(), 0, 0, 0, 0, src28.t.Get(), 0, &box); ctx->CopySubresourceRegion(box35.t.Get(), 0, 0, 0, 0, src35.t.Get(), 0, &box); ctx->CopySubresourceRegion(box34.t.Get(), 0, 0, 0, 0, src34.t.Get(), 0, &box);
        }
        N11_GpuProfStage("draw");
        ctx->OMSetDepthStencilState(depthOff.Get(), 0); ctx->OMSetBlendState(nullptr, nullptr, ~0u);
        for (int v = 0; v < 2 && (!only[0] || strstr(only, "draw")); ++v) {
            view(v);
            ID3D11RenderTargetView* r1 = one[v].rtv.Get(); ctx->OMSetRenderTargets(1, &r1, nullptr); ctx->PSSetShader(psOne.Get(), nullptr, 0); srvs({ src26.srv.Get() }); ctx->Draw(3, 0);
            ID3D11RenderTargetView* r2[2] = { taa[v].rtv.Get(), taaHist[v].rtv.Get() }; ctx->OMSetRenderTargets(2, r2, nullptr); ctx->PSSetShader(psTaa.Get(), nullptr, 0); srvs({ src28.srv.Get(), full28.srv.Get(), src34.srv.Get(), srcDs.srv.Get(), box28.srv.Get() }); ctx->Draw(3, 0);
            ID3D11RenderTargetView* r3 = tap[v].rtv.Get(); ctx->OMSetRenderTargets(1, &r3, nullptr); ctx->PSSetShader(psTap.Get(), nullptr, 0); srvs({ src28.srv.Get() }); ctx->Draw(3, 0);
            ID3D11RenderTargetView* r4[5]; for (int i = 0; i < 5; ++i) r4[i] = gb[v][i].rtv.Get();
            ctx->ClearDepthStencilView(gbDs[v].dsv.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0); ctx->OMSetRenderTargets(5, r4, gbDs[v].dsv.Get()); ctx->OMSetDepthStencilState(depthOn.Get(), 0); ctx->PSSetShader(psGb.Get(), nullptr, 0); srvs({ src28.srv.Get(), src35.srv.Get() }); ctx->Draw(3, 0);
            ctx->OMSetDepthStencilState(depthOff.Get(), 0);
            ID3D11RenderTargetView* r5 = blend[v].rtv.Get(); ctx->OMSetRenderTargets(1, &r5, nullptr); ctx->OMSetBlendState(alpha.Get(), nullptr, ~0u); ctx->PSSetShader(psOne.Get(), nullptr, 0); srvs({ src28.srv.Get() }); for (int i = 0; i < 8; ++i) ctx->Draw(3, 0);
            ctx->OMSetBlendState(nullptr, nullptr, ~0u); ctx->PSSetShaderResources(0, 5, none);
        }
        }
        N11_GpuProfStage("present");
        view(0); ID3D11RenderTargetView* rb = backRtv.Get(); ctx->OMSetRenderTargets(1, &rb, nullptr); ctx->PSSetShader(psOne.Get(), nullptr, 0); srvs({ one[0].srv.Get() }); ctx->Draw(3, 0); ctx->PSSetShaderResources(0, 5, none);
        ID3D11RenderTargetView* nothing = nullptr; ctx->OMSetRenderTargets(1, &nothing, nullptr);
        HR(swap->Present(0, 0)); if (f >= 10) { ++wallFrames; const double now = NowMs(); if (last) each.push_back(now - last); last = now; }
    }
    n11::g_device->immediate->Submit(true); const double wall = NowMs() - wall0;
    std::sort(each.begin(), each.end());
    printf("wall clock: %.3f ms a frame over %d frames (all work submitted and finished), median %.3f ms from present to present; compare with the profile's total above\n", wall / wallFrames, wallFrames, each.empty() ? 0 : each[each.size() / 2]);
    return 0;
}

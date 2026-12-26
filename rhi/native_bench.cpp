// native_bench.cpp: replays a game-like frame on a real Direct3D 11 device and on the n11 device (Direct3D 11 interfaces
// on Direct3D 12, rhi\native\) and reports the CPU time the calling thread spends in the frame's calls.
//
// The frame: about 12,000 DrawIndexed calls over 40 render-target changes (shadow maps, a four-target G-buffer, lit
// passes with and without a read-only depth view, small post passes that sample earlier targets); a few hundred distinct
// shader pairs; 30 blend / depth / rasterizer combinations; two or three constant buffers written with
// Map(WRITE_DISCARD) + memcpy + Unmap before every draw (64 to 1,024 bytes, registers b0-b2 and b12 as the game uses
// them); 2 to 8 resource views and 1 to 4 samplers a draw, changing every few draws; one large vertex buffer and one
// large index buffer used at varying offsets; now and then a dynamic vertex buffer written with Map(NO_OVERWRITE). The
// caller skips binds that would not change anything, as the game does. Targets are small so the GPU is not the limit.
//
// Build (from the repository root, in a VS2022 x64 environment):
//   cl /nologo /std:c++17 /O2 /Zi /MT /EHsc /W3 rhi\native_bench.cpp /Fo"rhi\out\native_bench.obj" /Fd"rhi\out\native_bench_cl.pdb"
//      /Fe"rhi\out\native_bench.exe" /link /DEBUG /INCREMENTAL:NO /OPT:REF /OPT:ICF /PDB:"rhi\out\native_bench.pdb" d3d12.lib dxgi.lib d3d11.lib d3dcompiler.lib dbghelp.lib user32.lib
// Run:  rhi\out\native_bench.exe [--d3d11] [--n11] [--frames N] [--warm N] [--nobreakdown] [--profile] [--salt N] [--cache <file>]
//                                [--packets] [--longruns] [--pworkers a,b,..] [--split N] [--minrun N] [--chunk N]
//   --packets        after the frame above: the packet frame (below), as Direct3D 11 calls on both devices and as draw
//                    packets (rhi\native\f4geo.h) on n11, recorded on the calling thread and on worker threads
//   --pworkers       the worker-thread counts to measure (default 0,2,4,8; 0: packets recorded on the calling thread);
//                    with --profile the last of them is the one sampled
//   --longruns       the packet frame with one technique a pass: 40 runs of 75 to 900 objects instead of 168 of about 70
//   --split, --minrun, --chunk   F4RHI_GEO_SPLIT, F4RHI_GEO_MINRUN, F4RHI_GEO_CHUNK (defaults 192, 128, 256): from which
//                    packet on a run goes to worker threads, how long the last run with the same shaders and targets
//                    must have been for a run to go to them whole, and how many packets go into one list
//   N11_TEST_ADAPTER=<part of an adapter's name> in the environment: both devices on that adapter (default: the first)
// The packet frame: the same passes, draws, materials and meshes, ordered the way the game's geometry passes are: each
// pass is a few techniques (a shader pair set with Direct3D 11 calls, with its constant buffers), each technique a run of
// about 70 objects. An object is what one command of the game's command buffer holds: vertex constants (b2) for every
// object, pixel constants (b2) when the material changes, 2 to 8 textures with samplers, blend / depth / rasterizer state
// and input layout when they change, one vertex buffer and the index buffer at an offset, one DrawIndexed.//   --d3d11 / --n11  only that device (default: both, Direct3D 11 first)
//   --profile        samples the calling thread during the n11 frames and prints where the time goes (by module, by
//                    function of this program, by source line of this program)
//   --salt N         other constants in every shader: shaders no driver cache has seen (first-use cost of pipeline states)
//   --cache <file>   N11_SetPipelineCache(<file>) before the n11 device is created (pipeline states kept on disk)
//
// What is timed: QueryPerformanceCounter around one frame's calls and around the Flush that ends it, on the calling
// thread (for the packet frame also: frames per second when the same frames are submitted without Present and then waited for); Present is timed apart and is not part of the frame figure ("with Present" is the whole loop iteration). The figure given is the median over the measured
// frames. A Direct3D 11 driver may do part of its work on threads of its own: the process's CPU time per frame (all
// threads, Present included) is printed beside it. The per-category breakdown comes from a second set of frames timed
// with the time-stamp counter around every call group, which itself costs some time per call.
#include "native/n11.cpp"
#include <d3dcompiler.h>
#include <dbghelp.h>
#include <psapi.h>
#include <intrin.h>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <thread>
#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dbghelp.lib")
#pragma comment(lib, "user32.lib")

using Microsoft::WRL::ComPtr;
typedef ID3D11Device* D; typedef ID3D11DeviceContext* C;

static void Die(const char* f, ...) { char b[2048]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); printf("FAILED: %s\n", b); exit(1); }
#define HR(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) Die("line %d: %s -> 0x%08lx", __LINE__, #x, (unsigned long)hr_); } while (0)
static double Ms(LONGLONG ticks) { static LARGE_INTEGER f = {}; if (!f.QuadPart) QueryPerformanceFrequency(&f); return ticks * 1000.0 / f.QuadPart; }
static LONGLONG Now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
struct Rng { uint64_t s; uint32_t operator()() { s = s * 6364136223846793005ull + 1442695040888963407ull; return (uint32_t)(s >> 33); } uint32_t operator()(uint32_t n) { return (*this)() % n; } float F() { return ((*this)() & 0xffffff) / 16777216.0f; } };

// =====================================================================================================================
// the frame, described once and replayed on each device
// =====================================================================================================================
enum { kClasses = 5, kVsCount = 20, kPsCount = 160, kMaterials = 400, kMeshes = 640, kTextures = 256, kSamplers = 8, kBlends = 6, kDepths = 5, kRasters = 4, kCombos = 30, kPostTargets = 6 };
static const UINT kCbBytes[kClasses] = { 64, 128, 256, 512, 1024 };
enum PassType { kShadow, kGBuffer, kLit, kPost };
struct VsDesc { int cls[3]; ComPtr<ID3DBlob> code; };
struct PsDesc { int cls[3]; int srvs, samplers; ComPtr<ID3DBlob> code; };
struct Material { int vs, ps, layout, blend, depth, raster, stencilRef, type; D3D11_PRIMITIVE_TOPOLOGY topology; int tex[8], samp[4]; };
struct Mesh { int layout; UINT vbOffset, stride; INT base; UINT ibOffset, start, count; };
struct DrawRec { uint16_t material, mesh; uint8_t dynamic, third; };   // third: a third constant buffer is written before this draw
struct Pass { PassType type; int index; bool clear, readOnlyDepth; std::vector<DrawRec> draws; };
struct Script {
    VsDesc vs[kVsCount]; PsDesc ps[kPsCount]; Material materials[kMaterials]; Mesh meshes[kMeshes]; int combo[kCombos][3];
    std::vector<Pass> passes; std::vector<unsigned char> vb; std::vector<uint16_t> ib; UINT draws = 0, maps = 0, pairs = 0;
};
struct PkRun { int vs, ps; std::vector<DrawRec> draws; };
static std::vector<std::vector<PkRun>> g_pk; static UINT g_pkRuns = 0, g_flatVb[kMeshes], g_flatIb[kMeshes];   // the packet frame: runs of each pass; a mesh's buffer offsets when it is drawn without a base vertex
static Script g; static int g_salt = 0;   // --salt N: other constants in every shader, so no cache anywhere knows them

static ID3DBlob* Compile(const std::string& src, const char* target)
{
    ID3DBlob* code = nullptr; ID3DBlob* err = nullptr;
    if (FAILED(D3DCompile(src.data(), src.size(), nullptr, nullptr, nullptr, "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL1, 0, &code, &err))) Die("shader: %s\n%s", err ? (const char*)err->GetBufferPointer() : "?", src.c_str());
    if (err) err->Release(); return code;
}
static std::string F(const char* f, ...) { char b[8192]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); return b; }
struct VertexA { float p[3], uv[2]; uint32_t col; };                     // layout 0: 24 bytes
struct VertexB { float p[3], uv[2]; uint32_t col; int16_t n[4]; };       // layout 1: 32 bytes

static void BuildScript()
{
    Rng r = { 0x5eed1234abcdull };
    // shaders: constant buffers at b0-b2 (sizes vary) and b12 (frame constants)
    for (int i = 0; i < kVsCount; ++i) {
        VsDesc& v = g.vs[i]; for (int& c : v.cls) c = (int)r(kClasses); int n[3]; for (int k = 0; k < 3; ++k) n[k] = kCbBytes[v.cls[k]] / 16;
        std::string s = F("cbuffer F : register(b12) { float4 f0; float4 f1; };\ncbuffer A : register(b0) { float4 a[%d]; };\ncbuffer B : register(b1) { float4 b[%d]; };\ncbuffer Cc : register(b2) { float4 c[%d]; };\n"
            "struct VI { float3 p : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };\nstruct VO { float4 p : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };\n"
            "VO main(VI i) { VO o; float2 xy = i.p.xy * b[0].xy + b[0].zw + a[%d].xy * %d.0 + c[%d].xy + f0.xy; o.p = float4(xy, i.p.z, 1); o.uv = i.uv + b[%d].zw; o.col = i.col * f1 + %d.0 / 512.0; return o; }\n",
            n[0], n[1], n[2], n[0] - 1, i + 1, n[2] - 1, n[1] - 1, i + g_salt);
        v.code.Attach(Compile(s, "vs_5_0"));
    }
    for (int i = 0; i < kPsCount; ++i) {
        PsDesc& p = g.ps[i]; for (int& c : p.cls) c = (int)r(kClasses); p.srvs = 2 + (int)r(7); p.samplers = 1 + (int)r(4); int n[3]; for (int k = 0; k < 3; ++k) n[k] = kCbBytes[p.cls[k]] / 16;
        std::string s = F("cbuffer F : register(b12) { float4 f0; float4 f1; };\ncbuffer A : register(b0) { float4 a[%d]; };\ncbuffer B : register(b1) { float4 b[%d]; };\ncbuffer Cc : register(b2) { float4 c[%d]; };\n", n[0], n[1], n[2]);
        for (int k = 0; k < p.srvs; ++k) s += F("Texture2D t%d : register(t%d);\n", k, k);
        for (int k = 0; k < p.samplers; ++k) s += F("SamplerState s%d : register(s%d);\n", k, k);
        s += F("struct PO { float4 c0 : SV_Target0; float4 c1 : SV_Target1; float4 c2 : SV_Target2; float4 c3 : SV_Target3; };\nPO main(float4 pos : SV_Position, float2 uv : TEXCOORD0, float4 col : COLOR0) { float4 x = col * %d.0 / 256.0;\n", i + 1 + g_salt);
        for (int k = 0; k < p.srvs; ++k) s += F("x += t%d.Sample(s%d, uv + %d.0 / 64.0) * %d.0 / 16.0;\n", k, k % p.samplers, k, 1 + (i + k) % 7);
        s += F("x *= 1 + a[%d] + b[%d] + c[%d]%s; PO o; o.c0 = x; o.c1 = x.yzwx; o.c2 = x.zwxy; o.c3 = x.wxyz; return o; }\n", n[0] - 1, n[1] - 1, n[2] - 1, (i & 1) ? " + f0" : "");
        p.code.Attach(Compile(s, "ps_5_0"));
    }
    // state combinations
    for (int i = 0; i < kCombos; ++i) { g.combo[i][0] = (int)r(kBlends); g.combo[i][1] = (int)r(kDepths); g.combo[i][2] = (int)r(kRasters); }
    // materials: 40 for shadow maps, 200 for the G-buffer, 110 lit, 50 post
    std::vector<int> ofType[4]; std::vector<UINT64> pairs;
    for (int i = 0; i < kMaterials; ++i) {
        Material& m = g.materials[i]; m.type = i < 40 ? kShadow : i < 240 ? kGBuffer : i < 350 ? kLit : kPost; ofType[m.type].push_back(i);
        m.vs = (int)r(kVsCount); m.ps = (int)r(kPsCount); m.layout = (int)r(2); const int* c = g.combo[r(kCombos)]; m.blend = c[0]; m.depth = c[1]; m.raster = c[2]; m.stencilRef = (int)r(4);
        m.topology = r(16) == 0 ? D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP : D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
        for (int& t : m.tex) t = (int)r(kTextures); for (int& s : m.samp) s = (int)r(kSamplers);
        UINT64 pair = (UINT64)m.vs << 32 | (UINT)m.ps; if (std::find(pairs.begin(), pairs.end(), pair) == pairs.end()) pairs.push_back(pair);
    }
    g.pairs = (UINT)pairs.size();
    // meshes: runs of small quads in one vertex buffer and one index buffer. Even meshes are reached by a buffer offset,
    // odd ones by a base vertex / start index from the offset of the group of eight they are in.
    g.ib = { 0, 1, 2, 2, 1, 3 };   // the quad the dynamic vertex buffer is drawn with
    std::vector<int> meshOf[2]; UINT groupVb = 0, groupVertices = 0;
    for (int i = 0; i < kMeshes; ++i) {
        Mesh& m = g.meshes[i]; m.layout = (i / 8) & 1; m.stride = m.layout ? sizeof(VertexB) : sizeof(VertexA); meshOf[m.layout].push_back(i);
        UINT quads = 1 + r(16), at = (UINT)g.vb.size(); if (i % 8 == 0) { groupVb = at; groupVertices = 0; }
        if (i & 1) { m.vbOffset = groupVb; m.base = (INT)groupVertices; } else { m.vbOffset = at; m.base = 0; }
        if (i & 1) { m.ibOffset = 0; m.start = (UINT)g.ib.size(); } else { m.ibOffset = (UINT)g.ib.size() * 2; m.start = 0; }
        m.count = quads * 6;
        for (UINT q = 0; q < quads; ++q) {
            float cx = r.F() * 1.8f - 0.9f, cy = r.F() * 1.8f - 0.9f, h = 0.01f + r.F() * 0.02f, z = 0.1f + r.F() * 0.8f; uint32_t col = r() | 0xff000000u;
            for (int k = 0; k < 4; ++k) {
                VertexB v = {}; v.p[0] = cx + ((k & 1) ? h : -h); v.p[1] = cy + ((k & 2) ? -h : h); v.p[2] = z; v.uv[0] = (float)(k & 1); v.uv[1] = (float)(k >> 1); v.col = col; v.n[2] = 32767;
                g.vb.insert(g.vb.end(), (unsigned char*)&v, (unsigned char*)&v + m.stride);
            }
            static const uint16_t quad[6] = { 0, 1, 2, 2, 1, 3 }; for (uint16_t k : quad) g.ib.push_back((uint16_t)(q * 4 + k));
        }
        groupVertices += quads * 4;
    }
    // passes: 4 shadow maps, 6 G-buffer, 10 lit, 20 post: 40 target changes, 12,000 draws
    static const struct { PassType type; int count, draws; } plan[4] = { { kShadow, 4, 400 }, { kGBuffer, 6, 900 }, { kLit, 10, 350 }, { kPost, 20, 75 } };
    for (auto& pl : plan) for (int i = 0; i < pl.count; ++i) {
        Pass p; p.type = pl.type; p.index = i; p.clear = pl.type == kShadow || (pl.type == kGBuffer && i == 0) || (pl.type == kLit && i < 2); p.readOnlyDepth = pl.type == kLit && (i & 1);
        int material = 0, left = 0;
        for (int d = 0; d < pl.draws; ++d) {
            if (!left) { material = ofType[pl.type][r((uint32_t)ofType[pl.type].size())]; left = 1 + (int)r(7); }   // a material lasts four draws on average
            --left; DrawRec rec; rec.material = (uint16_t)material; const Material& m = g.materials[material];
            rec.mesh = (uint16_t)meshOf[m.layout][r((uint32_t)meshOf[m.layout].size())]; rec.dynamic = m.layout == 0 && m.topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST && r(48) == 0; rec.third = (uint8_t)(r(2));
            p.draws.push_back(rec); ++g.draws;
        }
        g.passes.push_back(std::move(p));
    }
}

// The packet frame: each pass's draws sorted into its techniques (4 for a shadow map, 12 for the G-buffer, 6 lit, 1 post).
static void BuildPacketScript(bool longRuns)
{
    static const int few[4] = { 4, 12, 6, 1 }, one[4] = { 1, 1, 1, 1 }; const int* techniques = longRuns ? one : few;
    for (int i = 0; i < kMeshes; ++i) { const Mesh& m = g.meshes[i]; g_flatVb[i] = m.vbOffset + (UINT)m.base * m.stride; g_flatIb[i] = m.ibOffset + m.start * 2; }
    for (const Pass& p : g.passes) {
        std::vector<PkRun> runs((size_t)techniques[p.type]);
        for (size_t k = 0; k < runs.size(); ++k) { runs[k].vs = (int)((p.type * 7 + k * 3) % kVsCount); runs[k].ps = (int)((p.type * 40 + k * 13) % kPsCount); }
        for (const DrawRec& d : p.draws) runs[d.material % runs.size()].draws.push_back(d);
        for (auto& r : runs) if (!r.draws.empty()) ++g_pkRuns;
        g_pk.push_back(std::move(runs));
    }
}

// =====================================================================================================================
// one device's objects
// =====================================================================================================================
struct PassTargets { UINT n = 0; ID3D11RenderTargetView* rtv[4] = {}; ID3D11DepthStencilView* dsv = nullptr; float w = 0, h = 0; ID3D11ShaderResourceView* sampled[3] = {}; };
struct Bound {   // what the caller knows to be bound, to skip binds that change nothing
    int vs = -1, ps = -1, layout = -1, blend = -1, depth = -1, stencilRef = -1, raster = -1, topology = -1, material = -1; ID3D11Buffer* cb[2][3] = {}; bool frameCb = false;
    ID3D11ShaderResourceView* srv[8] = {}; UINT srvs = 0; ID3D11SamplerState* samp[4] = {}; UINT samps = 0; ID3D11Buffer* vb = nullptr; UINT vbOffset = ~0u, vbStride = 0; UINT ibOffset = ~0u;
};
struct Scene {
    D dev = nullptr; C ctx = nullptr;
    std::vector<ComPtr<ID3D11VertexShader>> vs; std::vector<ComPtr<ID3D11PixelShader>> ps; ComPtr<ID3D11InputLayout> layout[2];
    ComPtr<ID3D11BlendState> blend[kBlends]; ComPtr<ID3D11DepthStencilState> depth[kDepths]; ComPtr<ID3D11RasterizerState> raster[kRasters]; ComPtr<ID3D11SamplerState> samp[kSamplers];
    std::vector<ComPtr<ID3D11ShaderResourceView>> tex; ComPtr<ID3D11Buffer> cb[2][3][kClasses], frameCb, vb, ib, dynVb; UINT dynAt = 0;
    std::vector<ComPtr<ID3D11Texture2D>> textures; std::vector<ComPtr<ID3D11RenderTargetView>> rtvs; std::vector<ComPtr<ID3D11DepthStencilView>> dsvs; std::vector<ComPtr<ID3D11ShaderResourceView>> srvs;
    std::vector<PassTargets> targets; Bound bound, pk;
};
enum { kDynBytes = 1 << 16 };
static const float kOne[256] = { 1, 1, 0, 0 };   // constants a vertex shader's b1 gets: scale 1, offset 0
static const float kZero[256] = {};
static const float kFrame[8] = { 0, 0, 0, 0, 1, 1, 1, 1 };

static void Discard(C ctx, ID3D11Buffer* b, const void* data, size_t n) { D3D11_MAPPED_SUBRESOURCE m; if (SUCCEEDED(ctx->Map(b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, data, n); ctx->Unmap(b, 0); } }
static ID3D11Texture2D* Tex(Scene& s, UINT w, UINT h, DXGI_FORMAT f, UINT bind, UINT mips = 1, const D3D11_SUBRESOURCE_DATA* init = nullptr)
{
    D3D11_TEXTURE2D_DESC d = {}; d.Width = w; d.Height = h; d.MipLevels = mips; d.ArraySize = 1; d.Format = f; d.SampleDesc.Count = 1; d.BindFlags = bind;
    ComPtr<ID3D11Texture2D> t; HR(s.dev->CreateTexture2D(&d, init, &t)); s.textures.push_back(t); return t.Get();
}
static ID3D11RenderTargetView* Rtv(Scene& s, ID3D11Texture2D* t) { ComPtr<ID3D11RenderTargetView> v; HR(s.dev->CreateRenderTargetView(t, nullptr, &v)); s.rtvs.push_back(v); return v.Get(); }
static ID3D11ShaderResourceView* Srv(Scene& s, ID3D11Texture2D* t, DXGI_FORMAT f = DXGI_FORMAT_UNKNOWN)
{
    D3D11_SHADER_RESOURCE_VIEW_DESC d = {}; d.Format = f; d.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; d.Texture2D.MipLevels = 1;
    ComPtr<ID3D11ShaderResourceView> v; HR(s.dev->CreateShaderResourceView(t, f == DXGI_FORMAT_UNKNOWN ? nullptr : &d, &v)); s.srvs.push_back(v); return v.Get();
}
static ID3D11DepthStencilView* Dsv(Scene& s, ID3D11Texture2D* t, DXGI_FORMAT f, UINT flags = 0)
{
    D3D11_DEPTH_STENCIL_VIEW_DESC d = {}; d.Format = f; d.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D; d.Flags = flags;
    ComPtr<ID3D11DepthStencilView> v; HR(s.dev->CreateDepthStencilView(t, &d, &v)); s.dsvs.push_back(v); return v.Get();
}

static void BuildScene(Scene& s)
{
    D dev = s.dev; Rng r = { 77 };
    for (auto& v : g.vs) { ComPtr<ID3D11VertexShader> x; HR(dev->CreateVertexShader(v.code->GetBufferPointer(), v.code->GetBufferSize(), nullptr, &x)); s.vs.push_back(x); }
    for (auto& p : g.ps) { ComPtr<ID3D11PixelShader> x; HR(dev->CreatePixelShader(p.code->GetBufferPointer(), p.code->GetBufferSize(), nullptr, &x)); s.ps.push_back(x); }
    static const D3D11_INPUT_ELEMENT_DESC la[3] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }, { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 }, { "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
    static const D3D11_INPUT_ELEMENT_DESC lb[4] = { la[0], la[1], la[2], { "NORMAL", 0, DXGI_FORMAT_R16G16B16A16_SNORM, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 } };
    HR(dev->CreateInputLayout(la, 3, g.vs[0].code->GetBufferPointer(), g.vs[0].code->GetBufferSize(), &s.layout[0])); HR(dev->CreateInputLayout(lb, 4, g.vs[0].code->GetBufferPointer(), g.vs[0].code->GetBufferSize(), &s.layout[1]));
    for (int i = 0; i < kBlends; ++i) {
        D3D11_BLEND_DESC d = {}; auto& t = d.RenderTarget[0]; t.RenderTargetWriteMask = i == 4 ? 0 : D3D11_COLOR_WRITE_ENABLE_ALL; t.BlendEnable = i >= 1 && i <= 3 || i == 5;
        t.SrcBlend = i == 1 ? D3D11_BLEND_SRC_ALPHA : i == 3 ? D3D11_BLEND_DEST_COLOR : D3D11_BLEND_ONE; t.DestBlend = i == 1 || i == 5 ? D3D11_BLEND_INV_SRC_ALPHA : i == 2 ? D3D11_BLEND_ONE : D3D11_BLEND_ZERO; t.BlendOp = D3D11_BLEND_OP_ADD;
        t.SrcBlendAlpha = D3D11_BLEND_ONE; t.DestBlendAlpha = i == 2 ? D3D11_BLEND_ONE : D3D11_BLEND_ZERO; t.BlendOpAlpha = D3D11_BLEND_OP_ADD; HR(dev->CreateBlendState(&d, &s.blend[i]));
    }
    for (int i = 0; i < kDepths; ++i) {
        D3D11_DEPTH_STENCIL_DESC d = {}; d.DepthEnable = i != 3; d.DepthWriteMask = i == 0 || i == 4 ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO; d.DepthFunc = i == 0 ? D3D11_COMPARISON_LESS : i == 1 ? D3D11_COMPARISON_LESS_EQUAL : i == 2 ? D3D11_COMPARISON_EQUAL : D3D11_COMPARISON_ALWAYS;
        d.StencilEnable = i == 4; d.StencilReadMask = d.StencilWriteMask = 0xff; d.FrontFace.StencilFailOp = d.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP; d.FrontFace.StencilPassOp = D3D11_STENCIL_OP_REPLACE; d.FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS; d.BackFace = d.FrontFace;
        HR(dev->CreateDepthStencilState(&d, &s.depth[i]));
    }
    for (int i = 0; i < kRasters; ++i) {
        D3D11_RASTERIZER_DESC d = {}; d.FillMode = D3D11_FILL_SOLID; d.CullMode = i == 1 ? D3D11_CULL_FRONT : i == 2 ? D3D11_CULL_NONE : D3D11_CULL_BACK; d.DepthClipEnable = TRUE; if (i == 3) { d.DepthBias = 16; d.SlopeScaledDepthBias = 1.5f; }
        HR(dev->CreateRasterizerState(&d, &s.raster[i]));
    }
    for (int i = 0; i < kSamplers; ++i) {
        D3D11_SAMPLER_DESC d = {}; d.Filter = i & 1 ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : i & 2 ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_MAG_MIP_POINT; d.AddressU = d.AddressV = d.AddressW = i & 4 ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
        d.MaxAnisotropy = 1 + i; d.ComparisonFunc = D3D11_COMPARISON_NEVER; d.MaxLOD = FLT_MAX; HR(dev->CreateSamplerState(&d, &s.samp[i]));
    }
    for (int i = 0; i < kTextures; ++i) {   // 32x32 with a full mip chain
        std::vector<uint32_t> px[6]; D3D11_SUBRESOURCE_DATA init[6];
        for (UINT m = 0; m < 6; ++m) { UINT w = 32 >> m; px[m].resize(w * w); for (auto& p : px[m]) p = r() | 0xff000000u; init[m].pSysMem = px[m].data(); init[m].SysMemPitch = w * 4; init[m].SysMemSlicePitch = 0; }
        ID3D11Texture2D* t = Tex(s, 32, 32, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_SHADER_RESOURCE, 6, init); ComPtr<ID3D11ShaderResourceView> v; HR(dev->CreateShaderResourceView(t, nullptr, &v)); s.tex.push_back(v);
    }
    auto buffer = [&](UINT bytes, D3D11_USAGE usage, UINT bind, const void* init) { D3D11_BUFFER_DESC d = {}; d.ByteWidth = bytes; d.Usage = usage; d.BindFlags = bind; d.CPUAccessFlags = usage == D3D11_USAGE_DYNAMIC ? D3D11_CPU_ACCESS_WRITE : 0; D3D11_SUBRESOURCE_DATA i = { init }; ComPtr<ID3D11Buffer> b; HR(dev->CreateBuffer(&d, init ? &i : nullptr, &b)); return b; };
    for (int st = 0; st < 2; ++st) for (int slot = 0; slot < 3; ++slot) for (int c = 0; c < kClasses; ++c) { s.cb[st][slot][c] = buffer(kCbBytes[c], D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, nullptr); Discard(s.ctx, s.cb[st][slot][c].Get(), st == 0 && slot == 1 ? kOne : kZero, kCbBytes[c]); }
    s.frameCb = buffer(32, D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, nullptr); Discard(s.ctx, s.frameCb.Get(), kFrame, 32);
    s.vb = buffer((UINT)g.vb.size(), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, g.vb.data()); s.ib = buffer((UINT)g.ib.size() * 2, D3D11_USAGE_DEFAULT, D3D11_BIND_INDEX_BUFFER, g.ib.data());
    s.dynVb = buffer(kDynBytes, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, nullptr);
    // targets
    const UINT both = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, depthBind = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    ID3D11DepthStencilView* shadow[2]; for (auto& x : shadow) x = Dsv(s, Tex(s, 256, 256, DXGI_FORMAT_R32_TYPELESS, depthBind), DXGI_FORMAT_D32_FLOAT);
    static const DXGI_FORMAT gf[4] = { DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R11G11B10_FLOAT };
    ID3D11RenderTargetView* gb[4]; ID3D11ShaderResourceView* sampled[6]; for (int i = 0; i < 4; ++i) { ID3D11Texture2D* t = Tex(s, 128, 128, gf[i], both); gb[i] = Rtv(s, t); sampled[i] = Srv(s, t); }
    ID3D11Texture2D* depth = Tex(s, 128, 128, DXGI_FORMAT_R24G8_TYPELESS, depthBind); ID3D11DepthStencilView* dsv = Dsv(s, depth, DXGI_FORMAT_D24_UNORM_S8_UINT), *dsvRead = Dsv(s, depth, DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_DSV_READ_ONLY_DEPTH | D3D11_DSV_READ_ONLY_STENCIL);
    ID3D11ShaderResourceView* depthSrv = Srv(s, depth, DXGI_FORMAT_R24_UNORM_X8_TYPELESS);
    ID3D11RenderTargetView* hdr[2]; for (int i = 0; i < 2; ++i) { ID3D11Texture2D* t = Tex(s, 128, 128, DXGI_FORMAT_R16G16B16A16_FLOAT, both); hdr[i] = Rtv(s, t); sampled[4 + i] = Srv(s, t); }
    ID3D11RenderTargetView* post[kPostTargets]; ID3D11ShaderResourceView* postSrv[kPostTargets]; for (int i = 0; i < kPostTargets; ++i) { ID3D11Texture2D* t = Tex(s, 64, 64, DXGI_FORMAT_R8G8B8A8_UNORM, both); post[i] = Rtv(s, t); postSrv[i] = Srv(s, t); }
    for (const Pass& p : g.passes) {
        PassTargets t;
        switch (p.type) {
        case kShadow: t.dsv = shadow[p.index & 1]; t.w = t.h = 256; break;
        case kGBuffer: t.n = 4; for (int i = 0; i < 4; ++i) t.rtv[i] = gb[i]; t.dsv = dsv; t.w = t.h = 128; break;
        case kLit: t.n = 1; t.rtv[0] = hdr[p.index & 1]; t.dsv = p.readOnlyDepth ? dsvRead : dsv; t.w = t.h = 128; break;
        case kPost: t.n = 1; t.rtv[0] = post[p.index % kPostTargets]; t.w = t.h = 64; t.sampled[0] = sampled[p.index % 6]; t.sampled[1] = postSrv[(p.index + kPostTargets - 1) % kPostTargets]; t.sampled[2] = depthSrv; break;
        }
        s.targets.push_back(t);
    }
}

// =====================================================================================================================
// one frame
// =====================================================================================================================
enum Category { kCatMap, kCatShader, kCatState, kCatResources, kCatGeometry, kCatTargets, kCatDraw, kCatFlush, kCategories };
static const char* kCategoryName[kCategories] = { "Map + memcpy + Unmap", "shaders, layout, topology", "blend / depth / raster state", "views, samplers, constant-buffer binds", "vertex / index buffer binds", "targets, viewport, clears", "DrawIndexed", "Flush" };
#define TC(cat, ...) do { if (Timed) { UINT64 t_ = __rdtsc(); __VA_ARGS__; acc[cat] += __rdtsc() - t_; } else { __VA_ARGS__; } } while (0)

template <bool Timed> static void Frame(Scene& s, UINT64* acc)
{
    C ctx = s.ctx; Bound& b = s.bound; static const float black[4] = {};
    for (size_t pi = 0; pi < g.passes.size(); ++pi) {
        const Pass& p = g.passes[pi]; const PassTargets& t = s.targets[pi];
        TC(kCatTargets, {
            ctx->OMSetRenderTargets(t.n, t.n ? t.rtv : nullptr, t.dsv); D3D11_VIEWPORT v = { 0, 0, t.w, t.h, 0, 1 }; ctx->RSSetViewports(1, &v);
            if (p.clear) { for (UINT i = 0; i < t.n; ++i) ctx->ClearRenderTargetView(t.rtv[i], black); if (t.dsv && !p.readOnlyDepth) ctx->ClearDepthStencilView(t.dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0); }
        });
        b.material = -1; b.srvs = 0;   // new targets: Direct3D 11 may have taken views out of their slots
        TC(kCatMap, Discard(ctx, s.frameCb.Get(), kFrame, sizeof kFrame));
        if (!b.frameCb) { b.frameCb = true; ID3D11Buffer* f = s.frameCb.Get(); ctx->VSSetConstantBuffers(12, 1, &f); ctx->PSSetConstantBuffers(12, 1, &f); }
        for (const DrawRec& d : p.draws) {
            const Material& m = g.materials[d.material]; const VsDesc& vs = g.vs[m.vs]; const PsDesc& ps = g.ps[m.ps];
            if (d.material != b.material) {
                b.material = d.material;
                TC(kCatShader, {
                    if (b.vs != m.vs) { b.vs = m.vs; ctx->VSSetShader(s.vs[m.vs].Get(), nullptr, 0); }
                    if (b.ps != m.ps) { b.ps = m.ps; ctx->PSSetShader(s.ps[m.ps].Get(), nullptr, 0); }
                    if (b.layout != m.layout) { b.layout = m.layout; ctx->IASetInputLayout(s.layout[m.layout].Get()); }
                    if (b.topology != (int)m.topology) { b.topology = (int)m.topology; ctx->IASetPrimitiveTopology(m.topology); }
                });
                TC(kCatState, {
                    if (b.blend != m.blend) { b.blend = m.blend; ctx->OMSetBlendState(s.blend[m.blend].Get(), nullptr, 0xffffffffu); }
                    if (b.depth != m.depth || b.stencilRef != m.stencilRef) { b.depth = m.depth; b.stencilRef = m.stencilRef; ctx->OMSetDepthStencilState(s.depth[m.depth].Get(), (UINT)m.stencilRef); }
                    if (b.raster != m.raster) { b.raster = m.raster; ctx->RSSetState(s.raster[m.raster].Get()); }
                });
                TC(kCatResources, {
                    for (UINT i = 0; i < 3; ++i) {
                        ID3D11Buffer* x = s.cb[0][i][vs.cls[i]].Get(); if (b.cb[0][i] != x) { b.cb[0][i] = x; ctx->VSSetConstantBuffers(i, 1, &x); }
                        x = s.cb[1][i][ps.cls[i]].Get(); if (b.cb[1][i] != x) { b.cb[1][i] = x; ctx->PSSetConstantBuffers(i, 1, &x); }
                    }
                    ID3D11ShaderResourceView* v[8]; UINT n = (UINT)ps.srvs; for (UINT i = 0; i < n; ++i) v[i] = i < 3 && t.sampled[i] ? t.sampled[i] : s.tex[m.tex[i]].Get();
                    if (n != b.srvs || memcmp(v, b.srv, n * sizeof v[0])) { memcpy(b.srv, v, n * sizeof v[0]); b.srvs = n; ctx->PSSetShaderResources(0, n, v); }
                    ID3D11SamplerState* sm[4]; n = (UINT)ps.samplers; for (UINT i = 0; i < n; ++i) sm[i] = s.samp[m.samp[i]].Get();
                    if (n != b.samps || memcmp(sm, b.samp, n * sizeof sm[0])) { memcpy(b.samp, sm, n * sizeof sm[0]); b.samps = n; ctx->PSSetSamplers(0, n, sm); }
                });
                TC(kCatMap, Discard(ctx, b.cb[1][0], kZero, kCbBytes[ps.cls[0]]));   // the material's constants
            }
            TC(kCatMap, {
                Discard(ctx, b.cb[0][1], kOne, kCbBytes[vs.cls[1]]); Discard(ctx, b.cb[1][1], kZero, kCbBytes[ps.cls[1]]);
                if (d.third) Discard(ctx, b.cb[0][2], kZero, kCbBytes[vs.cls[2]]);
            });
            if (d.dynamic) {
                UINT base = 0;
                TC(kCatMap, {
                    D3D11_MAPPED_SUBRESOURCE map; bool wrap = s.dynAt + 4 * sizeof(VertexA) > kDynBytes; if (wrap) s.dynAt = 0;
                    if (SUCCEEDED(ctx->Map(s.dynVb.Get(), 0, wrap ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0, &map))) {
                        VertexA* v = (VertexA*)((unsigned char*)map.pData + s.dynAt); float cx = (float)(s.dynAt & 255) / 160.0f - 0.8f;
                        for (int k = 0; k < 4; ++k) { v[k].p[0] = cx + ((k & 1) ? 0.02f : -0.02f); v[k].p[1] = (k & 2) ? -0.02f : 0.02f; v[k].p[2] = 0.5f; v[k].uv[0] = (float)(k & 1); v[k].uv[1] = (float)(k >> 1); v[k].col = 0xffffffffu; }
                        ctx->Unmap(s.dynVb.Get(), 0);
                    }
                    base = s.dynAt / sizeof(VertexA); s.dynAt += 4 * sizeof(VertexA);
                });
                TC(kCatGeometry, {
                    if (b.vb != s.dynVb.Get() || b.vbOffset != 0) { b.vb = s.dynVb.Get(); b.vbOffset = 0; b.vbStride = sizeof(VertexA); ID3D11Buffer* x = b.vb; ctx->IASetVertexBuffers(0, 1, &x, &b.vbStride, &b.vbOffset); }
                    if (b.ibOffset != 0) { b.ibOffset = 0; ctx->IASetIndexBuffer(s.ib.Get(), DXGI_FORMAT_R16_UINT, 0); }
                });
                TC(kCatDraw, ctx->DrawIndexed(6, 0, (INT)base));
            } else {
                const Mesh& mesh = g.meshes[d.mesh];
                TC(kCatGeometry, {
                    if (b.vb != s.vb.Get() || b.vbOffset != mesh.vbOffset || b.vbStride != mesh.stride) { b.vb = s.vb.Get(); b.vbOffset = mesh.vbOffset; b.vbStride = mesh.stride; ID3D11Buffer* x = b.vb; ctx->IASetVertexBuffers(0, 1, &x, &b.vbStride, &b.vbOffset); }
                    if (b.ibOffset != mesh.ibOffset) { b.ibOffset = mesh.ibOffset; ctx->IASetIndexBuffer(s.ib.Get(), DXGI_FORMAT_R16_UINT, mesh.ibOffset); }
                });
                TC(kCatDraw, ctx->DrawIndexed(mesh.count, mesh.start, mesh.base));
            }
        }
    }
}

// The packet frame. Packets false: every object as the Direct3D 11 calls the game's command-buffer loop makes for it
// (Renderer::ProcessCommandBuffer). Packets true: one F4GeoDraw per object between N11_GeoBegin and N11_GeoEnd.
template <bool Packets> static void PacketFrame(Scene& s)
{
    C ctx = s.ctx; Bound& b = s.pk; static const float black[4] = {};
    for (size_t pi = 0; pi < g.passes.size(); ++pi) {
        const Pass& p = g.passes[pi]; const PassTargets& t = s.targets[pi];
        ctx->OMSetRenderTargets(t.n, t.n ? t.rtv : nullptr, t.dsv); D3D11_VIEWPORT vp = { 0, 0, t.w, t.h, 0, 1 }; ctx->RSSetViewports(1, &vp);
        if (p.clear) { for (UINT i = 0; i < t.n; ++i) ctx->ClearRenderTargetView(t.rtv[i], black); if (t.dsv && !p.readOnlyDepth) ctx->ClearDepthStencilView(t.dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0); }
        Discard(ctx, s.frameCb.Get(), kFrame, sizeof kFrame);
        if (!b.frameCb) { b.frameCb = true; ID3D11Buffer* f = s.frameCb.Get(); ctx->VSSetConstantBuffers(12, 1, &f); ctx->PSSetConstantBuffers(12, 1, &f); }
        for (const PkRun& run : g_pk[pi]) {
            if (run.draws.empty()) continue;
            // the technique, with Direct3D 11 calls either way
            const VsDesc& vs = g.vs[run.vs]; const PsDesc& ps = g.ps[run.ps];
            if (b.vs != run.vs) { b.vs = run.vs; ctx->VSSetShader(s.vs[run.vs].Get(), nullptr, 0); }
            if (b.ps != run.ps) { b.ps = run.ps; ctx->PSSetShader(s.ps[run.ps].Get(), nullptr, 0); }
            if (b.topology != (int)D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) { b.topology = (int)D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); }
            for (UINT i = 0; i < 3; ++i) {
                ID3D11Buffer* x = s.cb[0][i][vs.cls[i]].Get(); if (b.cb[0][i] != x) { b.cb[0][i] = x; ctx->VSSetConstantBuffers(i, 1, &x); }
                x = s.cb[1][i][ps.cls[i]].Get(); if (b.cb[1][i] != x) { b.cb[1][i] = x; ctx->PSSetConstantBuffers(i, 1, &x); }
            }
            Discard(ctx, b.cb[0][0], kZero, kCbBytes[vs.cls[0]]); Discard(ctx, b.cb[0][1], kOne, kCbBytes[vs.cls[1]]); Discard(ctx, b.cb[1][0], kZero, kCbBytes[ps.cls[0]]); Discard(ctx, b.cb[1][1], kZero, kCbBytes[ps.cls[1]]);
            const UINT textures = (UINT)ps.srvs, vsBytes = kCbBytes[vs.cls[2]], psBytes = kCbBytes[ps.cls[2]]; int material = -1; bool packets = false;
            if (Packets) { F4GeoRun r = { 1, 1, ctx, nullptr }; packets = N11_GeoBegin(&r) != 0; }
            for (const DrawRec& d : run.draws) {
                const Material& m = g.materials[d.material]; const Mesh& mesh = g.meshes[d.mesh]; const bool newMaterial = d.material != material; material = d.material;
                if (packets) {
                    F4GeoDraw k; memset(&k, 0, offsetof(F4GeoDraw, res));
                    k.vsGeom = kZero; k.vsGeomBytes = vsBytes; if (newMaterial) { k.psGeomData = kZero; k.psGeomBytes = psBytes; }
                    for (UINT i = 0; i < textures; ++i) { k.tex[i].srv = i < 3 && t.sampled[i] ? t.sampled[i] : s.tex[m.tex[i]].Get(); k.tex[i].sampler = s.samp[m.samp[i & 3]].Get(); k.tex[i].slot = i; }
                    k.texCount = textures;
                    if (b.blend != m.blend) { b.blend = m.blend; k.blend = s.blend[m.blend].Get(); k.set |= F4GEO_SET_BLEND; }
                    if (b.depth != m.depth || b.stencilRef != m.stencilRef) { b.depth = m.depth; b.stencilRef = m.stencilRef; k.depthStencil = s.depth[m.depth].Get(); k.stencilRef = (UINT)m.stencilRef; k.set |= F4GEO_SET_DEPTH; }
                    if (b.raster != m.raster) { b.raster = m.raster; k.raster = s.raster[m.raster].Get(); k.set |= F4GEO_SET_RASTER; }
                    if (b.layout != m.layout) { b.layout = m.layout; k.inputLayout = s.layout[m.layout].Get(); k.set |= F4GEO_SET_LAYOUT; }
                    k.vb0 = s.vb.Get(); k.vbOffset0 = g_flatVb[d.mesh]; k.vbStride0 = mesh.stride;
                    k.ib = s.ib.Get(); k.ibFormat = DXGI_FORMAT_R16_UINT; k.ibOffset = g_flatIb[d.mesh]; k.set |= F4GEO_SET_IB;
                    const unsigned count = mesh.count; k.drawCount = 1; k.indexCount = &count;
                    N11_GeoDraw(&k);
                    continue;
                }
                Discard(ctx, b.cb[0][2], kZero, vsBytes); if (newMaterial) Discard(ctx, b.cb[1][2], kZero, psBytes);
                for (UINT i = 0; i < textures; ++i) {
                    ID3D11ShaderResourceView* v = i < 3 && t.sampled[i] ? t.sampled[i] : s.tex[m.tex[i]].Get(); ctx->PSSetShaderResources(i, 1, &v);
                    ID3D11SamplerState* x = s.samp[m.samp[i & 3]].Get(); if (b.samp[i] != x) { b.samp[i] = x; ctx->PSSetSamplers(i, 1, &x); }
                }
                if (b.blend != m.blend) { b.blend = m.blend; ctx->OMSetBlendState(s.blend[m.blend].Get(), nullptr, 0xffffffffu); }
                if (b.depth != m.depth || b.stencilRef != m.stencilRef) { b.depth = m.depth; b.stencilRef = m.stencilRef; ctx->OMSetDepthStencilState(s.depth[m.depth].Get(), (UINT)m.stencilRef); }
                if (b.raster != m.raster) { b.raster = m.raster; ctx->RSSetState(s.raster[m.raster].Get()); }
                ID3D11Buffer* vb = s.vb.Get(); ctx->IASetVertexBuffers(0, 1, &vb, &mesh.stride, &g_flatVb[d.mesh]);
                if (b.layout != m.layout) { b.layout = m.layout; ctx->IASetInputLayout(s.layout[m.layout].Get()); }
                ctx->IASetIndexBuffer(s.ib.Get(), DXGI_FORMAT_R16_UINT, g_flatIb[d.mesh]);
                ctx->DrawIndexed(mesh.count, 0, 0);
            }
            if (packets) { N11_GeoEnd(); for (auto& x : b.samp) x = nullptr; }   // (the packets set samplers this caller did not note)
        }
    }
}

// =====================================================================================================================
// sampling profiler: where the calling thread is while the n11 frames run
// =====================================================================================================================
enum { kStack = 20 };
struct Sample { DWORD64 pc[kStack]; };
static std::vector<Sample> g_samples; static std::atomic<size_t> g_sampleCount{ 0 }; static std::atomic<bool> g_sampling{ false };
static void Capture(HANDLE thread, Sample* out)   // no allocation in here: the suspended thread may hold the heap lock
{
    memset(out, 0, sizeof *out); if (SuspendThread(thread) == (DWORD)-1) return;
    CONTEXT c; c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (GetThreadContext(thread, &c)) {
        __try {
            for (int i = 0; i < kStack && c.Rip; ++i) {
                out->pc[i] = c.Rip; DWORD64 base = 0; PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
                if (!fn) { c.Rip = *(DWORD64*)c.Rsp; c.Rsp += 8; }
                else { void* handler; DWORD64 frame; RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fn, &c, &handler, &frame, nullptr); }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
    ResumeThread(thread);
}
static DWORD WINAPI SamplerThread(void* p)
{
    HANDLE thread = (HANDLE)p; SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    LONGLONG next = Now(); LARGE_INTEGER f; QueryPerformanceFrequency(&f); const LONGLONG step = f.QuadPart / 4000;
    while (g_sampling) {
        while (Now() < next) YieldProcessor();
        next += step; size_t i = g_sampleCount.load(); if (i >= g_samples.size()) break;
        Capture(thread, &g_samples[i]); g_sampleCount = i + 1;
    }
    return 0;
}
static void PrintProfile()
{
    HANDLE proc = GetCurrentProcess(); SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS); SymInitialize(proc, nullptr, TRUE);
    MODULEINFO self = {}; GetModuleInformation(proc, GetModuleHandleA(nullptr), &self, sizeof self); const DWORD64 lo = (DWORD64)self.lpBaseOfDll, hi = lo + self.SizeOfImage;
    std::map<std::string, size_t> byModule, byFunction, byLine, bySelf, byCallee; const size_t n = g_sampleCount; size_t used = 0;
    auto moduleOf = [&](DWORD64 pc) { HMODULE m = nullptr; char name[MAX_PATH] = "(no module)"; if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)pc, &m) && m) GetModuleBaseNameA(proc, m, name, MAX_PATH); return std::string(name); };
    auto symbolOf = [&](DWORD64 pc) { char buf[sizeof(SYMBOL_INFO) + 512]; SYMBOL_INFO* si = (SYMBOL_INFO*)buf; si->SizeOfStruct = sizeof(SYMBOL_INFO); si->MaxNameLen = 511; DWORD64 d = 0; return SymFromAddr(proc, pc, &d, si) ? std::string(si->Name) : std::string("?"); };
    for (size_t i = 0; i < n; ++i) {
        const Sample& s = g_samples[i]; if (!s.pc[0]) continue;
        int own = -1, frame = -1; for (int k = 0; k < kStack && s.pc[k]; ++k) if (s.pc[k] >= lo && s.pc[k] < hi) { own = k; break; }
        if (own < 0) continue;   // not under this program's code (never seen for the calling thread)
        for (int k = own; k < kStack && s.pc[k]; ++k) if (symbolOf(s.pc[k] - (k ? 1 : 0)).find("Frame<") != std::string::npos) { frame = k; break; }
        if (frame < 0) continue;   // outside the frame's calls (Present, the message pump)
        ++used; std::string leafModule = moduleOf(s.pc[0]); ++byModule[leafModule];
        DWORD64 pc = s.pc[own] - (own ? 1 : 0); std::string fn = symbolOf(pc); ++byFunction[fn]; if (own == 0) ++bySelf[fn];
        IMAGEHLP_LINE64 line = {}; line.SizeOfStruct = sizeof line; DWORD disp = 0; std::string where = "?";
        if (SymGetLineFromAddr64(proc, pc, &disp, &line)) { const char* file = strrchr(line.FileName, '\\'); where = F("%s:%lu", file ? file + 1 : line.FileName, line.LineNumber); }
        ++byLine[where + (own ? "  -> " + leafModule : "")];
        if (own) ++byCallee[where + "  -> " + moduleOf(s.pc[own - 1]) + "!" + symbolOf(s.pc[own - 1])];
    }
    auto print = [&](const char* title, std::map<std::string, size_t>& m, size_t top) {
        std::vector<std::pair<size_t, std::string>> v; for (auto& e : m) v.push_back({ e.second, e.first }); std::sort(v.rbegin(), v.rend());
        printf("\n  %s\n", title); for (size_t i = 0; i < v.size() && i < top; ++i) printf("    %5.1f%%  %s\n", 100.0 * v[i].first / (used ? used : 1), v[i].second.c_str());
    };
    printf("\nprofile: %zu samples inside the frame's calls (of %zu taken)\n", used, n);
    print("by the module the thread was in", byModule, 12);
    print("by function of this program (with everything it called outside this program)", byFunction, 25);
    print("by function of this program, own code only", bySelf, 25);
    print("by source line of this program (\"-> module\": inside a call made from that line)", byLine, 45);
    print("by call out of this program (line -> function entered)", byCallee, 30);
}

// =====================================================================================================================
// running it
// =====================================================================================================================
static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) { return DefWindowProcA(h, m, w, l); }
static HWND MakeWindow(const char* title, int x)
{
    static bool reg = false; if (!reg) { WNDCLASSA wc = {}; wc.lpfnWndProc = WndProc; wc.hInstance = GetModuleHandleA(nullptr); wc.lpszClassName = "n11bench"; RegisterClassA(&wc); reg = true; }
    RECT r = { 0, 0, 320, 240 }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND h = CreateWindowA("n11bench", title, WS_OVERLAPPEDWINDOW, x, 60, r.right - r.left, r.bottom - r.top, nullptr, nullptr, GetModuleHandleA(nullptr), nullptr); ShowWindow(h, SW_SHOWNOACTIVATE); return h;
}
static DXGI_SWAP_CHAIN_DESC SwapDesc(HWND h)
{   // as the game asks for it
    DXGI_SWAP_CHAIN_DESC d = {}; d.BufferDesc.Width = 320; d.BufferDesc.Height = 240; d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.BufferDesc.RefreshRate.Numerator = 60; d.BufferDesc.RefreshRate.Denominator = 1; d.SampleDesc.Count = 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT | DXGI_USAGE_SHADER_INPUT | DXGI_USAGE_UNORDERED_ACCESS; d.BufferCount = 2; d.OutputWindow = h; d.Windowed = TRUE; d.SwapEffect = DXGI_SWAP_EFFECT_DISCARD; d.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH; return d;
}
static void Pump() { MSG m; while (PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); } }
static double Median(std::vector<double> v) { if (v.empty()) return 0; std::sort(v.begin(), v.end()); return v[v.size() / 2]; }
static double Quantile(std::vector<double> v, double q) { if (v.empty()) return 0; std::sort(v.begin(), v.end()); return v[(size_t)(q * (v.size() - 1))]; }
static double CpuMs() { FILETIME c, e, k, u; GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u); return ((((UINT64)k.dwHighDateTime << 32) | k.dwLowDateTime) + (((UINT64)u.dwHighDateTime << 32) | u.dwLowDateTime)) / 10000.0; }

struct Options { int frames = 300, warm = 40; bool breakdown = true, profile = false, packets = false; const wchar_t* cache = nullptr; std::vector<int> workers = { 0, 2, 4, 8 }; int split = -1, chunk = -1, minRun = -1; bool longRuns = false; };
struct Result { double frame = 0, calls = 0, flush = 0, present = 0, whole = 0, p10 = 0, p90 = 0, cpu = 0, first = 0, warm = 0; };

// The packet frame, measured one way: workers < 0: as Direct3D 11 calls; otherwise as packets with that many worker threads.
struct PacketResult { double frame = 0, whole = 0, fps = 0; };
static PacketResult RunPacketFrame(const char* name, Scene& s, IDXGISwapChain* swap, const Options& o, int workers, bool sample)
{
    C ctx = s.ctx; ctx->ClearState(); ctx->Flush(); s.pk = Bound();
    const bool packets = workers >= 0; if (packets) N11_GeoWorkers(workers, o.split, o.chunk, o.minRun);
    std::vector<double> frame, calls, flush, present, whole;
    auto one = [&](bool record) {
        Pump(); LONGLONG t0 = Now(); if (packets) PacketFrame<true>(s); else PacketFrame<false>(s); LONGLONG t1 = Now(); ctx->Flush(); LONGLONG t2 = Now(); swap->Present(0, 0); LONGLONG t3 = Now();
        if (record) { frame.push_back(Ms(t2 - t0)); calls.push_back(Ms(t1 - t0)); flush.push_back(Ms(t2 - t1)); present.push_back(Ms(t3 - t2)); whole.push_back(Ms(t3 - t0)); }
    };
    for (int i = 0; i < o.warm; ++i) one(false);
    unsigned long long w0[7] = {}, w1[7] = {}, g0[4] = {}, g1[4] = {}; if (packets) { N11_GeoWorkerStats(w0); N11_GeoStats(g0); }
    HANDLE sampler = nullptr, self = nullptr;
    if (sample) { g_samples.assign(400000, Sample()); g_sampleCount = 0; g_sampling = true; DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self, 0, FALSE, DUPLICATE_SAME_ACCESS); sampler = CreateThread(nullptr, 0, SamplerThread, self, 0, nullptr); }
    const double cpu0 = CpuMs(); const LONGLONG q0 = Now(); for (int i = 0; i < o.frames; ++i) one(true); const double wall = Ms(Now() - q0), cpu = (CpuMs() - cpu0) / o.frames;
    if (sampler) { g_sampling = false; WaitForSingleObject(sampler, INFINITE); CloseHandle(sampler); CloseHandle(self); }
    if (packets) { N11_GeoWorkerStats(w1); N11_GeoStats(g1); }
    // throughput: the same number of frames again without Present (which waits for the display here), then until the GPU has done them all
    double through = 0;
    {
        D3D11_QUERY_DESC qd = { D3D11_QUERY_EVENT, 0 }; ComPtr<ID3D11Query> q; HR(s.dev->CreateQuery(&qd, &q));
        auto drain = [&] { ctx->End(q.Get()); BOOL done = FALSE; while (ctx->GetData(q.Get(), &done, sizeof done, 0) != S_OK) YieldProcessor(); };
        drain(); const LONGLONG t0 = Now(); for (int i = 0; i < o.frames; ++i) { if (packets) PacketFrame<true>(s); else PacketFrame<false>(s); ctx->Flush(); } drain(); through = 1000.0 * o.frames / Ms(Now() - t0);
    }
    PacketResult r; r.frame = Median(frame); r.whole = Median(whole); r.fps = through; (void)wall;
    printf("  %-26s calling thread %7.3f ms median [10%% %.3f, 90%% %.3f] (calls %.3f, Flush %.3f)   Present %.3f, whole loop %.3f ms   without Present %.0f frames/s   process CPU %.2f ms/frame%s\n",
           name, r.frame, Quantile(frame, 0.1), Quantile(frame, 0.9), Median(calls), Median(flush), Median(present), r.whole, r.fps, cpu, sampler ? " (while sampled)" : "");
    if (packets) {
        const double n = o.frames;
        printf("  %-26s per frame: %.0f runs, %.0f packets, %.0f of them to %.1f chunks (%.1f recorded by the calling thread while it waited), %.1f lists closed for chunks, %.1f interruptions\n", "",
               (g1[0] - g0[0]) / n, (g1[1] - g0[1]) / n, (w1[0] - w0[0]) / n, (w1[1] - w0[1]) / n, (w1[2] - w0[2]) / n, (w1[3] - w0[3]) / n, (w1[4] - w0[4]) / n);
        N11_GeoWorkers(0, -1, -1, -1);
    }
    return r;
}
static void RunPackets(Scene& s, IDXGISwapChain* swap, const Options& o, bool isN11)
{
    printf("\n  the packet frame: %u draws in %zu passes and %u runs\n", g.draws, g.passes.size(), g_pkRuns);
    const PacketResult calls = RunPacketFrame(isN11 ? "n11, Direct3D 11 calls" : "d3d11, Direct3D 11 calls", s, swap, o, -1, false);
    if (!isN11) return;
    for (size_t i = 0; i < o.workers.size(); ++i) {
        const int w = o.workers[i]; std::string name = w ? F("n11, packets, %d workers", w) : std::string("n11, packets, inline");
        const PacketResult r = RunPacketFrame(name.c_str(), s, swap, o, w, o.profile && i + 1 == o.workers.size());
        printf("  %-26s against calls: calling thread x%.2f, frames/s without Present x%.2f\n", "", r.frame / calls.frame, r.fps / calls.fps);
    }
}

static Result Run(const char* name, D dev, C ctx, IDXGISwapChain* swap, const Options& o, bool isN11)
{
    Scene s; s.dev = dev; s.ctx = ctx; BuildScene(s); ctx->Flush();
    Result res; std::vector<double> frame, calls, flush, present, whole; UINT64 acc[kCategories] = {};
    auto one = [&](bool record) {
        Pump(); LONGLONG t0 = Now(); Frame<false>(s, acc); LONGLONG t1 = Now(); ctx->Flush(); LONGLONG t2 = Now(); swap->Present(0, 0); LONGLONG t3 = Now();
        if (record) { frame.push_back(Ms(t2 - t0)); calls.push_back(Ms(t1 - t0)); flush.push_back(Ms(t2 - t1)); present.push_back(Ms(t3 - t2)); whole.push_back(Ms(t3 - t0)); }
        return Ms(t3 - t0);
    };
    LONGLONG w0 = Now(); res.first = one(false); for (int i = 1; i < o.warm; ++i) one(false); res.warm = Ms(Now() - w0);
    HANDLE sampler = nullptr, self = nullptr;
    if (o.profile && isN11 && !o.packets) { g_samples.resize(400000); g_sampleCount = 0; g_sampling = true; DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self, 0, FALSE, DUPLICATE_SAME_ACCESS); sampler = CreateThread(nullptr, 0, SamplerThread, self, 0, nullptr); }
    double cpu0 = CpuMs(); for (int i = 0; i < o.frames; ++i) one(true); res.cpu = (CpuMs() - cpu0) / o.frames;
    if (sampler) { g_sampling = false; WaitForSingleObject(sampler, INFINITE); CloseHandle(sampler); CloseHandle(self); }
    res.frame = Median(frame); res.calls = Median(calls); res.flush = Median(flush); res.present = Median(present); res.whole = Median(whole); res.p10 = Quantile(frame, 0.1); res.p90 = Quantile(frame, 0.9);
    printf("%-6s frame (calls + Flush) %7.3f ms median   [10%% %.3f, 90%% %.3f]   calls %.3f  Flush %.3f  Present %.3f   with Present %.3f   process CPU %.2f ms/frame%s\n", name, res.frame, res.p10, res.p90, res.calls, res.flush, res.present, res.whole, res.cpu, sampler ? " (while sampled)" : "");
    printf("       first frame %.1f ms, the %d warm-up frames %.1f ms\n", res.first, o.warm, res.warm);
    if (o.breakdown) {
        const int n = o.frames < 100 ? o.frames : 100; memset(acc, 0, sizeof acc); UINT64 tsc0 = __rdtsc(); LONGLONG q0 = Now(); std::vector<double> timed;
        for (int i = 0; i < n; ++i) { Pump(); LONGLONG t0 = Now(); Frame<true>(s, acc); UINT64 t = __rdtsc(); ctx->Flush(); acc[kCatFlush] += __rdtsc() - t; timed.push_back(Ms(Now() - t0)); swap->Present(0, 0); }
        const double msPerTick = Ms(Now() - q0) / (double)(__rdtsc() - tsc0); double sum = 0;
        printf("       by call group, ms per frame (%d frames timed call by call; such a frame takes %.3f ms):\n", n, Median(timed));
        for (int c = 0; c < kCategories; ++c) { double ms = acc[c] * msPerTick / n; sum += ms; printf("         %7.3f  %s\n", ms, kCategoryName[c]); }
        printf("         %7.3f  sum\n", sum);
    }
    if (o.packets) RunPackets(s, swap, o, isN11);
    ctx->ClearState(); ctx->Flush();
    return res;
}

static void LogLine(const char* line) { printf("  [n11] %s\n", line); }

// N11_TEST_ADAPTER=<part of an adapter's name>: both devices on that adapter instead of adapter 0.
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

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    Options o; bool real = true, native = true; static wchar_t cache[MAX_PATH];
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--d3d11") native = false; else if (a == "--n11") real = false; else if (a == "--frames" && i + 1 < argc) o.frames = atoi(argv[++i]); else if (a == "--warm" && i + 1 < argc) o.warm = atoi(argv[++i]);
        else if (a == "--salt" && i + 1 < argc) g_salt = atoi(argv[++i]); else if (a == "--nobreakdown") o.breakdown = false; else if (a == "--packets") o.packets = true; else if (a == "--split" && i + 1 < argc) o.split = atoi(argv[++i]); else if (a == "--minrun" && i + 1 < argc) o.minRun = atoi(argv[++i]); else if (a == "--longruns") o.longRuns = true; else if (a == "--chunk" && i + 1 < argc) o.chunk = atoi(argv[++i]);
        else if (a == "--pworkers" && i + 1 < argc) { o.workers.clear(); for (const char* p = argv[++i]; *p;) { o.workers.push_back(atoi(p)); while (*p && *p != ',') ++p; if (*p) ++p; } } else if (a == "--profile") o.profile = true; else if (a == "--cache" && i + 1 < argc) { MultiByteToWideChar(CP_ACP, 0, argv[++i], -1, cache, MAX_PATH); o.cache = cache; }
        else { printf("unknown option %s\n", a.c_str()); return 2; }
    }
    if (o.frames < 1) o.frames = 1; if (o.warm < 1) o.warm = 1;
    { ComPtr<IDXGIFactory1> f; ComPtr<IDXGIAdapter> a = TestAdapter(); const bool named = a != nullptr; if (a || (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) && SUCCEEDED(f->EnumAdapters(0, &a)))) { DXGI_ADAPTER_DESC d; a->GetDesc(&d); printf("%s: %ls\n", named ? "adapter (N11_TEST_ADAPTER)" : "adapter 0", d.Description); } }
    { char asked[64] = ""; if (!TestAdapter() && GetEnvironmentVariableA("N11_TEST_ADAPTER", asked, sizeof asked) && asked[0]) return 2; }   // (TestAdapter said that there is none by that name: a run meant for one adapter does not quietly use another)
    LONGLONG t0 = Now(); BuildScript(); BuildPacketScript(o.longRuns); UINT maps = 0; for (auto& p : g.passes) { ++maps; int last = -1; for (auto& d : p.draws) { maps += 2 + d.third + d.dynamic; if (d.material != last) { last = d.material; ++maps; } } }
    printf("frame: %u draws in %zu passes, %u Map/Unmap pairs, %d materials over %u shader pairs (%d vertex, %d pixel shaders), %d state combinations; built in %.0f ms\n", g.draws, g.passes.size(), maps, (int)kMaterials, g.pairs, (int)kVsCount, (int)kPsCount, (int)kCombos, Ms(Now() - t0));
    printf("%d measured frames after %d warm-up frames\n\n", o.frames, o.warm);
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    Result a, b;
    if (real) {
        HWND w = MakeWindow("bench: Direct3D 11", 40); DXGI_SWAP_CHAIN_DESC sd = SwapDesc(w); D3D_FEATURE_LEVEL want = D3D_FEATURE_LEVEL_11_0, got; D dev = nullptr; C ctx = nullptr; IDXGISwapChain* swap = nullptr;
        HR(D3D11CreateDeviceAndSwapChain(TestAdapter(), TestAdapter() ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &want, 1, D3D11_SDK_VERSION, &sd, &swap, &dev, &got, &ctx));
        a = Run("d3d11", dev, ctx, swap, o, false);
        swap->Release(); ctx->Release(); dev->Release(); DestroyWindow(w); printf("\n");
    }
    if (native) {
        N11_SetLog(LogLine);
        if (o.cache) N11_SetPipelineCache(o.cache);
        HWND w = MakeWindow("bench: n11", 400); DXGI_SWAP_CHAIN_DESC sd = SwapDesc(w); D3D_FEATURE_LEVEL got; D dev = nullptr; C ctx = nullptr; IDXGISwapChain* swap = nullptr;
        LONGLONG c0 = Now(); HR(N11_Create(TestAdapter(), 0, &sd, &swap, &dev, &got, &ctx)); printf("n11    device and swap chain created in %.1f ms\n", Ms(Now() - c0));
        b = Run("n11", dev, ctx, swap, o, true);
        n11::Device& core = n11::g_device->core; n11::Context* im = n11::g_device->immediate; const double frames = o.warm + o.frames + (o.breakdown ? (o.frames < 100 ? o.frames : 100) : 0);
        printf("       %ld pipeline states made in %.1f ms; per frame: %.1f submits, %.1f state transitions; upload memory %.0f MB\n", core.psoCreated, core.psoMs, im->statSubmits / frames, im->statBarriers / frames, core.upload.bytes / 1048576.0);
        if (o.cache) { core.psoCache.Flush(10000); printf("       pipeline cache: %ld of them made from the file in %.1f ms; %ld written to it\n", core.psoCache.loaded, core.psoCache.loadedMs, core.psoCache.stored); }
        if (o.packets) { unsigned long long ws[7]; N11_GeoWorkerStats(ws); printf("       packets on worker threads over the whole run: %llu packets in %llu chunks, %llu submits carried chunks\n", ws[0], ws[1], ws[5]); }
        if (o.profile) PrintProfile();
        swap->Release(); im->Submit(true);   // the n11 device and swap chain stay for the life of the process
    }
    if (real && native) printf("\nn11 / d3d11, frame on the calling thread: %.2f   (d3d11 %.3f ms, n11 %.3f ms); with Present: %.2f   (d3d11 %.3f ms, n11 %.3f ms)\n", b.frame / a.frame, a.frame, b.frame, b.whole / a.whole, a.whole, b.whole);
    return 0;
}

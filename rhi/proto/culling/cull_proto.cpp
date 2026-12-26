// cull_proto: stand-alone Direct3D 12 prototype of GPU-driven culling for docs/port/native_culling.md. No game, no
// window: it draws a synthetic street scene into off-screen targets and prints numbers.
//
// usage: cull_proto [object counts ...] [-b buckets]     default: 10000 50000 200000 -b 64
//
// The scene is N objects, each with a bounding SPHERE (the only bound the engine has: NiBound), a 256-byte constant
// block (world matrix), a mesh that is a range of a shared vertex and index buffer, and a "bucket" (stands for one
// pipeline + texture set). Ways of drawing it:
//   brute      every object, one ExecuteIndirect per bucket, no culling (also with lean commands)
//   direct     frustum test on the CPU, then one DrawIndexedInstanced per object with its own root constant-buffer
//              view (what the packet path does today)
//   two-phase  compute: draw what was visible last frame -> depth pyramid -> compute: test all, draw the newly visible
//   one-phase  compute: test against the previous frame's pyramid, draw
//   lean       two-phase with 20-byte commands and a changed vertex shader instead of 64-byte commands
// Checking: every checked frame also draws all objects with plain depth testing into an ID target; an object that owns
// a pixel there is truly visible and must be in the set the culled path drew. The phase 2 test is repeated on the CPU
// from the read-back pyramid, as a reference for the compute shader and as a timing of the CPU alternative.
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>
#include "kCullCs.h"
#include "kCullLeanCs.h"
#include "kHzbMip0Cs.h"
#include "kHzbDownCs.h"
#include "kDrawVs.h"
#include "kDrawLeanVs.h"
#include "kDrawPs.h"
using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------- maths (row-major storage, column vectors: v' = M v)
struct V3 { float x, y, z; };
static V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
static V3 operator-(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
static V3 operator*(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
static float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
static V3 Norm(V3 a) { float l = sqrtf(Dot(a, a)); return a * (1.0f / l); }
struct M4 { float m[4][4]; };
static M4 Mul(const M4& a, const M4& b) { M4 r; for (int i = 0; i < 4; ++i) for (int j = 0; j < 4; ++j) { float s = 0; for (int k = 0; k < 4; ++k) s += a.m[i][k] * b.m[k][j]; r.m[i][j] = s; } return r; }
static V3 Point(const M4& a, V3 p) { return { a.m[0][0] * p.x + a.m[0][1] * p.y + a.m[0][2] * p.z + a.m[0][3], a.m[1][0] * p.x + a.m[1][1] * p.y + a.m[1][2] * p.z + a.m[1][3], a.m[2][0] * p.x + a.m[2][1] * p.y + a.m[2][2] * p.z + a.m[2][3] }; }
static M4 LookTo(V3 eye, V3 dir) { V3 z = Norm(dir), x = Norm(Cross({ 0, 1, 0 }, z)), y = Cross(z, x); return { { { x.x, x.y, x.z, -Dot(x, eye) }, { y.x, y.y, y.z, -Dot(y, eye) }, { z.x, z.y, z.z, -Dot(z, eye) }, { 0, 0, 0, 1 } } }; }
static M4 Persp(float fovY, float aspect, float zn, float zf) { float f = 1.0f / tanf(fovY * 0.5f); return { { { f / aspect, 0, 0, 0 }, { 0, f, 0, 0 }, { 0, 0, zf / (zf - zn), -zn * zf / (zf - zn) }, { 0, 0, 1, 0 } } }; }
struct P4 { float x, y, z, w; };
static void Planes(const M4& vp, P4 out[6])   // normals point into the frustum
{
    const float (*r)[4] = vp.m; float p[6][4];
    for (int k = 0; k < 4; ++k) { p[0][k] = r[3][k] + r[0][k]; p[1][k] = r[3][k] - r[0][k]; p[2][k] = r[3][k] + r[1][k]; p[3][k] = r[3][k] - r[1][k]; p[4][k] = r[2][k]; p[5][k] = r[3][k] - r[2][k]; }
    for (int i = 0; i < 6; ++i) { float l = sqrtf(p[i][0] * p[i][0] + p[i][1] * p[i][1] + p[i][2] * p[i][2]); out[i] = { p[i][0] / l, p[i][1] / l, p[i][2] / l, p[i][3] / l }; }
}
static bool InFrustum(const P4 pl[6], const P4& s) { for (int i = 0; i < 6; ++i) if (pl[i].x * s.x + pl[i].y * s.y + pl[i].z * s.z + pl[i].w < -s.w) return false; return true; }

static double Now() { LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return 1000.0 * (double)c.QuadPart / (double)f.QuadPart; }
[[noreturn]] static void Die(const char* what, HRESULT hr) { printf("FAILED: %s (0x%08lx)\n", what, (unsigned long)hr); fflush(stdout); ExitProcess(2); }
#define CHECK(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) Die(#x, hr_); } while (0)

// ---------------------------------------------------------------- constants
static const UINT kW = 2560, kH = 1440, kHzbW = 2048, kHzbH = 1024, kHzbMips = 12, kMaxBuckets = 4096; static UINT kBuckets = 64;   // -b N on the command line
static const float kNear = 0.1f, kFar = 3000.0f;
static const DXGI_FORMAT kColourFmt = DXGI_FORMAT_R8G8B8A8_UNORM, kIdFmt = DXGI_FORMAT_R32_UINT;
enum Mode { kBrute, kBruteLean, kDirect, kTwoPhase, kOnePhase, kTwoPhaseLean, kModes };
static const char* const kModeName[kModes] = { "brute (indirect, no culling)", "brute lean", "direct (CPU frustum, 1 call per draw)", "two-phase", "one-phase (last frame's pyramid)", "two-phase lean" };

struct Vtx { float p[3], n[3]; };
struct Mesh { UINT vFirst, vCount, iFirst, iCount; V3 centre; float radius; };
struct Obj { M4 world; P4 sphere; UINT mesh, bucket; };
struct GpuObject { P4 sphere; UINT bucket, bucketStart, pad0, pad1; };
struct FatArgs { UINT64 cbv; D3D12_VERTEX_BUFFER_VIEW vbv; D3D12_INDEX_BUFFER_VIEW ibv; D3D12_DRAW_INDEXED_ARGUMENTS draw; UINT pad; };
static_assert(sizeof(FatArgs) == 64 && sizeof(D3D12_DRAW_INDEXED_ARGUMENTS) == 20 && sizeof(GpuObject) == 32, "layouts the shaders assume");
struct CullCb { M4 hzbViewProj; P4 planes[6]; float screen[2]; UINT hzbDim[2]; UINT count, phase, hzbMips; float znear; };
struct ObjConst { M4 world; UINT id; UINT pad[47]; };
static_assert(sizeof(ObjConst) == 256, "one constant block");

// ---------------------------------------------------------------- device objects
static ComPtr<ID3D12Device> dev; static ComPtr<ID3D12CommandQueue> queue; static ComPtr<ID3D12CommandAllocator> alloc; static ComPtr<ID3D12GraphicsCommandList> cl;
static ComPtr<ID3D12Fence> fence; static HANDLE fenceEvent; static UINT64 fenceValue;
static ComPtr<ID3D12DescriptorHeap> rtvHeap, dsvHeap, srvHeap; static UINT rtvStep, dsvStep, srvStep;
static ComPtr<ID3D12RootSignature> drawRoot, cullRoot, hzbRoot;
static ComPtr<ID3D12PipelineState> drawPso, drawLeanPso, cullPso, cullLeanPso, hzbMip0Pso, hzbDownPso;
static ComPtr<ID3D12CommandSignature> fatSig, leanSig;
static ComPtr<ID3D12Resource> colour, idTex, refColour, refId, depth, refDepth, hzb;
static ComPtr<ID3D12Resource> vb, ib, instVb, objConst, objData, fatTemplates, leanTemplates, argsA, argsB, countA, countB, visBuf, flagsBuf, zeroBuf, cbUpload;
static ComPtr<ID3D12Resource> rbId, rbRef, rbFlags, rbVis, rbHzb, rbTime, rbColour;
static ComPtr<ID3D12QueryHeap> timeHeap; static UINT64 timeFreq;
static unsigned char* cbMapped;
static D3D12_PLACED_SUBRESOURCE_FOOTPRINT hzbFoot[kHzbMips]; static UINT64 hzbBytes; static D3D12_PLACED_SUBRESOURCE_FOOTPRINT idFoot;

static std::vector<Mesh> meshes; static std::vector<Vtx> verts; static std::vector<uint16_t> indices;
static std::vector<Obj> objs; static UINT N; static UINT bucketStart[kMaxBuckets], bucketCount[kMaxBuckets]; static float bucketTint[kMaxBuckets][4];

static D3D12_CPU_DESCRIPTOR_HANDLE Rtv(UINT i) { D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap->GetCPUDescriptorHandleForHeapStart(); h.ptr += (SIZE_T)i * rtvStep; return h; }
static D3D12_CPU_DESCRIPTOR_HANDLE Dsv(UINT i) { D3D12_CPU_DESCRIPTOR_HANDLE h = dsvHeap->GetCPUDescriptorHandleForHeapStart(); h.ptr += (SIZE_T)i * dsvStep; return h; }
static D3D12_CPU_DESCRIPTOR_HANDLE SrvCpu(UINT i) { D3D12_CPU_DESCRIPTOR_HANDLE h = srvHeap->GetCPUDescriptorHandleForHeapStart(); h.ptr += (SIZE_T)i * srvStep; return h; }
static D3D12_GPU_DESCRIPTOR_HANDLE SrvGpu(UINT i) { D3D12_GPU_DESCRIPTOR_HANDLE h = srvHeap->GetGPUDescriptorHandleForHeapStart(); h.ptr += (UINT64)i * srvStep; return h; }
// shader-visible heap: 0 depth, 1 pyramid (all levels), 2 + 2m level m as a source, 3 + 2m level m as a target

static void Tr(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b, UINT sub = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES)
{
    D3D12_RESOURCE_BARRIER x = {}; x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; x.Transition.pResource = r; x.Transition.StateBefore = a; x.Transition.StateAfter = b; x.Transition.Subresource = sub; cl->ResourceBarrier(1, &x);
}
static void Submit()   // runs the list and waits for it
{
    CHECK(cl->Close()); ID3D12CommandList* l = cl.Get(); queue->ExecuteCommandLists(1, &l);
    CHECK(queue->Signal(fence.Get(), ++fenceValue)); CHECK(fence->SetEventOnCompletion(fenceValue, fenceEvent)); WaitForSingleObject(fenceEvent, INFINITE);
    if (FAILED(dev->GetDeviceRemovedReason())) Die("device removed", dev->GetDeviceRemovedReason());
    CHECK(alloc->Reset()); CHECK(cl->Reset(alloc.Get(), nullptr));
}
static D3D12_HEAP_PROPERTIES Heap(D3D12_HEAP_TYPE t) { D3D12_HEAP_PROPERTIES h = {}; h.Type = t; return h; }
static D3D12_RESOURCE_DESC BufDesc(UINT64 bytes, D3D12_RESOURCE_FLAGS f = D3D12_RESOURCE_FLAG_NONE)
{
    D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = bytes ? bytes : 4; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1; d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; d.Flags = f; return d;
}
static ComPtr<ID3D12Resource> Buffer(UINT64 bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state, D3D12_RESOURCE_FLAGS f = D3D12_RESOURCE_FLAG_NONE)
{
    ComPtr<ID3D12Resource> r; D3D12_HEAP_PROPERTIES h = Heap(heap); D3D12_RESOURCE_DESC d = BufDesc(bytes, f);
    CHECK(dev->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r))); return r;
}
// A buffer in the default heap holding `bytes` of `data` (null: zeros), left in `state`.
static ComPtr<ID3D12Resource> Filled(const void* data, UINT64 bytes, D3D12_RESOURCE_STATES state, D3D12_RESOURCE_FLAGS f = D3D12_RESOURCE_FLAG_NONE)
{
    ComPtr<ID3D12Resource> r = Buffer(bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST, f), up = Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    void* p; CHECK(up->Map(0, nullptr, &p)); if (data) memcpy(p, data, (size_t)bytes); else memset(p, 0, (size_t)bytes); up->Unmap(0, nullptr);
    cl->CopyBufferRegion(r.Get(), 0, up.Get(), 0, bytes); Tr(r.Get(), D3D12_RESOURCE_STATE_COPY_DEST, state); Submit(); return r;
}
static ComPtr<ID3D12Resource> Texture(UINT w, UINT h, UINT mips, DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS f, D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear)
{
    ComPtr<ID3D12Resource> r; D3D12_HEAP_PROPERTIES hp = Heap(D3D12_HEAP_TYPE_DEFAULT); D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = (UINT16)mips; d.Format = fmt; d.SampleDesc.Count = 1; d.Flags = f;
    CHECK(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, clear, IID_PPV_ARGS(&r))); return r;
}

// ---------------------------------------------------------------- device
static void CreateDevice()
{
    ComPtr<IDXGIFactory4> factory; CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> pick, a; std::wstring pickName;
    for (int pass = 0; pass < 2 && !pick; ++pass)   // first an adapter named NVIDIA, then any hardware adapter that gives a device
        for (UINT i = 0; factory->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d); if (pass == 0) printf("adapter %u: %ls (%llu MiB)\n", i, d.Description, (unsigned long long)(d.DedicatedVideoMemory >> 20));
            const bool nvidia = wcsstr(d.Description, L"NVIDIA") != nullptr, software = (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
            if (!pick && !software && (pass == 1 || nvidia) && SUCCEEDED(D3D12CreateDevice(a.Get(), D3D_FEATURE_LEVEL_12_0, __uuidof(ID3D12Device), nullptr))) { pick = a; pickName = d.Description; }
            a.Reset();
        }
    if (!pick) Die("no Direct3D 12 adapter", E_FAIL);
    printf("using: %ls\n", pickName.c_str());
    CHECK(D3D12CreateDevice(pick.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev)));
    D3D12_COMMAND_QUEUE_DESC q = {}; q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT; CHECK(dev->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
    CHECK(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)));
    CHECK(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&cl)));
    CHECK(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))); fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CHECK(queue->GetTimestampFrequency(&timeFreq));
    D3D12_QUERY_HEAP_DESC qh = {}; qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qh.Count = 8; CHECK(dev->CreateQueryHeap(&qh, IID_PPV_ARGS(&timeHeap)));
    auto heap = [](D3D12_DESCRIPTOR_HEAP_TYPE t, UINT n, bool visible, ComPtr<ID3D12DescriptorHeap>& h, UINT& step) {
        D3D12_DESCRIPTOR_HEAP_DESC d = {}; d.Type = t; d.NumDescriptors = n; d.Flags = visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        CHECK(dev->CreateDescriptorHeap(&d, IID_PPV_ARGS(&h))); step = dev->GetDescriptorHandleIncrementSize(t); };
    heap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 4, false, rtvHeap, rtvStep); heap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 2, false, dsvHeap, dsvStep);
    heap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 2 + 2 * kHzbMips, true, srvHeap, srvStep);
}

static D3D12_ROOT_PARAMETER RootView(D3D12_ROOT_PARAMETER_TYPE t, UINT reg, D3D12_SHADER_VISIBILITY v = D3D12_SHADER_VISIBILITY_ALL) { D3D12_ROOT_PARAMETER p = {}; p.ParameterType = t; p.Descriptor.ShaderRegister = reg; p.ShaderVisibility = v; return p; }
static ComPtr<ID3D12RootSignature> MakeRoot(const D3D12_ROOT_PARAMETER* params, UINT n, D3D12_ROOT_SIGNATURE_FLAGS flags)
{
    D3D12_ROOT_SIGNATURE_DESC d = {}; d.NumParameters = n; d.pParameters = params; d.Flags = flags; ComPtr<ID3DBlob> blob, err;
    if (FAILED(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &err))) Die(err ? (const char*)err->GetBufferPointer() : "root signature", E_FAIL);
    ComPtr<ID3D12RootSignature> r; CHECK(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&r))); return r;
}
static ComPtr<ID3D12PipelineState> ComputePso(ID3D12RootSignature* root, const unsigned char* code, size_t bytes)
{
    D3D12_COMPUTE_PIPELINE_STATE_DESC d = {}; d.pRootSignature = root; d.CS = { code, bytes }; ComPtr<ID3D12PipelineState> p; CHECK(dev->CreateComputePipelineState(&d, IID_PPV_ARGS(&p))); return p;
}
static void CreatePipelines()
{
    {   // drawing: 0 frame constants b0, 1 object constants b2 (set by each fat command), 2 bucket tint b1, 3 object blocks t0 (lean)
        D3D12_ROOT_PARAMETER p[4] = { RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 0), RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 2, D3D12_SHADER_VISIBILITY_VERTEX), {}, RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0, D3D12_SHADER_VISIBILITY_VERTEX) };
        p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[2].Constants.ShaderRegister = 1; p[2].Constants.Num32BitValues = 4; p[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        drawRoot = MakeRoot(p, 4, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);
        const D3D12_INPUT_ELEMENT_DESC il[3] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }, { "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
                                                 { "OBJ", 0, DXGI_FORMAT_R32_UINT, 1, 0, D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA, 1 } };
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d = {}; d.pRootSignature = drawRoot.Get(); d.VS = { kDrawVs, sizeof kDrawVs }; d.PS = { kDrawPs, sizeof kDrawPs };
        d.BlendState.RenderTarget[0].RenderTargetWriteMask = 15; d.BlendState.RenderTarget[1].RenderTargetWriteMask = 15; d.BlendState.IndependentBlendEnable = TRUE; d.SampleMask = ~0u;
        d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; d.RasterizerState.CullMode = D3D12_CULL_MODE_BACK; d.RasterizerState.DepthClipEnable = TRUE;
        d.DepthStencilState.DepthEnable = TRUE; d.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL; d.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        d.InputLayout = { il, 2 }; d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; d.NumRenderTargets = 2; d.RTVFormats[0] = kColourFmt; d.RTVFormats[1] = kIdFmt; d.DSVFormat = DXGI_FORMAT_D32_FLOAT; d.SampleDesc.Count = 1;
        CHECK(dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&drawPso)));
        d.VS = { kDrawLeanVs, sizeof kDrawLeanVs }; d.InputLayout = { il, 3 }; CHECK(dev->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&drawLeanPso)));
        // the fat command: everything the packet path sets per draw that is not a texture
        D3D12_INDIRECT_ARGUMENT_DESC a[4] = {}; a[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW; a[0].ConstantBufferView.RootParameterIndex = 1;
        a[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW; a[1].VertexBuffer.Slot = 0; a[2].Type = D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW; a[3].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
        D3D12_COMMAND_SIGNATURE_DESC s = {}; s.ByteStride = sizeof(FatArgs); s.NumArgumentDescs = 4; s.pArgumentDescs = a; CHECK(dev->CreateCommandSignature(&s, drawRoot.Get(), IID_PPV_ARGS(&fatSig)));
        s.ByteStride = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS); s.NumArgumentDescs = 1; s.pArgumentDescs = a + 3; CHECK(dev->CreateCommandSignature(&s, nullptr, IID_PPV_ARGS(&leanSig)));
    }
    {   // culling: 0 b0, 1 objects t0, 2 templates t1, 3 table (pyramid t2), 4 args u0, 5 counts u1, 6 visible u2, 7 flags u3
        D3D12_DESCRIPTOR_RANGE r = {}; r.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r.NumDescriptors = 1; r.BaseShaderRegister = 2;
        D3D12_ROOT_PARAMETER p[8] = { RootView(D3D12_ROOT_PARAMETER_TYPE_CBV, 0), RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 0), RootView(D3D12_ROOT_PARAMETER_TYPE_SRV, 1), {},
                                      RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 0), RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 1), RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 2), RootView(D3D12_ROOT_PARAMETER_TYPE_UAV, 3) };
        p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[3].DescriptorTable = { 1, &r };
        cullRoot = MakeRoot(p, 8, D3D12_ROOT_SIGNATURE_FLAG_NONE);
        cullPso = ComputePso(cullRoot.Get(), kCullCs, sizeof kCullCs); cullLeanPso = ComputePso(cullRoot.Get(), kCullLeanCs, sizeof kCullLeanCs);
    }
    {   // pyramid: 0 four constants b0, 1 table source t0, 2 table target u0
        D3D12_DESCRIPTOR_RANGE s = {}, u = {}; s.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; s.NumDescriptors = 1; u.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u.NumDescriptors = 1;
        D3D12_ROOT_PARAMETER p[3] = {}; p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[0].Constants.Num32BitValues = 4;
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[1].DescriptorTable = { 1, &s }; p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[2].DescriptorTable = { 1, &u };
        hzbRoot = MakeRoot(p, 3, D3D12_ROOT_SIGNATURE_FLAG_NONE);
        hzbMip0Pso = ComputePso(hzbRoot.Get(), kHzbMip0Cs, sizeof kHzbMip0Cs); hzbDownPso = ComputePso(hzbRoot.Get(), kHzbDownCs, sizeof kHzbDownCs);
    }
}

static void CreateTargets()
{
    D3D12_CLEAR_VALUE cc = {}; cc.Format = kColourFmt; D3D12_CLEAR_VALUE ci = {}; ci.Format = kIdFmt; D3D12_CLEAR_VALUE cd = {}; cd.Format = DXGI_FORMAT_D32_FLOAT; cd.DepthStencil.Depth = 1.0f;
    const D3D12_RESOURCE_FLAGS rt = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, ds = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    colour = Texture(kW, kH, 1, kColourFmt, rt, D3D12_RESOURCE_STATE_RENDER_TARGET, &cc); refColour = Texture(kW, kH, 1, kColourFmt, rt, D3D12_RESOURCE_STATE_RENDER_TARGET, &cc);
    idTex = Texture(kW, kH, 1, kIdFmt, rt, D3D12_RESOURCE_STATE_RENDER_TARGET, &ci); refId = Texture(kW, kH, 1, kIdFmt, rt, D3D12_RESOURCE_STATE_RENDER_TARGET, &ci);
    depth = Texture(kW, kH, 1, DXGI_FORMAT_R32_TYPELESS, ds, D3D12_RESOURCE_STATE_DEPTH_WRITE, &cd); refDepth = Texture(kW, kH, 1, DXGI_FORMAT_R32_TYPELESS, ds, D3D12_RESOURCE_STATE_DEPTH_WRITE, &cd);
    hzb = Texture(kHzbW, kHzbH, kHzbMips, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, nullptr);
    dev->CreateRenderTargetView(colour.Get(), nullptr, Rtv(0)); dev->CreateRenderTargetView(idTex.Get(), nullptr, Rtv(1)); dev->CreateRenderTargetView(refColour.Get(), nullptr, Rtv(2)); dev->CreateRenderTargetView(refId.Get(), nullptr, Rtv(3));
    D3D12_DEPTH_STENCIL_VIEW_DESC dv = {}; dv.Format = DXGI_FORMAT_D32_FLOAT; dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D; dev->CreateDepthStencilView(depth.Get(), &dv, Dsv(0)); dev->CreateDepthStencilView(refDepth.Get(), &dv, Dsv(1));
    D3D12_SHADER_RESOURCE_VIEW_DESC sv = {}; sv.Format = DXGI_FORMAT_R32_FLOAT; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(depth.Get(), &sv, SrvCpu(0)); sv.Texture2D.MipLevels = kHzbMips; dev->CreateShaderResourceView(hzb.Get(), &sv, SrvCpu(1));
    for (UINT m = 0; m < kHzbMips; ++m) {
        sv.Texture2D.MostDetailedMip = m; sv.Texture2D.MipLevels = 1; dev->CreateShaderResourceView(hzb.Get(), &sv, SrvCpu(2 + 2 * m));
        D3D12_UNORDERED_ACCESS_VIEW_DESC uv = {}; uv.Format = DXGI_FORMAT_R32_FLOAT; uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D; uv.Texture2D.MipSlice = m; dev->CreateUnorderedAccessView(hzb.Get(), nullptr, &uv, SrvCpu(3 + 2 * m));
    }
    D3D12_RESOURCE_DESC hd = hzb->GetDesc(); dev->GetCopyableFootprints(&hd, 0, kHzbMips, 0, hzbFoot, nullptr, nullptr, &hzbBytes);
    D3D12_RESOURCE_DESC idd = idTex->GetDesc(); UINT64 idBytes; dev->GetCopyableFootprints(&idd, 0, 1, 0, &idFoot, nullptr, nullptr, &idBytes);
    rbId = Buffer(idBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST); rbRef = Buffer(idBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST); rbColour = Buffer(idBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    rbHzb = Buffer(hzbBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST); rbTime = Buffer(64, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    cbUpload = Buffer(4096, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ); CHECK(cbUpload->Map(0, nullptr, reinterpret_cast<void**>(&cbMapped)));
}

// ---------------------------------------------------------------- scene
static void AddTri(UINT first, UINT a, UINT b, UINT c, V3 out)   // front faces are clockwise seen from outside (left-handed)
{
    const Vtx& A = verts[first + a]; const Vtx& B = verts[first + b]; const Vtx& C = verts[first + c];
    V3 n = Cross(V3{ B.p[0] - A.p[0], B.p[1] - A.p[1], B.p[2] - A.p[2] }, V3{ C.p[0] - A.p[0], C.p[1] - A.p[1], C.p[2] - A.p[2] });
    if (Dot(n, out) < 0) std::swap(b, c);
    indices.push_back((uint16_t)a); indices.push_back((uint16_t)b); indices.push_back((uint16_t)c);
}
static void AddBox(V3 c, V3 h)
{
    Mesh m = { (UINT)verts.size(), 24, (UINT)indices.size(), 36, c, sqrtf(Dot(h, h)) };
    for (int axis = 0; axis < 3; ++axis) for (int side = -1; side <= 1; side += 2) {
        float n[3] = { 0, 0, 0 }; n[axis] = (float)side; const int u = (axis + 1) % 3, v = (axis + 2) % 3; const float hh[3] = { h.x, h.y, h.z }, cc[3] = { c.x, c.y, c.z };
        const UINT base = (UINT)verts.size() - m.vFirst;
        for (int k = 0; k < 4; ++k) { float p[3]; p[axis] = cc[axis] + side * hh[axis]; p[u] = cc[u] + ((k & 1) ? hh[u] : -hh[u]); p[v] = cc[v] + ((k & 2) ? hh[v] : -hh[v]); verts.push_back({ { p[0], p[1], p[2] }, { n[0], n[1], n[2] } }); }
        AddTri(m.vFirst, base, base + 1, base + 2, { n[0], n[1], n[2] }); AddTri(m.vFirst, base + 1, base + 3, base + 2, { n[0], n[1], n[2] });
    }
    meshes.push_back(m);
}
static void AddSphere(float r, int slices, int stacks)
{
    Mesh m = { (UINT)verts.size(), 0, (UINT)indices.size(), 0, { 0, 0, 0 }, r };
    for (int j = 0; j <= stacks; ++j) for (int i = 0; i <= slices; ++i) { float a = 6.2831853f * i / slices, b = 3.14159265f * j / stacks; V3 n = { sinf(b) * cosf(a), cosf(b), sinf(b) * sinf(a) }; verts.push_back({ { n.x * r, n.y * r, n.z * r }, { n.x, n.y, n.z } }); }
    for (int j = 0; j < stacks; ++j) for (int i = 0; i < slices; ++i) {
        const UINT a = j * (slices + 1) + i, b = a + 1, c = a + slices + 1, d = c + 1; const Vtx& va = verts[m.vFirst + a]; const Vtx& vd = verts[m.vFirst + d]; V3 out = { va.n[0] + vd.n[0], va.n[1] + vd.n[1], va.n[2] + vd.n[2] };
        if (j) AddTri(m.vFirst, a, b, c, out); if (j + 1 < stacks) AddTri(m.vFirst, b, d, c, out);
    }
    m.vCount = (UINT)verts.size() - m.vFirst; m.iCount = (UINT)indices.size() - m.iFirst; meshes.push_back(m);
}
static const float kPitch = 48, kFoot = 16, kHeights[8] = { 16, 24, 32, 48, 64, 80, 96, 128 }; static int gridSide; static float gridOrigin;
enum { kMeshGround, kMeshBuilding, kMeshCube = 9, kMeshWall, kMeshSphere, kMeshColumn };

static void BuildScene(UINT n)
{
    meshes.clear(); verts.clear(); indices.clear(); objs.clear(); std::mt19937 rng(1234 + n); auto rnd = [&](float a, float b) { return a + (b - a) * (float)(rng() & 0xffffff) / 16777215.0f; };
    const UINT blocks = std::max(16u, n / 150); gridSide = (int)ceilf(sqrtf((float)blocks)); gridOrigin = -0.5f * gridSide * kPitch; const float extent = 0.5f * gridSide * kPitch + 100;
    AddBox({ 0, -0.5f, 0 }, { extent, 0.5f, extent });
    for (float h : kHeights) AddBox({ 0, h * 0.5f, 0 }, { kFoot, h * 0.5f, kFoot });
    AddBox({ 0, 0, 0 }, { 0.5f, 0.5f, 0.5f }); AddBox({ 0, 0, 0 }, { 2.0f, 1.25f, 0.15f }); AddSphere(0.5f, 24, 16); AddBox({ 0, 0, 0 }, { 0.2f, 1.5f, 0.2f });
    auto add = [&](UINT mesh, V3 pos, float yaw, float s) {
        const float c = cosf(yaw) * s, sn = sinf(yaw) * s; Obj o; o.world = { { { c, 0, sn, pos.x }, { 0, s, 0, pos.y }, { -sn, 0, c, pos.z }, { 0, 0, 0, 1 } } };
        V3 bc = Point(o.world, meshes[mesh].centre); o.sphere = { bc.x, bc.y, bc.z, meshes[mesh].radius * s }; o.mesh = mesh; o.bucket = rng() % kBuckets; objs.push_back(o); };
    add(kMeshGround, { 0, 0, 0 }, 0, 1);
    std::vector<int> heightOf(gridSide * gridSide);
    for (int z = 0; z < gridSide; ++z) for (int x = 0; x < gridSide; ++x) { int h = rng() % 8; heightOf[z * gridSide + x] = h; add(kMeshBuilding + h, { gridOrigin + (x + 0.5f) * kPitch, 0, gridOrigin + (z + 0.5f) * kPitch }, 0, 1); }
    while (objs.size() < n) {   // clutter: 60% inside buildings (never visible from the street), the rest on streets and roofs
        const int bx = rng() % gridSide, bz = rng() % gridSide; const float h = kHeights[heightOf[bz * gridSide + bx]]; const V3 centre = { gridOrigin + (bx + 0.5f) * kPitch, 0, gridOrigin + (bz + 0.5f) * kPitch };
        const UINT pick = rng() % 10, mesh = pick < 4 ? kMeshCube : pick < 6 ? kMeshWall : pick < 9 ? kMeshSphere : kMeshColumn; const float s = rnd(0.3f, 1.2f), r = meshes[mesh].radius * s;
        if (rng() % 10 < 6) add(mesh, { centre.x + rnd(-kFoot + 3, kFoot - 3), rnd(3, h - 3), centre.z + rnd(-kFoot + 3, kFoot - 3) }, rnd(0, 6.28f), s);
        else { const float dx = rnd(-0.5f * kPitch, 0.5f * kPitch), dz = rnd(-0.5f * kPitch, 0.5f * kPitch); const bool roof = fabsf(dx) < kFoot + 3 && fabsf(dz) < kFoot + 3;
               if (roof && (fabsf(dx) > kFoot - 3 || fabsf(dz) > kFoot - 3)) continue;   // would poke through a wall
               add(mesh, { centre.x + dx, (roof ? h : 0) + r + rnd(0.01f, 1.5f), centre.z + dz }, rnd(0, 6.28f), s); }
    }
    std::stable_sort(objs.begin(), objs.end(), [](const Obj& a, const Obj& b) { return a.bucket < b.bucket; });   // a bucket is one range of the argument buffers
    N = (UINT)objs.size(); memset(bucketCount, 0, sizeof bucketCount); for (const Obj& o : objs) ++bucketCount[o.bucket];
    UINT at = 0; for (UINT b = 0; b < kBuckets; ++b) { bucketStart[b] = at; at += bucketCount[b]; const UINT hsh = b * 2654435761u; bucketTint[b][0] = 0.35f + 0.6f * ((hsh >> 8) & 255) / 255.0f; bucketTint[b][1] = 0.35f + 0.6f * ((hsh >> 16) & 255) / 255.0f; bucketTint[b][2] = 0.35f + 0.6f * ((hsh >> 24) & 255) / 255.0f; bucketTint[b][3] = 1; }
}

static void CreateSceneBuffers()
{
    const D3D12_RESOURCE_STATES srv = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, ua = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, ind = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT; const D3D12_RESOURCE_FLAGS uaf = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    vb = Filled(verts.data(), verts.size() * sizeof(Vtx), D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER); ib = Filled(indices.data(), indices.size() * 2, D3D12_RESOURCE_STATE_INDEX_BUFFER);
    std::vector<UINT> seq(N); for (UINT i = 0; i < N; ++i) seq[i] = i; instVb = Filled(seq.data(), N * 4ull, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    std::vector<ObjConst> oc(N); std::vector<GpuObject> od(N); std::vector<FatArgs> fat(N); std::vector<D3D12_DRAW_INDEXED_ARGUMENTS> lean(N);
    for (UINT i = 0; i < N; ++i) { memset(&oc[i], 0, sizeof oc[i]); oc[i].world = objs[i].world; oc[i].id = i; od[i] = { objs[i].sphere, objs[i].bucket, bucketStart[objs[i].bucket], 0, 0 }; }
    objConst = Filled(oc.data(), N * 256ull, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER | srv); objData = Filled(od.data(), N * 32ull, srv);
    const UINT64 vbAt = vb->GetGPUVirtualAddress(), ibAt = ib->GetGPUVirtualAddress(), ocAt = objConst->GetGPUVirtualAddress();
    for (UINT i = 0; i < N; ++i) { const Mesh& m = meshes[objs[i].mesh];
        fat[i] = { ocAt + i * 256ull, { vbAt + m.vFirst * sizeof(Vtx), (UINT)(m.vCount * sizeof(Vtx)), sizeof(Vtx) }, { ibAt + m.iFirst * 2ull, m.iCount * 2, DXGI_FORMAT_R16_UINT }, { m.iCount, 1, 0, 0, 0 }, 0 };
        lean[i] = { m.iCount, 1, m.iFirst, (INT)m.vFirst, i }; }
    fatTemplates = Filled(fat.data(), N * 64ull, srv | ind); leanTemplates = Filled(lean.data(), N * 20ull, srv | ind);
    argsA = Buffer(N * 64ull, D3D12_HEAP_TYPE_DEFAULT, ind, uaf); argsB = Buffer(N * 64ull, D3D12_HEAP_TYPE_DEFAULT, ind, uaf);
    countA = Buffer(kBuckets * 4, D3D12_HEAP_TYPE_DEFAULT, ind, uaf); countB = Buffer(kBuckets * 4, D3D12_HEAP_TYPE_DEFAULT, ind, uaf);
    visBuf = Filled(nullptr, N * 4ull, ua, uaf); flagsBuf = Filled(nullptr, N * 4ull, ua, uaf); zeroBuf = Filled(nullptr, std::max<UINT64>(N * 4ull, kBuckets * 4), D3D12_RESOURCE_STATE_COPY_SOURCE);
    rbFlags = Buffer(N * 4ull, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST); rbVis = Buffer(N * 4ull, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
}

// ---------------------------------------------------------------- frame pieces
struct Camera { M4 viewProj; P4 planes[6]; };
static Camera MakeCamera(int frame, bool jumps)   // walks along a street at eye height, looking around; `jumps`: runs, turns twice at once, and spends frames 36-47 above the roofs
{
    const float street = gridOrigin + (gridSide / 2) * kPitch; V3 eye = { street, jumps && frame >= 36 && frame < 48 ? 70.0f : 1.8f, -60.0f + (jumps ? 2.0f : 0.6f) * frame }; float yaw = 0.5f * sinf(frame * 0.08f), pitch = jumps && frame >= 36 && frame < 48 ? -0.5f : 0.12f * sinf(frame * 0.05f);
    if (jumps && frame >= 24) yaw += 1.5708f; if (jumps && frame >= 36) yaw += 1.9f;
    V3 dir = { sinf(yaw) * cosf(pitch), sinf(pitch), cosf(yaw) * cosf(pitch) }; Camera c; c.viewProj = Mul(Persp(1.2f, (float)kW / kH, kNear, kFar), LookTo(eye, dir)); Planes(c.viewProj, c.planes); return c;
}
static void Stamp(UINT i) { cl->EndQuery(timeHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, i); }
static void BindTargets(UINT firstRtv, UINT dsv, bool clear)
{
    D3D12_CPU_DESCRIPTOR_HANDLE rt[2] = { Rtv(firstRtv), Rtv(firstRtv + 1) }, ds = Dsv(dsv); cl->OMSetRenderTargets(2, rt, FALSE, &ds);
    if (clear) { const float zero[4] = { 0, 0, 0, 0 }; cl->ClearRenderTargetView(rt[0], zero, 0, nullptr); cl->ClearRenderTargetView(rt[1], zero, 0, nullptr); cl->ClearDepthStencilView(ds, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr); }
    D3D12_VIEWPORT vp = { 0, 0, (float)kW, (float)kH, 0, 1 }; D3D12_RECT sc = { 0, 0, (LONG)kW, (LONG)kH }; cl->RSSetViewports(1, &vp); cl->RSSetScissorRects(1, &sc);
}
static void BindDraw(bool lean)
{
    cl->SetGraphicsRootSignature(drawRoot.Get()); cl->SetPipelineState(lean ? drawLeanPso.Get() : drawPso.Get()); cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cl->SetGraphicsRootConstantBufferView(0, cbUpload->GetGPUVirtualAddress()); cl->SetGraphicsRootConstantBufferView(1, objConst->GetGPUVirtualAddress()); cl->SetGraphicsRootShaderResourceView(3, objConst->GetGPUVirtualAddress());
    if (lean) { D3D12_VERTEX_BUFFER_VIEW v[2] = { { vb->GetGPUVirtualAddress(), (UINT)(verts.size() * sizeof(Vtx)), sizeof(Vtx) }, { instVb->GetGPUVirtualAddress(), N * 4, 4 } }; D3D12_INDEX_BUFFER_VIEW iv = { ib->GetGPUVirtualAddress(), (UINT)indices.size() * 2, DXGI_FORMAT_R16_UINT };
                cl->IASetVertexBuffers(0, 2, v); cl->IASetIndexBuffer(&iv); }
}
// One ExecuteIndirect per bucket: the bucket's state (here a tint; in the game a pipeline and a texture table), then its commands.
static void DrawBuckets(bool lean, ID3D12Resource* args, ID3D12Resource* counts)
{
    const UINT stride = lean ? 20 : 64;
    for (UINT b = 0; b < kBuckets; ++b) if (bucketCount[b]) { cl->SetGraphicsRoot32BitConstants(2, 4, bucketTint[b], 0);
        cl->ExecuteIndirect(lean ? leanSig.Get() : fatSig.Get(), bucketCount[b], args, (UINT64)bucketStart[b] * stride, counts, counts ? b * 4 : 0); }
}
static void BuildPyramid(ID3D12Resource* depthTex, D3D12_RESOURCE_STATES depthState)
{
    const D3D12_RESOURCE_STATES read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, ua = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    Tr(depthTex, depthState, read); ID3D12DescriptorHeap* h = srvHeap.Get(); cl->SetDescriptorHeaps(1, &h); cl->SetComputeRootSignature(hzbRoot.Get());
    for (UINT m = 0; m < kHzbMips; ++m) {
        const UINT dw = std::max(1u, kHzbW >> m), dh = std::max(1u, kHzbH >> m), c[4] = { m ? std::max(1u, kHzbW >> (m - 1)) : kW, m ? std::max(1u, kHzbH >> (m - 1)) : kH, dw, dh };
        Tr(hzb.Get(), read, ua, m); cl->SetPipelineState(m ? hzbDownPso.Get() : hzbMip0Pso.Get()); cl->SetComputeRoot32BitConstants(0, 4, c, 0);
        cl->SetComputeRootDescriptorTable(1, SrvGpu(m ? 2 + 2 * (m - 1) : 0)); cl->SetComputeRootDescriptorTable(2, SrvGpu(3 + 2 * m)); cl->Dispatch((dw + 7) / 8, (dh + 7) / 8, 1); Tr(hzb.Get(), ua, read, m);
    }
    Tr(depthTex, read, depthState);
}
static void Cull(UINT phase, bool lean, const Camera& now, const M4& hzbViewProj, ID3D12Resource* args, ID3D12Resource* counts, UINT cbSlot)
{
    const D3D12_RESOURCE_STATES ua = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, ind = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
    CullCb cb = {}; cb.hzbViewProj = hzbViewProj; memcpy(cb.planes, now.planes, sizeof cb.planes); cb.screen[0] = (float)kW; cb.screen[1] = (float)kH; cb.hzbDim[0] = kHzbW; cb.hzbDim[1] = kHzbH; cb.count = N; cb.phase = phase; cb.hzbMips = kHzbMips; cb.znear = kNear;
    memcpy(cbMapped + cbSlot * 256, &cb, sizeof cb);
    Tr(counts, ind, D3D12_RESOURCE_STATE_COPY_DEST); cl->CopyBufferRegion(counts, 0, zeroBuf.Get(), 0, kBuckets * 4); Tr(counts, D3D12_RESOURCE_STATE_COPY_DEST, ua); Tr(args, ind, ua);
    ID3D12DescriptorHeap* h = srvHeap.Get(); cl->SetDescriptorHeaps(1, &h); cl->SetComputeRootSignature(cullRoot.Get()); cl->SetPipelineState(lean ? cullLeanPso.Get() : cullPso.Get());
    cl->SetComputeRootConstantBufferView(0, cbUpload->GetGPUVirtualAddress() + cbSlot * 256); cl->SetComputeRootShaderResourceView(1, objData->GetGPUVirtualAddress()); cl->SetComputeRootShaderResourceView(2, (lean ? leanTemplates : fatTemplates)->GetGPUVirtualAddress());
    cl->SetComputeRootDescriptorTable(3, SrvGpu(1)); cl->SetComputeRootUnorderedAccessView(4, args->GetGPUVirtualAddress()); cl->SetComputeRootUnorderedAccessView(5, counts->GetGPUVirtualAddress());
    cl->SetComputeRootUnorderedAccessView(6, visBuf->GetGPUVirtualAddress()); cl->SetComputeRootUnorderedAccessView(7, flagsBuf->GetGPUVirtualAddress());
    cl->Dispatch((N + 63) / 64, 1, 1);
    D3D12_RESOURCE_BARRIER u = {}; u.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; cl->ResourceBarrier(1, &u);   // phase 2 reads what phase 1 wrote
    Tr(counts, ua, ind); Tr(args, ua, ind);
}
// History off: nothing was visible last frame, the pyramid says "nothing in front" everywhere.
static void ResetHistory()
{
    Tr(visBuf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST); cl->CopyBufferRegion(visBuf.Get(), 0, zeroBuf.Get(), 0, N * 4ull); Tr(visBuf.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cl->ClearDepthStencilView(Dsv(0), D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr); BuildPyramid(depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE); Submit();
}

struct Times { double cpuCull, cpuRecord, gpu[5], gpuTotal, wall; UINT directDraws; };
static M4 prevViewProj;

// Records and runs one frame. Stamps: 0 start, 1 after first cull, 2 after first draw, 3 after pyramid, 4 after second cull, 5 end.
static void Frame(Mode mode, const Camera& cam, bool readBack, Times& t)
{
    const double t0 = Now(); t = {}; memcpy(cbMapped, &cam.viewProj, sizeof cam.viewProj);
    const bool lean = mode == kTwoPhaseLean || mode == kBruteLean; Stamp(0);
    if (mode == kBrute || mode == kBruteLean) {
        Stamp(1); BindTargets(0, 0, true); BindDraw(lean); DrawBuckets(lean, (lean ? leanTemplates : fatTemplates).Get(), nullptr); Stamp(2); Stamp(3); Stamp(4);
    } else if (mode == kDirect) {
        const double c0 = Now(); std::vector<UINT> vis; vis.reserve(N); for (UINT i = 0; i < N; ++i) if (InFrustum(cam.planes, objs[i].sphere)) vis.push_back(i); t.cpuCull = Now() - c0; t.directDraws = (UINT)vis.size();
        Stamp(1); BindTargets(0, 0, true); BindDraw(false); UINT bucket = ~0u, mesh = ~0u; const UINT64 ocAt = objConst->GetGPUVirtualAddress(), vbAt = vb->GetGPUVirtualAddress(), ibAt = ib->GetGPUVirtualAddress();
        for (UINT i : vis) { const Obj& o = objs[i];
            if (o.bucket != bucket) { bucket = o.bucket; cl->SetGraphicsRoot32BitConstants(2, 4, bucketTint[bucket], 0); }
            if (o.mesh != mesh) { mesh = o.mesh; const Mesh& m = meshes[mesh]; D3D12_VERTEX_BUFFER_VIEW v = { vbAt + m.vFirst * sizeof(Vtx), (UINT)(m.vCount * sizeof(Vtx)), sizeof(Vtx) }; D3D12_INDEX_BUFFER_VIEW iv = { ibAt + m.iFirst * 2ull, m.iCount * 2, DXGI_FORMAT_R16_UINT }; cl->IASetVertexBuffers(0, 1, &v); cl->IASetIndexBuffer(&iv); }
            cl->SetGraphicsRootConstantBufferView(1, ocAt + i * 256ull); cl->DrawIndexedInstanced(meshes[mesh].iCount, 1, 0, 0, 0); }
        Stamp(2); Stamp(3); Stamp(4);
    } else if (mode == kOnePhase) {
        Cull(3, false, cam, prevViewProj, argsA.Get(), countA.Get(), 1); Stamp(1);
        BindTargets(0, 0, true); BindDraw(false); DrawBuckets(false, argsA.Get(), countA.Get()); Stamp(2);
        BuildPyramid(depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE); Stamp(3); Stamp(4);
    } else {
        Cull(1, lean, cam, cam.viewProj, argsA.Get(), countA.Get(), 1); Stamp(1);
        BindTargets(0, 0, true); BindDraw(lean); DrawBuckets(lean, argsA.Get(), countA.Get()); Stamp(2);
        BuildPyramid(depth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE); Stamp(3);
        Cull(2, lean, cam, cam.viewProj, argsB.Get(), countB.Get(), 2); Stamp(4);
        BindTargets(0, 0, false); BindDraw(lean); DrawBuckets(lean, argsB.Get(), countB.Get());
    }
    Stamp(5); cl->ResolveQueryData(timeHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 6, rbTime.Get(), 0);
    if (readBack) {   // the reference picture (every object, plain depth test) and everything the check reads
        BindTargets(2, 1, true); BindDraw(false); DrawBuckets(false, fatTemplates.Get(), nullptr);
        const D3D12_RESOURCE_STATES rt = D3D12_RESOURCE_STATE_RENDER_TARGET, cs = D3D12_RESOURCE_STATE_COPY_SOURCE, ua = D3D12_RESOURCE_STATE_UNORDERED_ACCESS, rd = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        auto copyTex = [&](ID3D12Resource* tex, ID3D12Resource* to) { Tr(tex, rt, cs); D3D12_TEXTURE_COPY_LOCATION s = {}, d = {}; s.pResource = tex; s.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; d.pResource = to; d.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; d.PlacedFootprint = idFoot; d.PlacedFootprint.Footprint.Format = tex->GetDesc().Format; cl->CopyTextureRegion(&d, 0, 0, 0, &s, nullptr); Tr(tex, cs, rt); };
        copyTex(idTex.Get(), rbId.Get()); copyTex(refId.Get(), rbRef.Get()); copyTex(colour.Get(), rbColour.Get());
        Tr(flagsBuf.Get(), ua, cs); cl->CopyBufferRegion(rbFlags.Get(), 0, flagsBuf.Get(), 0, N * 4ull); Tr(flagsBuf.Get(), cs, ua); Tr(visBuf.Get(), ua, cs); cl->CopyBufferRegion(rbVis.Get(), 0, visBuf.Get(), 0, N * 4ull); Tr(visBuf.Get(), cs, ua);
        Tr(hzb.Get(), rd, cs); for (UINT m = 0; m < kHzbMips; ++m) { D3D12_TEXTURE_COPY_LOCATION s = {}, d = {}; s.pResource = hzb.Get(); s.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; s.SubresourceIndex = m; d.pResource = rbHzb.Get(); d.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; d.PlacedFootprint = hzbFoot[m]; cl->CopyTextureRegion(&d, 0, 0, 0, &s, nullptr); } Tr(hzb.Get(), cs, rd);
    }
    t.cpuRecord = Now() - t0 - t.cpuCull; Submit(); t.wall = Now() - t0; prevViewProj = cam.viewProj;
    UINT64* q; D3D12_RANGE r = { 0, 48 }; CHECK(rbTime->Map(0, &r, reinterpret_cast<void**>(&q)));
    for (int i = 0; i < 5; ++i) t.gpu[i] = 1000.0 * (double)(q[i + 1] - q[i]) / (double)timeFreq; t.gpuTotal = 1000.0 * (double)(q[5] - q[0]) / (double)timeFreq; rbTime->Unmap(0, nullptr);
}

// ---------------------------------------------------------------- the CPU reference of the phase 2 test (same steps as cull.hlsl)
struct Pyramid { std::vector<float> level[kHzbMips]; UINT w[kHzbMips], h[kHzbMips]; };
static bool CpuOccluded(const Pyramid& py, const M4& vp, const P4& s)
{
    float minZ = 1, lox = 1e30f, loy = 1e30f, hix = -1e30f, hiy = -1e30f;
    for (int k = 0; k < 8; ++k) {
        const float x = s.x + ((k & 1) ? s.w : -s.w), y = s.y + ((k & 2) ? s.w : -s.w), z = s.z + ((k & 4) ? s.w : -s.w);
        const float cw = vp.m[3][0] * x + vp.m[3][1] * y + vp.m[3][2] * z + vp.m[3][3]; if (cw <= kNear) return false;
        const float cx = vp.m[0][0] * x + vp.m[0][1] * y + vp.m[0][2] * z + vp.m[0][3], cy = vp.m[1][0] * x + vp.m[1][1] * y + vp.m[1][2] * z + vp.m[1][3], cz = vp.m[2][0] * x + vp.m[2][1] * y + vp.m[2][2] * z + vp.m[2][3];
        const float px = (cx / cw * 0.5f + 0.5f) * kW, pyy = (0.5f - cy / cw * 0.5f) * kH; lox = std::min(lox, px); loy = std::min(loy, pyy); hix = std::max(hix, px); hiy = std::max(hiy, pyy); minZ = std::min(minZ, cz / cw);
    }
    lox -= 1; loy -= 1; hix += 1; hiy += 1;
    auto cl01 = [](float v, float hi) { return v < 0 ? 0 : v > hi ? hi : v; }; lox = cl01(lox, kW - 0.5f); hix = cl01(hix, kW - 0.5f); loy = cl01(loy, kH - 0.5f); hiy = cl01(hiy, kH - 0.5f);
    const UINT x0 = std::min((UINT)(lox * kHzbW / kW), kHzbW - 1), x1 = std::min((UINT)(hix * kHzbW / kW), kHzbW - 1), y0 = std::min((UINT)(loy * kHzbH / kH), kHzbH - 1), y1 = std::min((UINT)(hiy * kHzbH / kH), kHzbH - 1);
    UINT l = 0; while (l + 1 < kHzbMips && (((x1 >> l) - (x0 >> l)) > 1 || ((y1 >> l) - (y0 >> l)) > 1)) ++l;
    if (((x1 >> l) - (x0 >> l)) > 1 || ((y1 >> l) - (y0 >> l)) > 1) return false;
    const UINT ax = std::min(x0 >> l, py.w[l] - 1), bx = std::min(x1 >> l, py.w[l] - 1), ay = std::min(y0 >> l, py.h[l] - 1), by = std::min(y1 >> l, py.h[l] - 1); const float* d = py.level[l].data(); const UINT w = py.w[l];
    const float far4 = std::max(std::max(d[ay * w + ax], d[ay * w + bx]), std::max(d[by * w + ax], d[by * w + bx]));
    return minZ - 4e-7f > far4;
}

static void SaveBmp(const char* path, const unsigned char* rgba, UINT pitch)
{
    FILE* f = nullptr; fopen_s(&f, path, "wb"); if (!f) return; const UINT bytes = kW * kH * 3; BITMAPFILEHEADER fh = {}; BITMAPINFOHEADER ih = {};
    fh.bfType = 0x4d42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + bytes; ih.biSize = sizeof ih; ih.biWidth = kW; ih.biHeight = -(LONG)kH; ih.biPlanes = 1; ih.biBitCount = 24;
    fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f); std::vector<unsigned char> row(kW * 3);
    for (UINT y = 0; y < kH; ++y) { const unsigned char* s = rgba + (size_t)y * pitch; for (UINT x = 0; x < kW; ++x) { row[x * 3] = s[x * 4 + 2]; row[x * 3 + 1] = s[x * 4 + 1]; row[x * 3 + 2] = s[x * 4]; } fwrite(row.data(), 1, row.size(), f); }
    fclose(f);
}

// ---------------------------------------------------------------- the check
struct Check { UINT frames, missedObjects, framesWithMiss, wrongPixels, tiePixels, cpuGpuDiffer, cpuMissed; UINT64 inFrustum, trulyVisible, drawn, drawnPhase1; double cpuFrustumMs, cpuHzbMs; };
static Check Verify(Mode mode, int frames, const char* bmp)
{
    Check c = {}; ResetHistory(); prevViewProj = MakeCamera(0, true).viewProj; std::vector<unsigned char> seen(N); Pyramid py; std::vector<unsigned char> cpuVis(N);
    for (UINT m = 0; m < kHzbMips; ++m) { py.w[m] = std::max(1u, kHzbW >> m); py.h[m] = std::max(1u, kHzbH >> m); py.level[m].resize((size_t)py.w[m] * py.h[m]); }
    for (int f = 0; f < frames; ++f) {
        Camera cam = MakeCamera(f, true); Times t; Frame(mode, cam, true, t);
        const UINT* id; const UINT* ref; const UINT* fl; const UINT* vis; const unsigned char* hz; const unsigned char* col;
        CHECK(rbId->Map(0, nullptr, (void**)&id)); CHECK(rbRef->Map(0, nullptr, (void**)&ref)); CHECK(rbFlags->Map(0, nullptr, (void**)&fl)); CHECK(rbVis->Map(0, nullptr, (void**)&vis)); CHECK(rbHzb->Map(0, nullptr, (void**)&hz)); CHECK(rbColour->Map(0, nullptr, (void**)&col));
        std::fill(seen.begin(), seen.end(), (unsigned char)0); const UINT pitch = idFoot.Footprint.RowPitch / 4; UINT wrong = 0, tie = 0;   // tie: both pictures show an object that was drawn, so only the order of two equal depths differs
        for (UINT y = 0; y < kH; ++y) for (UINT x = 0; x < kW; ++x) { const UINT r = ref[y * pitch + x]; if (r) seen[r - 1] = 1; const UINT g = id[y * pitch + x]; if (r != g) { if (r && g && fl[r - 1] && fl[g - 1]) ++tie; else ++wrong; } }
        UINT missed = 0; for (UINT i = 0; i < N; ++i) { if (seen[i]) { ++c.trulyVisible; if (!fl[i]) ++missed; } if (fl[i]) ++c.drawn; if (fl[i] & 1) ++c.drawnPhase1; }
        c.missedObjects += missed; if (missed) ++c.framesWithMiss; c.wrongPixels += wrong; c.tiePixels += tie; ++c.frames;
        if (mode != kOnePhase) {   // the same decision on the CPU, from the pyramid phase 2 used
            for (UINT m = 0; m < kHzbMips; ++m) for (UINT y = 0; y < py.h[m]; ++y) memcpy(&py.level[m][(size_t)y * py.w[m]], hz + hzbFoot[m].Offset + (size_t)y * hzbFoot[m].Footprint.RowPitch, py.w[m] * 4);
            double a = Now(); UINT in = 0; for (UINT i = 0; i < N; ++i) { cpuVis[i] = InFrustum(cam.planes, objs[i].sphere); in += cpuVis[i]; } double b = Now();
            for (UINT i = 0; i < N; ++i) if (cpuVis[i] && CpuOccluded(py, cam.viewProj, objs[i].sphere)) cpuVis[i] = 0; double d = Now();
            c.cpuFrustumMs += b - a; c.cpuHzbMs += d - b; c.inFrustum += in;
            for (UINT i = 0; i < N; ++i) { if (cpuVis[i] != (vis[i] ? 1 : 0)) ++c.cpuGpuDiffer; if (seen[i] && !cpuVis[i]) ++c.cpuMissed; }
        } else for (UINT i = 0; i < N; ++i) c.inFrustum += InFrustum(cam.planes, objs[i].sphere);
        if (bmp && f == 20) SaveBmp(bmp, col, idFoot.Footprint.RowPitch);
        rbId->Unmap(0, nullptr); rbRef->Unmap(0, nullptr); rbFlags->Unmap(0, nullptr); rbVis->Unmap(0, nullptr); rbHzb->Unmap(0, nullptr); rbColour->Unmap(0, nullptr);
    }
    return c;
}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    std::vector<UINT> sizes; for (int i = 1; i < argc; ++i) { if (!strcmp(argv[i], "-b") && i + 1 < argc) kBuckets = std::min(kMaxBuckets, (UINT)std::max(1, atoi(argv[++i]))); else if (atoi(argv[i]) > 0) sizes.push_back((UINT)atoi(argv[i])); } if (sizes.empty()) sizes = { 10000, 50000, 200000 };
    char exeDir[MAX_PATH]; GetModuleFileNameA(nullptr, exeDir, MAX_PATH); *strrchr(exeDir, '\\') = 0;
    CreateDevice(); CreatePipelines(); CreateTargets();
    printf("targets %ux%u, depth 0 near .. 1 far, pyramid %ux%u with %u levels, %u buckets\n", kW, kH, kHzbW, kHzbH, kHzbMips, kBuckets);
    bool ok = true; const int kCheckFrames = 64, kTimeFrames = 120, kWarm = 20;
    for (UINT n : sizes) {
        BuildScene(n); CreateSceneBuffers();
        printf("\n=== %u objects (%d x %d blocks, %zu vertices in the shared buffer) ===\n", N, gridSide, gridSide, verts.size());
        printf("check, %d frames (running, two sudden turns, twelve frames above the roofs); averages a frame:\n", kCheckFrames);
        const Mode checked[3] = { kTwoPhase, kTwoPhaseLean, kOnePhase };
        for (Mode m : checked) {
            std::string bmp = std::string(exeDir) + "\\frame_" + std::to_string(N) + ".bmp"; Check c = Verify(m, kCheckFrames, m == kTwoPhase ? bmp.c_str() : nullptr); const double fr = c.frames;
            printf("  %-34s in frustum %7.0f  truly visible %6.0f  drawn %6.0f (phase 1: %6.0f)  MISSED objects %u in %u frames, wrong pixels %u, equal-depth pixels %u\n", kModeName[m], c.inFrustum / fr, c.trulyVisible / fr, c.drawn / fr, c.drawnPhase1 / fr, c.missedObjects, c.framesWithMiss, c.wrongPixels, c.tiePixels);
            if (m != kOnePhase) { printf("  %-34s CPU reference of phase 2: disagrees with the GPU on %u decisions, misses %u visible objects; CPU time a frame: frustum %.3f ms, pyramid test %.3f ms\n", "", c.cpuGpuDiffer, c.cpuMissed, c.cpuFrustumMs / fr, c.cpuHzbMs / fr);
                                  if (c.missedObjects || c.cpuMissed || c.wrongPixels) ok = false; }
        }
        printf("timing, %d frames of steady walking (first %d dropped), ms a frame:\n", kTimeFrames, kWarm);
        printf("  %-38s %8s %8s %8s | %7s %7s %7s %7s %7s\n", "", "CPU", "GPU", "wall", "cull 1", "draw 1", "pyramid", "cull 2", "draw 2");
        for (int m = 0; m < kModes; ++m) {
            ResetHistory(); prevViewProj = MakeCamera(0, false).viewProj; Times sum = {}; double cull = 0; UINT64 draws = 0;
            for (int f = 0; f < kTimeFrames; ++f) { Times t; Frame((Mode)m, MakeCamera(f, false), false, t); if (f < kWarm) continue;
                sum.cpuRecord += t.cpuRecord; cull += t.cpuCull; sum.gpuTotal += t.gpuTotal; sum.wall += t.wall; draws += t.directDraws; for (int i = 0; i < 5; ++i) sum.gpu[i] += t.gpu[i]; }
            const double k = 1.0 / (kTimeFrames - kWarm);
            printf("  %-38s %8.3f %8.3f %8.3f | %7.3f %7.3f %7.3f %7.3f %7.3f", kModeName[m], (sum.cpuRecord + cull) * k, sum.gpuTotal * k, sum.wall * k, sum.gpu[0] * k, sum.gpu[1] * k, sum.gpu[2] * k, sum.gpu[3] * k, sum.gpu[4] * k);
            if (m == kDirect) printf("   (CPU: frustum %.3f + record %.3f, %llu draws)", cull * k, sum.cpuRecord * k, (unsigned long long)(draws / (kTimeFrames - kWarm)));
            printf("\n");
        }
    }
    printf("\n%s\n", ok ? "PASS: two-phase culling never left out a visible object; its picture equals the reference but for pixels where two drawn objects have equal depth" : "FAIL");
    return ok ? 0 : 1;
}

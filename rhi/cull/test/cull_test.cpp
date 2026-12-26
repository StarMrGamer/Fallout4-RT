// cull_test: offline test of the feedback occlusion culling (rhi\cull\f4cull_core.cpp, the code f4rhi.dll runs).
// No game, no window. A synthetic city in game units (1 m = 70 units) is drawn into off-screen targets the size and
// format of the game's (2560x1440, D24S8, depth range 0.01..1) while a camera moves through it the way a player does.
//
// Each frame plays the engine's part: frustum test on the processor, the survivors go into BSCuller-shaped batches
// (512 entries: spheres in blocks of four, object pointers, five flag bytes), f4cull::Batch clears the "visible" byte of
// what it hides, the rest is drawn; then f4cull::Resolve gets the depth buffer. The check draws every in-frustum
// object into a second set of targets with plain depth testing: each pixel whose object number differs between the two
// pictures is a wrong pixel, and an object that owns a pixel in the reference but was hidden is a missed object.
//
// usage: cull_test [-n objects] [-quick] [-only motion]      exit code 0 when the default settings leave no wrong pixel
//        in the motions named in kMustBeExact.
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
#include "../f4cull_core.h"
#include "draw_vs.h"
#include "draw_ps.h"
using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------- maths (row-major storage, column vectors: v' = M v)
struct V3 { float x, y, z; };
static V3 operator+(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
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
static void Planes(const M4& vp, P4 out[6])
{
    const float (*r)[4] = vp.m; float p[6][4];
    for (int k = 0; k < 4; ++k) { p[0][k] = r[3][k] + r[0][k]; p[1][k] = r[3][k] - r[0][k]; p[2][k] = r[3][k] + r[1][k]; p[3][k] = r[3][k] - r[1][k]; p[4][k] = r[2][k]; p[5][k] = r[3][k] - r[2][k]; }
    for (int i = 0; i < 6; ++i) { float l = sqrtf(p[i][0] * p[i][0] + p[i][1] * p[i][1] + p[i][2] * p[i][2]); out[i] = { p[i][0] / l, p[i][1] / l, p[i][2] / l, p[i][3] / l }; }
}
static bool InFrustum(const P4 pl[6], const P4& s) { for (int i = 0; i < 6; ++i) if (pl[i].x * s.x + pl[i].y * s.y + pl[i].z * s.z + pl[i].w < -s.w) return false; return true; }
[[noreturn]] static void Die(const char* what, HRESULT hr) { printf("FAILED: %s (0x%08lx)\n", what, (unsigned long)hr); fflush(stdout); ExitProcess(2); }
#define CHECK(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) Die(#x, hr_); } while (0)

// ---------------------------------------------------------------- constants
static const UINT kW = 2560, kH = 1440;
static const float kUnit = 70.0f;                       // game units a metre
static const float kNear = 10.0f, kFar = 300000.0f, kEye = 1.8f * kUnit;
static const float kFps = 60.0f;
static const DXGI_FORMAT kIdFmt = DXGI_FORMAT_R32_UINT;

struct Vtx { float p[3]; };
struct Mesh { UINT vFirst, vCount, iFirst, iCount; V3 centre; float radius; };
// What the core reads of a BSGeometry: the skin instance pointer and the type byte (offsets as in the game).
struct FakeGeometry { char head[0x140]; void* skin; char mid[0x10]; unsigned char type; char tail[7]; };
static_assert(offsetof(FakeGeometry, skin) == 0x140 && offsetof(FakeGeometry, type) == 0x158, "BSGeometry offsets");
struct Obj { M4 world; P4 sphere; UINT mesh; };
// A BSCuller as far as F4CullBatch describes it.
struct Culler { float spheres[2048]; void* objects[512]; unsigned char flags[512 * 5]; unsigned count; unsigned ids[512]; };

static ComPtr<ID3D12Device> dev; static ComPtr<ID3D12CommandQueue> queue; static ComPtr<ID3D12CommandAllocator> alloc; static ComPtr<ID3D12GraphicsCommandList> cl;
static ComPtr<ID3D12Fence> fence; static HANDLE fenceEvent; static UINT64 fenceValue;
static ComPtr<ID3D12DescriptorHeap> rtvHeap, dsvHeap; static UINT rtvStep, dsvStep;
static ComPtr<ID3D12RootSignature> drawRoot; static ComPtr<ID3D12PipelineState> drawPso;
static ComPtr<ID3D12Resource> idTex[2], depthTex[2], rbId[2], vb, ib, worlds, frameCb;
static M4* worldsAt; static unsigned char* frameCbAt; static D3D12_PLACED_SUBRESOURCE_FOOTPRINT idFoot; static const UINT* idAt[2];
static std::vector<Mesh> meshes; static std::vector<Vtx> verts; static std::vector<uint16_t> indices;
static std::vector<Obj> objs; static std::vector<FakeGeometry> geoms; static UINT N; static UINT moverId;
static int gridSide; static float gridOrigin; static const float kPitch = 48 * kUnit, kFoot = 16 * kUnit;

static D3D12_CPU_DESCRIPTOR_HANDLE Rtv(UINT i) { D3D12_CPU_DESCRIPTOR_HANDLE h = rtvHeap->GetCPUDescriptorHandleForHeapStart(); h.ptr += (SIZE_T)i * rtvStep; return h; }
static D3D12_CPU_DESCRIPTOR_HANDLE Dsv(UINT i) { D3D12_CPU_DESCRIPTOR_HANDLE h = dsvHeap->GetCPUDescriptorHandleForHeapStart(); h.ptr += (SIZE_T)i * dsvStep; return h; }
static void Tr(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b)
{
    D3D12_RESOURCE_BARRIER x = {}; x.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; x.Transition.pResource = r; x.Transition.StateBefore = a; x.Transition.StateAfter = b; x.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES; cl->ResourceBarrier(1, &x);
}
static void Submit()
{
    CHECK(cl->Close()); ID3D12CommandList* l = cl.Get(); queue->ExecuteCommandLists(1, &l);
    CHECK(queue->Signal(fence.Get(), ++fenceValue)); CHECK(fence->SetEventOnCompletion(fenceValue, fenceEvent)); WaitForSingleObject(fenceEvent, INFINITE);
    if (FAILED(dev->GetDeviceRemovedReason())) Die("device removed", dev->GetDeviceRemovedReason());
    CHECK(alloc->Reset()); CHECK(cl->Reset(alloc.Get(), nullptr));
}
static ComPtr<ID3D12Resource> Buffer(UINT64 bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state)
{
    ComPtr<ID3D12Resource> r; D3D12_HEAP_PROPERTIES h = {}; h.Type = heap; D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = bytes; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1; d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    CHECK(dev->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r))); return r;
}
static ComPtr<ID3D12Resource> Uploaded(const void* data, UINT64 bytes) { ComPtr<ID3D12Resource> r = Buffer(bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ); void* p; CHECK(r->Map(0, nullptr, &p)); memcpy(p, data, (size_t)bytes); r->Unmap(0, nullptr); return r; }
static ComPtr<ID3D12Resource> Texture(DXGI_FORMAT fmt, D3D12_RESOURCE_FLAGS f, D3D12_RESOURCE_STATES state, const D3D12_CLEAR_VALUE* clear)
{
    ComPtr<ID3D12Resource> r; D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT; D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = kW; d.Height = kH; d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = fmt; d.SampleDesc.Count = 1; d.Flags = f;
    CHECK(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, clear, IID_PPV_ARGS(&r))); return r;
}

static void CreateDevice()
{
    ComPtr<IDXGIFactory4> factory; CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> pick, a; std::wstring pickName;
    for (int pass = 0; pass < 2 && !pick; ++pass)   // first an adapter named NVIDIA, then any hardware adapter that gives a device
        for (UINT i = 0; factory->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d);
            const bool nvidia = wcsstr(d.Description, L"NVIDIA") != nullptr, software = (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
            if (!pick && !software && (pass == 1 || nvidia) && SUCCEEDED(D3D12CreateDevice(a.Get(), D3D_FEATURE_LEVEL_12_0, __uuidof(ID3D12Device), nullptr))) { pick = a; pickName = d.Description; }
            a.Reset();
        }
    if (!pick) Die("no Direct3D 12 adapter", E_FAIL);
    if (GetEnvironmentVariableA("CULL_TEST_DEBUG", nullptr, 0)) { ComPtr<ID3D12Debug> dbg; if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg)))) { dbg->EnableDebugLayer(); printf("Direct3D 12 debug layer on\n"); } }
    printf("adapter: %ls\n", pickName.c_str());
    CHECK(D3D12CreateDevice(pick.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev)));
    D3D12_COMMAND_QUEUE_DESC q = {}; q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT; CHECK(dev->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
    CHECK(dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc)));
    CHECK(dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&cl)));
    CHECK(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))); fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    D3D12_DESCRIPTOR_HEAP_DESC d = {}; d.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; d.NumDescriptors = 2; CHECK(dev->CreateDescriptorHeap(&d, IID_PPV_ARGS(&rtvHeap))); rtvStep = dev->GetDescriptorHandleIncrementSize(d.Type);
    d.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV; CHECK(dev->CreateDescriptorHeap(&d, IID_PPV_ARGS(&dsvHeap))); dsvStep = dev->GetDescriptorHandleIncrementSize(d.Type);
    {   // 0 frame constants b0, 1 object number b1, 2 world matrices t0
        D3D12_ROOT_PARAMETER p[3] = {}; p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[1].Constants.ShaderRegister = 1; p[1].Constants.Num32BitValues = 1; p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        D3D12_ROOT_SIGNATURE_DESC rd = {}; rd.NumParameters = 3; rd.pParameters = p; rd.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT; ComPtr<ID3DBlob> blob, err;
        CHECK(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &err)); CHECK(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&drawRoot)));
        const D3D12_INPUT_ELEMENT_DESC il[1] = { { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 } };
        D3D12_GRAPHICS_PIPELINE_STATE_DESC g = {}; g.pRootSignature = drawRoot.Get(); g.VS = { kDrawVs, sizeof kDrawVs }; g.PS = { kDrawPs, sizeof kDrawPs };
        g.BlendState.RenderTarget[0].RenderTargetWriteMask = 15; g.SampleMask = ~0u; g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; g.RasterizerState.CullMode = D3D12_CULL_MODE_BACK; g.RasterizerState.DepthClipEnable = TRUE;
        g.DepthStencilState.DepthEnable = TRUE; g.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL; g.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
        g.InputLayout = { il, 1 }; g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; g.NumRenderTargets = 1; g.RTVFormats[0] = kIdFmt; g.DSVFormat = DXGI_FORMAT_D24_UNORM_S8_UINT; g.SampleDesc.Count = 1;
        CHECK(dev->CreateGraphicsPipelineState(&g, IID_PPV_ARGS(&drawPso)));
    }
    D3D12_CLEAR_VALUE ci = {}; ci.Format = kIdFmt; D3D12_CLEAR_VALUE cd = {}; cd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; cd.DepthStencil.Depth = 1.0f;
    for (int i = 0; i < 2; ++i) {
        idTex[i] = Texture(kIdFmt, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET, &ci); dev->CreateRenderTargetView(idTex[i].Get(), nullptr, Rtv(i));
        depthTex[i] = Texture(DXGI_FORMAT_R24G8_TYPELESS, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL, D3D12_RESOURCE_STATE_DEPTH_WRITE, &cd);
        D3D12_DEPTH_STENCIL_VIEW_DESC dv = {}; dv.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; dv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D; dev->CreateDepthStencilView(depthTex[i].Get(), &dv, Dsv(i));
    }
    D3D12_RESOURCE_DESC idd = idTex[0]->GetDesc(); UINT64 idBytes; dev->GetCopyableFootprints(&idd, 0, 1, 0, &idFoot, nullptr, nullptr, &idBytes);
    for (int i = 0; i < 2; ++i) { rbId[i] = Buffer(idBytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST); CHECK(rbId[i]->Map(0, nullptr, reinterpret_cast<void**>(const_cast<UINT**>(&idAt[i])))); }
    frameCb = Buffer(256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ); CHECK(frameCb->Map(0, nullptr, reinterpret_cast<void**>(&frameCbAt)));
}

// ---------------------------------------------------------------- scene (the prototype's city, in game units)
static void AddTri(UINT first, UINT a, UINT b, UINT c, V3 out)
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
        for (int k = 0; k < 4; ++k) { float p[3]; p[axis] = cc[axis] + side * hh[axis]; p[u] = cc[u] + ((k & 1) ? hh[u] : -hh[u]); p[v] = cc[v] + ((k & 2) ? hh[v] : -hh[v]); verts.push_back({ { p[0], p[1], p[2] } }); }
        AddTri(m.vFirst, base, base + 1, base + 2, { n[0], n[1], n[2] }); AddTri(m.vFirst, base + 1, base + 3, base + 2, { n[0], n[1], n[2] });
    }
    meshes.push_back(m);
}
static void AddSphere(float r, int slices, int stacks)
{
    Mesh m = { (UINT)verts.size(), 0, (UINT)indices.size(), 0, { 0, 0, 0 }, r };
    for (int j = 0; j <= stacks; ++j) for (int i = 0; i <= slices; ++i) { float a = 6.2831853f * i / slices, b = 3.14159265f * j / stacks; verts.push_back({ { sinf(b) * cosf(a) * r, cosf(b) * r, sinf(b) * sinf(a) * r } }); }
    for (int j = 0; j < stacks; ++j) for (int i = 0; i < slices; ++i) {
        const UINT a = j * (slices + 1) + i, b = a + 1, c = a + slices + 1, d = c + 1; const Vtx& va = verts[m.vFirst + a]; const Vtx& vd = verts[m.vFirst + d]; V3 out = { va.p[0] + vd.p[0], va.p[1] + vd.p[1], va.p[2] + vd.p[2] };
        if (j) AddTri(m.vFirst, a, b, c, out); if (j + 1 < stacks) AddTri(m.vFirst, b, d, c, out);
    }
    m.vCount = (UINT)verts.size() - m.vFirst; m.iCount = (UINT)indices.size() - m.iFirst; meshes.push_back(m);
}
static const float kHeights[8] = { 16, 24, 32, 48, 64, 80, 96, 128 };
enum { kMeshGround, kMeshBuilding, kMeshCube = 9, kMeshWall, kMeshSphere, kMeshColumn, kMeshDoor };
static M4 World(V3 pos, float yaw, float s) { const float c = cosf(yaw) * s, sn = sinf(yaw) * s; return { { { c, 0, sn, pos.x }, { 0, s, 0, pos.y }, { -sn, 0, c, pos.z }, { 0, 0, 0, 1 } } }; }
static void Place(UINT id, V3 pos, float yaw, float s) { Obj& o = objs[id]; o.world = World(pos, yaw, s); V3 bc = Point(o.world, meshes[o.mesh].centre); o.sphere = { bc.x, bc.y, bc.z, meshes[o.mesh].radius * s }; }
static void BuildScene(UINT n)
{
    std::mt19937 rng(1234 + n); auto rnd = [&](float a, float b) { return a + (b - a) * (float)(rng() & 0xffffff) / 16777215.0f; };
    const float U = kUnit; const UINT blocks = std::max(16u, n / 150); gridSide = (int)ceilf(sqrtf((float)blocks)); gridOrigin = -0.5f * gridSide * kPitch; const float extent = 0.5f * gridSide * kPitch + 100 * U;
    AddBox({ 0, -0.5f * U, 0 }, { extent, 0.5f * U, extent });
    for (float h : kHeights) AddBox({ 0, h * 0.5f * U, 0 }, { kFoot, h * 0.5f * U, kFoot });
    AddBox({ 0, 0, 0 }, { 0.5f * U, 0.5f * U, 0.5f * U }); AddBox({ 0, 0, 0 }, { 2.0f * U, 1.25f * U, 0.15f * U }); AddSphere(0.5f * U, 24, 16); AddBox({ 0, 0, 0 }, { 0.2f * U, 1.5f * U, 0.2f * U });
    AddBox({ 0, 0, 0 }, { 6.0f * U, 4.0f * U, 0.1f * U });   // the "door": a large thin panel that slides (a moving occluder)
    auto add = [&](UINT mesh, V3 pos, float yaw, float s) { Obj o; o.mesh = mesh; objs.push_back(o); Place((UINT)objs.size() - 1, pos, yaw, s); };
    add(kMeshGround, { 0, 0, 0 }, 0, 1);
    std::vector<int> heightOf(gridSide * gridSide);
    for (int z = 0; z < gridSide; ++z) for (int x = 0; x < gridSide; ++x) { int h = rng() % 8; if (rng() % 100 < 15) h = -1;   // 15% of the blocks are open lots: long sight lines, clutter in the open
        heightOf[z * gridSide + x] = h; if (h >= 0) add(kMeshBuilding + h, { gridOrigin + (x + 0.5f) * kPitch, 0, gridOrigin + (z + 0.5f) * kPitch }, 0, 1); }
    moverId = (UINT)objs.size(); add(kMeshDoor, { 0, -1000 * U, 0 }, 0, 1);   // parked under the ground until the door motion places it
    while (objs.size() < n) {   // clutter: 60% inside buildings (never visible from the street), the rest on streets and roofs
        const int bx = rng() % gridSide, bz = rng() % gridSide; const int hi = heightOf[bz * gridSide + bx]; const float h = hi < 0 ? 0 : kHeights[hi] * U; const V3 centre = { gridOrigin + (bx + 0.5f) * kPitch, 0, gridOrigin + (bz + 0.5f) * kPitch };
        const UINT pick = rng() % 10, mesh = pick < 4 ? kMeshCube : pick < 6 ? kMeshWall : pick < 9 ? kMeshSphere : kMeshColumn; const float s = rnd(0.3f, 1.2f), r = meshes[mesh].radius * s;
        if (hi < 0) { add(mesh, { centre.x + rnd(-0.5f * kPitch, 0.5f * kPitch), r + rnd(0.01f, 1.5f) * U, centre.z + rnd(-0.5f * kPitch, 0.5f * kPitch) }, rnd(0, 6.28f), s); continue; }
        if (rng() % 10 < 6) add(mesh, { centre.x + rnd(-kFoot + 3 * U, kFoot - 3 * U), rnd(3 * U, h - 3 * U), centre.z + rnd(-kFoot + 3 * U, kFoot - 3 * U) }, rnd(0, 6.28f), s);
        else { const float dx = rnd(-0.5f * kPitch, 0.5f * kPitch), dz = rnd(-0.5f * kPitch, 0.5f * kPitch); const bool roof = fabsf(dx) < kFoot + 3 * U && fabsf(dz) < kFoot + 3 * U;
               if (roof && (fabsf(dx) > kFoot - 3 * U || fabsf(dz) > kFoot - 3 * U)) continue;   // would poke through a wall
               add(mesh, { centre.x + dx, (roof ? h : 0) + r + rnd(0.01f, 1.5f) * U, centre.z + dz }, rnd(0, 6.28f), s); }
    }
    N = (UINT)objs.size(); geoms.resize(N); memset(geoms.data(), 0, N * sizeof(FakeGeometry));
    for (UINT i = 0; i < N; ++i) { const UINT k = rng() % 100; geoms[i].type = k == 0 ? 4 : k == 1 ? 15 : k < 40 ? 8 : 3; if (k == 2 || k == 3) geoms[i].skin = &geoms[i]; }   // 1% dynamic, 1% combined, 2% skinned: never to be hidden
    vb = Uploaded(verts.data(), verts.size() * sizeof(Vtx)); ib = Uploaded(indices.data(), indices.size() * 2);
    worlds = Buffer((UINT64)N * 64, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ); CHECK(worlds->Map(0, nullptr, reinterpret_cast<void**>(&worldsAt)));
    for (UINT i = 0; i < N; ++i) worldsAt[i] = objs[i].world;
}

// ---------------------------------------------------------------- camera motions (60 frames a second)
struct Pose { V3 eye; float yaw, pitch; };
static float Street(int k) { return gridOrigin + k * kPitch; }   // the centre line of street k (streets lie between the blocks)
typedef Pose MotionFn(int f);
static const float kWalk = 100.0f / kFps, kRun = 370.0f / kFps, kSprint = 555.0f / kFps;   // units a frame
static Pose Along(int f, float speed) { const int k = gridSide / 2; return { { Street(k), kEye, Street(k - 3) + 0.35f * kPitch + speed * f }, 0.5f * sinf(f * 0.02f), 0.12f * sinf(f * 0.013f) }; }
static Pose MStill(int) { return Along(0, 0); }
static Pose MWalk(int f) { return Along(f, kWalk); }
static Pose MRun(int f) { return Along(f, kRun); }
static Pose MSprint(int f) { return Along(f, kSprint); }
static Pose MTurn(int f) { const int k = gridSide / 2; return { { Street(k), kEye, Street(k) }, f * 3.0f * 3.14159265f / 180.0f, 0.05f }; }               // 180 degrees a second, at a crossing
static Pose MFlick(int f) { const int k = gridSide / 2; return { { Street(k), kEye, Street(k) + 0.3f * kPitch }, (float)(f / 30) * 1.5708f + 0.3f, 0.0f }; }      // 90 degrees at once, twice a second
static Pose MStrafe(int f) { const int k = gridSide / 2; return { { Street(k), kEye, Street(k - 1) - 0.45f * kPitch + kRun * f }, 1.5708f, 0.0f }; }             // running past corners, looking sideways down the cross streets
static Pose MStopGo(int f) { int go = 0; for (int i = 0; i < f; ++i) if ((i / 20) % 2 == 0) ++go; Pose p = Along(0, 0); p.eye.z += kRun * go; p.yaw = 0.3f; return p; }   // full speed from one frame to the next, every 20 frames
static Pose MTeleport(int f) { const int j = f / 45, k = gridSide / 2 + (j % 3) - 1; return { { Street(k + (j & 1)), kEye, Street(gridSide / 2 - 2 + 2 * (j % 3)) + 0.2f * kPitch }, 1.1f * j, 0.0f }; }   // another place every 45 frames
static Pose MJump(int f) { Pose p = Along(f, kRun); const float t = (f % 60) / 60.0f; p.eye.y += 4.0f * kUnit * 4 * t * (1 - t) * ((f / 60) % 2 ? 1.0f : 0.0f); return p; }   // running, with a 4 m hop every other second (a jet-pack hop)
static Pose MDoor(int) { const int k = gridSide / 2; return { { Street(k), kEye, Street(k - 2) + 0.4f * kPitch }, 0, 0 }; }
struct Motion { const char* name; MotionFn* fn; int frames; bool door; };
static const Motion kMotions[] = {
    { "still", MStill, 60, false }, { "walk", MWalk, 300, false }, { "run", MRun, 300, false }, { "sprint", MSprint, 300, false },
    { "turn 180/s", MTurn, 240, false }, { "flick 90", MFlick, 150, false }, { "strafe corner", MStrafe, 300, false }, { "stop-go", MStopGo, 240, false },
    { "hop", MJump, 240, false }, { "teleport", MTeleport, 180, false }, { "sliding door", MDoor, 240, true } };
static const char* const kMustBeExact[] = { "still", "walk", "run", "sprint", "turn 180/s", "flick 90", "strafe corner", "stop-go", "hop", "teleport" };

// ---------------------------------------------------------------- one run
static bool g_verbose;
struct Row { const char* config; const char* motion; int frames; double inFrustum, visible, drawn, hiddenIneligible; unsigned long long wrongPixels, wrongMax, wrongFrames, missed, restoreBad; f4cull::Stats st; };
static std::vector<Culler> cullers; static std::vector<UINT> inFr, drawList; static std::vector<unsigned char> isHidden, owns;

static void DrawSet(int target, const std::vector<UINT>& list, float scale)
{
    D3D12_CPU_DESCRIPTOR_HANDLE rt = Rtv(target), ds = Dsv(target); cl->OMSetRenderTargets(1, &rt, FALSE, &ds);
    const float zero[4] = { 0, 0, 0, 0 }; cl->ClearRenderTargetView(rt, zero, 0, nullptr); cl->ClearDepthStencilView(ds, D3D12_CLEAR_FLAG_DEPTH | D3D12_CLEAR_FLAG_STENCIL, 1.0f, 0, 0, nullptr);
    D3D12_VIEWPORT vp = { 0, 0, floorf(kW * scale), floorf(kH * scale), 0.01f, 1.0f }; D3D12_RECT sc = { 0, 0, (LONG)vp.Width, (LONG)vp.Height }; cl->RSSetViewports(1, &vp); cl->RSSetScissorRects(1, &sc);   // the game's depth range: the world from 0.01
    cl->SetGraphicsRootSignature(drawRoot.Get()); cl->SetPipelineState(drawPso.Get()); cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    D3D12_VERTEX_BUFFER_VIEW vv = { vb->GetGPUVirtualAddress(), (UINT)(verts.size() * sizeof(Vtx)), sizeof(Vtx) }; D3D12_INDEX_BUFFER_VIEW iv = { ib->GetGPUVirtualAddress(), (UINT)(indices.size() * 2), DXGI_FORMAT_R16_UINT };
    cl->IASetVertexBuffers(0, 1, &vv); cl->IASetIndexBuffer(&iv);
    cl->SetGraphicsRootConstantBufferView(0, frameCb->GetGPUVirtualAddress()); cl->SetGraphicsRootShaderResourceView(2, worlds->GetGPUVirtualAddress());
    for (UINT id : list) { const Mesh& m = meshes[objs[id].mesh]; cl->SetGraphicsRoot32BitConstant(1, id, 0); cl->DrawIndexedInstanced(m.iCount, 1, m.iFirst, (INT)m.vFirst, 0); }
}

static Row Run(const char* configName, f4cull::Config cfg, const Motion& mo, float scale, bool wait)
{
    Row row = {}; row.config = configName; row.motion = mo.name;
    f4cull::Shutdown();
    cfg.typeOffset = (unsigned)offsetof(FakeGeometry, type); cfg.skinOffset = (unsigned)offsetof(FakeGeometry, skin); cfg.typeMask = (1u << 3) | (1u << 5) | (1u << 8);
    const bool culling = cfg.mode != 0;
    if (culling && !f4cull::Init(dev.Get(), queue.Get(), cfg, nullptr)) Die("f4cull::Init", E_FAIL);
    const UINT w = (UINT)floorf(kW * scale), h = (UINT)floorf(kH * scale);
    Place(moverId, { 0, -1000 * kUnit, 0 }, 0, 1); worldsAt[moverId] = objs[moverId].world;
    const int warm = 24; isHidden.assign(N, 0); owns.assign(N, 0);
    for (int f = -warm; f < mo.frames; ++f) {
        const int mf = f < 0 ? 0 : f; Pose p = mo.fn(mf);
        if (mo.door) {   // a panel 4 m in front of the camera slides sideways at 1.5 m a second and back
            const float t = (float)mf / kFps, x = 5.0f * kUnit * (1.0f - cosf(t * 1.2f));
            Place(moverId, { p.eye.x + x, kEye, p.eye.z + 4.0f * kUnit }, 0, 1); worldsAt[moverId] = objs[moverId].world;
        }
        V3 dir = { sinf(p.yaw) * cosf(p.pitch), sinf(p.pitch), cosf(p.yaw) * cosf(p.pitch) };
        M4 proj = Persp(1.2f, (float)kW / kH, kNear, kFar);
        static const float jit[8][2] = { { 0.0f, -0.167f }, { -0.25f, 0.167f }, { 0.25f, -0.389f }, { -0.375f, -0.056f }, { 0.125f, 0.278f }, { -0.125f, -0.278f }, { 0.375f, 0.056f }, { -0.438f, 0.389f } };
        proj.m[0][2] += 2.0f * jit[(f + warm) & 7][0] / w; proj.m[1][2] += 2.0f * jit[(f + warm) & 7][1] / h;   // temporal jitter, as the game's matrix has it
        const M4 vp = Mul(proj, LookTo(p.eye, dir)); P4 planes[6]; Planes(vp, planes);
        memcpy(frameCbAt, &vp, sizeof vp);
        // the engine's part: frustum test, cullers of 512
        inFr.clear(); for (UINT i = 0; i < N; ++i) if (InFrustum(planes, objs[i].sphere)) inFr.push_back(i);
        cullers.resize((inFr.size() + 511) / 512 + 1);
        for (size_t k = 0; k < cullers.size(); ++k) cullers[k].count = 0;
        for (size_t k = 0; k < inFr.size(); ++k) { Culler& cu = cullers[k / 512]; const unsigned e = cu.count++; const Obj& o = objs[inFr[k]];
            float* b = cu.spheres + (e >> 2) * 16 + (e & 3); b[0] = o.sphere.x; b[4] = o.sphere.y; b[8] = o.sphere.z; b[12] = o.sphere.w;
            cu.objects[e] = &geoms[inFr[k]]; cu.ids[e] = inFr[k]; unsigned char* fl = cu.flags + e * 5; fl[0] = 1; fl[1] = fl[2] = fl[3] = fl[4] = 0; }
        drawList.clear();
        if (culling) {
            const float eye[3] = { p.eye.x, p.eye.y, p.eye.z };
            F4CullBatch open = {}; open.first = 1; open.eye = eye; f4cull::Batch(&open);
            for (Culler& cu : cullers) { if (!cu.count) continue; F4CullBatch b = {}; b.count = cu.count; b.spheres = cu.spheres; b.objects = cu.objects; b.flags = cu.flags; b.flagStride = 5; f4cull::Batch(&b); }
        }
        for (Culler& cu : cullers) for (unsigned e = 0; e < cu.count; ++e) {
            const UINT id = cu.ids[e]; const bool hid = cu.flags[e * 5] == 0; isHidden[id] = hid;
            if (!hid) drawList.push_back(id);
            else if (geoms[id].skin || (geoms[id].type != 3 && geoms[id].type != 8)) ++row.hiddenIneligible;
        }
        if (culling) { f4cull::Restore(); for (Culler& cu : cullers) for (unsigned e = 0; e < cu.count; ++e) if (cu.flags[e * 5] != 1) ++row.restoreBad; }
        DrawSet(0, drawList, scale); DrawSet(1, inFr, scale);
        for (int i = 0; i < 2; ++i) {
            Tr(idTex[i].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_TEXTURE_COPY_LOCATION src = {}; src.pResource = idTex[i].Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; D3D12_TEXTURE_COPY_LOCATION dst = {}; dst.pResource = rbId[i].Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = idFoot;
            cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr); Tr(idTex[i].Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        }
        Submit();
        if (culling) {
            f4cull::ResolveArgs a = {}; a.depth = depthTex[0].Get(); a.viewFormat = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; a.state = D3D12_RESOURCE_STATE_DEPTH_WRITE; a.width = w; a.height = h;
            a.worldToClip = &vp.m[0][0]; a.depthOffset = 0.01f; a.depthScale = 0.99f;
            f4cull::Resolve(a);
            if (wait) f4cull::Wait();   // the answer is there when the next frame begins, as in a game whose GPU keeps up
        }
        if (f < 0) { if (f == -1 && culling) { f4cull::Stats drop; f4cull::GetStats(&drop, true); } continue; }
        // the check
        unsigned long long wrong = 0; std::fill(owns.begin(), owns.end(), (unsigned char)0);
        for (UINT y = 0; y < h; ++y) {
            const UINT* a = reinterpret_cast<const UINT*>(reinterpret_cast<const unsigned char*>(idAt[0]) + (size_t)y * idFoot.Footprint.RowPitch);
            const UINT* b = reinterpret_cast<const UINT*>(reinterpret_cast<const unsigned char*>(idAt[1]) + (size_t)y * idFoot.Footprint.RowPitch);
            for (UINT x = 0; x < w; ++x) { if (a[x] != b[x]) ++wrong; if (b[x]) owns[b[x] - 1] = 1; }
        }
        unsigned vis = 0, missed = 0; for (UINT id : inFr) { vis += owns[id]; if (owns[id] && isHidden[id]) ++missed; }
        row.wrongPixels += wrong; if (wrong > row.wrongMax) row.wrongMax = wrong; if (wrong) ++row.wrongFrames; row.missed += missed;
        row.inFrustum += inFr.size(); row.visible += vis; row.drawn += drawList.size(); ++row.frames;
    }
    if (g_verbose) {   // the depth buffer itself and the pictures, read back
        D3D12_RESOURCE_DESC dd = depthTex[0]->GetDesc(); D3D12_PLACED_SUBRESOURCE_FOOTPRINT foot; UINT64 bytes = 0; dev->GetCopyableFootprints(&dd, 0, 1, 0, &foot, nullptr, nullptr, &bytes);
        ComPtr<ID3D12Resource> rb = Buffer(bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        Tr(depthTex[0].Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION src = {}; src.pResource = depthTex[0].Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; D3D12_TEXTURE_COPY_LOCATION dst = {}; dst.pResource = rb.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = foot;
        cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr); Tr(depthTex[0].Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE); Submit();
        const unsigned char* p; CHECK(rb->Map(0, nullptr, reinterpret_cast<void**>(const_cast<unsigned char**>(&p)))); UINT lo = ~0u, hi = 0; size_t nFar = 0, ids = 0;
        for (UINT y = 0; y < kH; ++y) { const UINT* r = reinterpret_cast<const UINT*>(p + (size_t)y * foot.Footprint.RowPitch); const UINT* a = reinterpret_cast<const UINT*>(reinterpret_cast<const unsigned char*>(idAt[1]) + (size_t)y * idFoot.Footprint.RowPitch);
            for (UINT x = 0; x < kW; ++x) { const UINT v = r[x] & 0xffffff; lo = std::min(lo, v); hi = std::max(hi, v); if (v == 0xffffff) ++nFar; if (a[x]) ++ids; } }
        printf("    depth buffer (format %d, row pitch %u): %.6f..%.6f, pixels at the far value %zu, pixels with an object in the reference %zu\n", (int)foot.Footprint.Format, foot.Footprint.RowPitch, lo / 16777215.0, hi / 16777215.0, nFar, ids);
    }
    if (culling && g_verbose) for (unsigned mip = 0; mip < 12; mip += 3) {
        unsigned pw = 0, ph = 0; if (!f4cull::DebugReadPyramid(mip, nullptr, &pw, &ph)) break; std::vector<float> t((size_t)pw * ph * 4); f4cull::DebugReadPyramid(mip, t.data(), &pw, &ph);
        float lo = 1e9f, hi = -1e9f, nlo = 1e9f, st = 0; size_t zero = 0; for (size_t i = 0; i < (size_t)pw * ph; ++i) { lo = std::min(lo, t[i * 4]); hi = std::max(hi, t[i * 4]); nlo = std::min(nlo, t[i * 4 + 1]); st = std::max(st, t[i * 4 + 2]); if (t[i * 4] == 0) ++zero; }
        printf("    pyramid level %u: %ux%u, farthest %.6f..%.6f, nearest from %.6f, largest step %.6f, texels at 0: %zu\n", mip, pw, ph, lo, hi, nlo, st, zero);
    }
    if (culling) { f4cull::Wait(); f4cull::GetStats(&row.st, true); }
    row.inFrustum /= row.frames; row.visible /= row.frames; row.drawn /= row.frames;
    return row;
}

static void Print(const Row& r)
{
    const double fr = r.frames, n = r.st.frames ? (double)r.st.frames : 1;
    printf("%-14s %-14s %4d  %7.0f %6.0f %7.0f %5.1f%%  %9llu %7llu %4llu %5llu  %5llu %7llu %6llu  %4.2f  %5.3f %5.3f %5.3f  %5.3f%s%s\n", r.config, r.motion, r.frames, r.inFrustum, r.visible, r.drawn,
        r.inFrustum > 0 ? 100.0 * (r.inFrustum - r.drawn) / r.inFrustum : 0, r.wrongPixels, r.wrongMax, r.wrongFrames, r.missed, r.st.late, r.st.lateAreaMax, r.st.revealed,
        r.st.ageFrames ? (double)r.st.ageSum / r.st.ageFrames : 0, r.st.beginMs / n, r.st.batchMs / n, r.st.resolveMs / n, r.st.gpuSamples ? r.st.gpuMs / r.st.gpuSamples : 0,
        r.restoreBad ? "  RESTORE FAILED" : "", r.hiddenIneligible ? "  HID A SKINNED OR EXCLUDED OBJECT" : "");
    if (g_verbose) { printf("    frames %llu resolves %llu noRing %llu noAnswer %llu candidates %llu tested %llu hidden %llu would %llu moved %llu fresh %llu slots %u levels:", r.st.frames, r.st.resolves, r.st.noRing, r.st.noAnswer, r.st.candidates, r.st.tested, r.st.hidden, r.st.wouldHide, r.st.moved, r.st.fresh, r.st.slots);
        for (unsigned long long v : r.st.level) printf(" %llu", v); printf("\n"); }
    (void)fr; fflush(stdout);
}

int main(int argc, char** argv)
{
    UINT n = 60000; bool quick = false; const char* only = nullptr;
    for (int i = 1; i < argc; ++i) { if (!strcmp(argv[i], "-n") && i + 1 < argc) n = (UINT)atoi(argv[++i]); else if (!strcmp(argv[i], "-quick")) quick = true; else if (!strcmp(argv[i], "-v")) g_verbose = true; else if (!strcmp(argv[i], "-only") && i + 1 < argc) only = argv[++i]; }
    CreateDevice(); BuildScene(n); Submit();
    printf("scene: %u objects, %d x %d blocks; %ux%u, D24S8, depth 0.01..1; %.0f frames a second; walk %.1f, run %.1f, sprint %.1f units a frame\n", N, gridSide, gridSide, kW, kH, kFps, kWalk, kRun, kSprint);
    struct Cfg { const char* name; f4cull::Config c; float scale; bool wait; }; std::vector<Cfg> cfgs;
    f4cull::Config d; d.mode = 1;
    cfgs.push_back({ "default", d, 1.0f, true });
    if (!quick) {
        f4cull::Config c = d; c.mode = 0; cfgs.push_back({ "culling off", c, 1.0f, true });
        cfgs.push_back({ "no wait", d, 1.0f, false });
        c = d; c.delay = 2; c.maxAge = 4; cfgs.push_back({ "answer 2 late", c, 1.0f, true });
        c = d; c.delay = 3; c.maxAge = 5; cfgs.push_back({ "answer 3 late", c, 1.0f, true });
        c = d; c.edge = 0; cfgs.push_back({ "no edge rule", c, 1.0f, true });
        c = d; c.silhouette = 0; cfgs.push_back({ "no silhouette", c, 1.0f, true });
        c = d; c.silhouette = 0.02f; cfgs.push_back({ "silhouette .02", c, 1.0f, true });
        c = d; c.silhouette = 0.15f; cfgs.push_back({ "silhouette .15", c, 1.0f, true });
        c = d; c.guardPixels = 8; cfgs.push_back({ "guard 8 px", c, 1.0f, true });
        c = d; c.margin = 0; cfgs.push_back({ "margin 0", c, 1.0f, true });
        c = d; c.margin = 4; cfgs.push_back({ "margin 4", c, 1.0f, true });
        c = d; c.frames = 1; cfgs.push_back({ "frames 1", c, 1.0f, true });
        c = d; c.mode = 2; cfgs.push_back({ "count only", c, 1.0f, true });
        cfgs.push_back({ "scale 0.67", d, 0.67f, true });
    }
    printf("\n%-14s %-14s %4s  %7s %6s %7s %6s  %9s %7s %4s %5s  %5s %7s %6s  %4s  %5s %5s %5s  %5s\n", "settings", "motion", "frms", "frustum", "seen", "drawn", "saved", "wrong px", "worst", "frms", "objs", "late", "rect px", "margin", "age", "begin", "batch", "rslve", "GPU");
    int bad = 0;
    for (const Cfg& c : cfgs) {
        for (const Motion& mo : kMotions) {
            if (only && !strstr(mo.name, only)) continue;
            Row r = Run(c.name, c.c, mo, c.scale, c.wait); Print(r);
            if (r.restoreBad || r.hiddenIneligible) ++bad;
            if (!strcmp(c.name, "default") && r.wrongPixels) for (const char* m : kMustBeExact) if (!strcmp(m, mo.name)) ++bad;
            if (c.c.mode == 2 && r.wrongPixels) ++bad;
        }
        printf("\n");
    }
    f4cull::Shutdown();
    { ComPtr<ID3D12InfoQueue> iq; if (SUCCEEDED(dev.As(&iq))) { const UINT64 nm = iq->GetNumStoredMessages(); printf("debug layer: %llu messages\n", (unsigned long long)nm);
        for (UINT64 i = 0; i < nm && i < 12; ++i) { SIZE_T len = 0; iq->GetMessage(i, nullptr, &len); std::vector<char> buf(len); D3D12_MESSAGE* m = reinterpret_cast<D3D12_MESSAGE*>(buf.data()); if (SUCCEEDED(iq->GetMessage(i, m, &len))) printf("  %s\n", m->pDescription); }
        if (nm) ++bad; } }
    printf("columns: frustum / seen / drawn = objects a frame that pass the frustum test / own a pixel in the reference / are drawn with culling; wrong px = pixels that differ from the reference, summed,\n"
           "worst frame, frames with any, objs = hidden objects that owned a pixel (summed over frames); late / rect px / margin = the layer's own counters: objects hidden in a frame whose test then said\n"
           "visible, the largest such rectangle, objects brought back by the camera-move margin; age = frames between a depth buffer and the use of its answer; begin / batch / rslve = ms a frame on the calling thread; GPU = ms a frame.\n");
    printf(bad ? "RESULT: FAILED (%d)\n" : "RESULT: passed\n", bad);
    return bad ? 1 : 0;
}

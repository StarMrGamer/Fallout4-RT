// The sun shafts' trace (shaders\godrays.hlsl) outside the game: the compute shader (every card but NVIDIA's) against the pixel
// shader (NVIDIA's), on the same scene, texel for texel, with the time each takes on the graphics card.
//   shafts_test.exe [part of the card's name] [-compute] [-save file] [-with file]
//     -compute     leaves the pixel shader out: for cards that are not NVIDIA's, which never run it (issue 17)
//     -save, -with write the compute shader's values, or compare them with a file another card wrote
// Built by rt\test\build.ps1; needs the headers rhi\build.ps1 makes in rhi\out (run that first).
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
#include <vector>
#include "../../out/rayview_vs.h"
#include "../../out/godrays_ps.h"
#include "../../out/godrays_cs.h"
using Microsoft::WRL::ComPtr;
static ComPtr<ID3D12Device5> dev; static ComPtr<ID3D12CommandQueue> queue; static ComPtr<ID3D12CommandAllocator> alloc; static ComPtr<ID3D12GraphicsCommandList4> list;
static ComPtr<ID3D12Fence> fence; static UINT64 fenceAt = 0; static int failures = 0;
static void Check(HRESULT hr, const char* what) { if (SUCCEEDED(hr)) return; printf("FAIL  %s: 0x%08lx (device 0x%08lx)\n", what, hr, dev ? dev->GetDeviceRemovedReason() : 0); exit(2); }
static void Expect(bool ok, const char* what) { printf("%s  %s\n", ok ? "pass" : "FAIL", what); if (!ok) ++failures; }
static void Begin() { Check(alloc->Reset(), "allocator"); Check(list->Reset(alloc.Get(), nullptr), "list"); }
static void Run(const char* what)
{
    Check(list->Close(), what); ID3D12CommandList* l[] = { list.Get() }; queue->ExecuteCommandLists(1, l); Check(queue->Signal(fence.Get(), ++fenceAt), what);
    const HANDLE e = CreateEventA(nullptr, FALSE, FALSE, nullptr); fence->SetEventOnCompletion(fenceAt, e); WaitForSingleObject(e, 10000); CloseHandle(e); Check(dev->GetDeviceRemovedReason(), what);
}
static ComPtr<ID3D12Resource> Buffer(UINT64 size, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state, bool uav = false, const void* data = nullptr)
{
    D3D12_HEAP_PROPERTIES h = {}; h.Type = heap; D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = (size + 255) & ~255ull; d.Height = d.DepthOrArraySize = d.MipLevels = 1; d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (uav) d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS; ComPtr<ID3D12Resource> r; Check(dev->CreateCommittedResource(&h, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r)), "buffer");
    if (data) { void* at; Check(r->Map(0, nullptr, &at), "map"); memcpy(at, data, size); r->Unmap(0, nullptr); } return r;
}
static ComPtr<ID3D12Resource> Texture(UINT w, UINT h, DXGI_FORMAT f, D3D12_RESOURCE_FLAGS flags)
{
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT; D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = d.MipLevels = 1; d.Format = f; d.SampleDesc.Count = 1; d.Flags = flags;
    ComPtr<ID3D12Resource> r; Check(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&r)), "texture"); return r;
}
static void Barrier(ID3D12Resource* r, D3D12_RESOURCE_STATES a, D3D12_RESOURCE_STATES b) { D3D12_RESOURCE_BARRIER x = {}; x.Transition = { r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, a, b }; list->ResourceBarrier(1, &x); }
static void Copy(ID3D12Resource* tex, ID3D12Resource* buf, UINT w, UINT h, DXGI_FORMAT f, UINT pitch, bool toTexture)
{
    D3D12_TEXTURE_COPY_LOCATION t = {}, b = {}; t.pResource = tex; t.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX; b.pResource = buf; b.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; b.PlacedFootprint.Footprint = { f, w, h, 1, pitch };
    const D3D12_RESOURCE_STATES s = toTexture ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COPY_SOURCE; Barrier(tex, D3D12_RESOURCE_STATE_COMMON, s);
    if (toTexture) list->CopyTextureRegion(&t, 0, 0, 0, &b, nullptr); else list->CopyTextureRegion(&b, 0, 0, 0, &t, nullptr); Barrier(tex, s, D3D12_RESOURCE_STATE_COMMON);
}
static float Half(uint16_t h) { const int e = (h >> 10) & 31, m = h & 1023; const float v = e == 0 ? ldexpf((float)m, -24) : e == 31 ? (m ? NAN : INFINITY) : ldexpf((float)(m | 1024), e - 25); return h & 0x8000 ? -v : v; }
static uint32_t ToHalf(float f) { if (f <= 0) return 0; int e; const float m = frexpf(f, &e); e += 14; if (e <= 0) return 0; return (uint32_t)((e << 10) | (int)((m * 2 - 1) * 1024)); }
static uint32_t seed = 1; static float Rnd() { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) / 16777216.0f; }

int main(int argc, char** argv)
{
    const char* want = "", *save = nullptr, *with = nullptr; bool pixel = true;
    for (int i = 1; i < argc; ++i) { if (!strcmp(argv[i], "-compute")) pixel = false; else if (!strcmp(argv[i], "-save") && i + 1 < argc) save = argv[++i]; else if (!strcmp(argv[i], "-with") && i + 1 < argc) with = argv[++i]; else want = argv[i]; }
    ComPtr<IDXGIFactory6> factory; Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "factory"); ComPtr<IDXGIAdapter1> card; char name[128] = "";
    for (UINT i = 0; factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&card)) == S_OK; ++i) { DXGI_ADAPTER_DESC1 d; card->GetDesc1(&d); sprintf_s(name, "%ls", d.Description); if (strstr(name, want)) break; card.Reset(); }
    if (!card) { printf("no card named \"%s\"\n", want); return 2; }
    Check(D3D12CreateDevice(card.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&dev)), "device");
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5 = {}; dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof o5); printf("%s, ray tracing tier %d\n", name, (int)o5.RaytracingTier); if (o5.RaytracingTier < D3D12_RAYTRACING_TIER_1_1) return 2;
    D3D12_COMMAND_QUEUE_DESC qd = {}; Check(dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)), "queue"); Check(dev->CreateCommandAllocator(qd.Type, IID_PPV_ARGS(&alloc)), "allocator");
    Check(dev->CreateCommandList(0, qd.Type, alloc.Get(), nullptr, IID_PPV_ARGS(&list)), "list"); Check(list->Close(), "list"); Check(dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");

    // The scene: a street of 900 boxes and 1200 clumps of 64 leaf cards cut out by a texture's alpha; the camera stands in it at the origin.
    const UINT W = 1708, H = 960, kLeaves = 64, kBoxes = 900, kClumps = 1200;
    std::vector<float> box, leaf; std::vector<uint32_t> uv;
    for (int f = 0; f < 6; ++f) for (int k = 0; k < 6; ++k) { static const int c[6][2] = { {0,0},{1,0},{0,1},{1,0},{1,1},{0,1} }; float v[3]; const int a = f / 2; v[a] = f & 1 ? 0.5f : -0.5f; v[(a + 1) % 3] = c[k][0] - 0.5f; v[(a + 2) % 3] = c[k][1] - 0.5f; box.insert(box.end(), v, v + 3); }
    for (UINT i = 0; i < kLeaves; ++i) { const float x = Rnd() - 0.5f, y = Rnd() - 0.5f, z = Rnd() - 0.5f, t = Rnd() * 6.28f, u = Rnd() * 2 - 1, s = 0.16f; const float a[3] = { cosf(t) * s, sinf(t) * s, 0 }, b[3] = { -sinf(t) * u * s, cosf(t) * u * s, s };
        static const int c[6][2] = { {0,0},{1,0},{0,1},{1,0},{1,1},{0,1} }; for (auto& k : c) { const float v[3] = { x + a[0] * k[0] + b[0] * k[1], y + a[1] * k[0] + b[1] * k[1], z + a[2] * k[0] + b[2] * k[1] }; leaf.insert(leaf.end(), v, v + 3); uv.push_back(ToHalf((float)k[0]) | ToHalf((float)k[1]) << 16); } }
    auto boxVb = Buffer(box.size() * 4, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, false, box.data()), leafVb = Buffer(leaf.size() * 4, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, false, leaf.data()), uvs = Buffer(uv.size() * 4, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, false, uv.data());
    ComPtr<ID3D12Resource> blas[2], tlas, scratch = Buffer(16 << 20, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, true);
    auto build = [&](const D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS& in, ComPtr<ID3D12Resource>& out) {
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO p = {}; dev->GetRaytracingAccelerationStructurePrebuildInfo(&in, &p); if (p.ScratchDataSizeInBytes > (16 << 20)) { printf("scratch too small\n"); exit(2); }
        out = Buffer(p.ResultDataMaxSizeInBytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, true); D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC b = {}; b.Inputs = in; b.DestAccelerationStructureData = out->GetGPUVirtualAddress(); b.ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress();
        Begin(); list->BuildRaytracingAccelerationStructure(&b, 0, nullptr); Run("scene build"); };
    for (int i = 0; i < 2; ++i) { D3D12_RAYTRACING_GEOMETRY_DESC g = {}; g.Flags = i ? D3D12_RAYTRACING_GEOMETRY_FLAG_NONE : D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE; g.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT; g.Triangles.VertexCount = i ? kLeaves * 6 : 36; g.Triangles.VertexBuffer = { (i ? leafVb : boxVb)->GetGPUVirtualAddress(), 12 };
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in = {}; in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL; in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE; in.NumDescs = 1; in.pGeometryDescs = &g; build(in, blas[i]); }
    std::vector<D3D12_RAYTRACING_INSTANCE_DESC> inst; struct Info { UINT uvBase, tile; float alphaRef; UINT corners; }; std::vector<Info> info;
    for (UINT i = 0; i < kBoxes + kClumps; ++i) { const bool b = i < kBoxes; const float x = (Rnd() - 0.5f) * 16000, y = Rnd() * 20000, s = b ? 200 + Rnd() * 500 : 300 + Rnd() * 300, z = b ? s * 1.5f - 300 : -100 + Rnd() * 900; if (fabsf(x) < s && y < s * 2) continue;
        D3D12_RAYTRACING_INSTANCE_DESC d = {}; d.Transform[0][0] = d.Transform[1][1] = s; d.Transform[2][2] = b ? s * 3 : s; d.Transform[0][3] = x; d.Transform[1][3] = y; d.Transform[2][3] = z; d.InstanceMask = 0xff; d.InstanceID = i; d.AccelerationStructure = blas[!b]->GetGPUVirtualAddress(); inst.push_back(d); info.push_back({ 0, (UINT)((i & 1) * 128), 0.5f, 0 }); }
    auto instances = Buffer(inst.size() * sizeof inst[0], D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, false, inst.data()), infos = Buffer(info.size() * sizeof info[0], D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, false, info.data());
    { D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS in = {}; in.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL; in.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE; in.NumDescs = (UINT)inst.size(); in.InstanceDescs = instances->GetGPUVirtualAddress(); build(in, tlas); }

    // depth (a floor, posts in front of it, sky above), the cut-out atlas (two tiles: discs and stripes), the target
    const float nearZ = 10, farZ = 350000, sx = 1.0f, sy = sx * W / H, A = farZ / (farZ - nearZ), B = -nearZ * A;
    const UINT depthPitch = (W * 4 + 255) & ~255u, atlasPitch = 1024; std::vector<char> up((size_t)depthPitch * H), at((size_t)atlasPitch * 128);
    for (UINT y = 0; y < H; ++y) for (UINT x = 0; x < W; ++x) { const float ny = 1 - (y + 0.5f) / H * 2; float z = ny < -0.02f ? 300 * sy / -ny : farZ; if ((x / 37) % 5 == 0 && y > H / 4) z = std::min(z, 500.0f + (x / 37) * 90); const float d = z >= farZ ? 1.0f : 0.01f + 0.99f * (A + B / z); memcpy(&up[(size_t)y * depthPitch + x * 4], &d, 4); }
    for (UINT y = 0; y < 128; ++y) for (UINT x = 0; x < 256; ++x) { const float dx = (x & 127) - 63.5f, dy = y - 63.5f; at[(size_t)y * atlasPitch + x * 4 + 3] = (char)((x < 128 ? dx * dx + dy * dy < 50 * 50 : (x / 8) & 1) ? 255 : 0); }
    auto depth = Texture(W, H, DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE), atlas = Texture(256, 128, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE), target = Texture(W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    { auto a = Buffer(up.size(), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, false, up.data()), b = Buffer(at.size(), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, false, at.data()); Begin(); Copy(depth.Get(), a.Get(), W, H, DXGI_FORMAT_R32_FLOAT, depthPitch, true); Copy(atlas.Get(), b.Get(), 256, 128, DXGI_FORMAT_R8G8B8A8_UNORM, atlasPitch, true); Run("upload"); }

    // as in the game: five root parameters (table, scene, 32 constants, two buffers), descriptors 0 depth, 3 atlas, 4 the target
    ComPtr<ID3D12DescriptorHeap> heap, rtvs; { D3D12_DESCRIPTOR_HEAP_DESC h = {}; h.NumDescriptors = 5; h.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; h.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE; Check(dev->CreateDescriptorHeap(&h, IID_PPV_ARGS(&heap)), "heap"); h = {}; h.NumDescriptors = 1; h.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV; Check(dev->CreateDescriptorHeap(&h, IID_PPV_ARGS(&rtvs)), "heap"); }
    const UINT step = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV); auto slot = [&](UINT i) { auto h = heap->GetCPUDescriptorHandleForHeapStart(); h.ptr += (SIZE_T)step * i; return h; };
    for (UINT i = 0; i < 4; ++i) dev->CreateShaderResourceView(i == 3 ? atlas.Get() : depth.Get(), nullptr, slot(i)); dev->CreateUnorderedAccessView(target.Get(), nullptr, nullptr, slot(4)); const auto rtv = rtvs->GetCPUDescriptorHandleForHeapStart(); dev->CreateRenderTargetView(target.Get(), nullptr, rtv);
    ComPtr<ID3D12RootSignature> root[2]; ComPtr<ID3D12PipelineState> pso[2];
    for (int cs = pixel ? 0 : 1; cs < 2; ++cs) {
        D3D12_DESCRIPTOR_RANGE r[3] = {}; r[0].NumDescriptors = r[1].NumDescriptors = r[2].NumDescriptors = 1; r[1].BaseShaderRegister = 2; r[1].OffsetInDescriptorsFromTableStart = 3; r[2].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; r[2].OffsetInDescriptorsFromTableStart = 4;
        D3D12_ROOT_PARAMETER p[5] = {}; p[0].DescriptorTable = { cs ? 3u : 2u, r }; for (int i : { 1, 3, 4 }) { p[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[i].Descriptor.ShaderRegister = i; } p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; p[2].Constants.Num32BitValues = 32;
        if (!cs) for (auto& q : p) q.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL; D3D12_ROOT_SIGNATURE_DESC d = {}; d.NumParameters = 5; d.pParameters = p; ComPtr<ID3DBlob> sig, err; Check(D3D12SerializeRootSignature(&d, D3D_ROOT_SIGNATURE_VERSION_1, &sig, &err), "root signature"); Check(dev->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&root[cs])), "root signature");
        if (cs) { D3D12_COMPUTE_PIPELINE_STATE_DESC c = {}; c.pRootSignature = root[1].Get(); c.CS = { kGodraysCs, sizeof kGodraysCs }; Check(dev->CreateComputePipelineState(&c, IID_PPV_ARGS(&pso[1])), "compute pipeline"); continue; }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC g = {}; g.pRootSignature = root[0].Get(); g.VS = { kRayViewVs, sizeof kRayViewVs }; g.PS = { kGodraysPs, sizeof kGodraysPs }; g.BlendState.RenderTarget[0].RenderTargetWriteMask = 15; g.SampleMask = ~0u; g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; g.NumRenderTargets = 1; g.RTVFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT; g.SampleDesc.Count = 1; Check(dev->CreateGraphicsPipelineState(&g, IID_PPV_ARGS(&pso[0])), "pixel pipeline");
    }
    ComPtr<ID3D12QueryHeap> times; { D3D12_QUERY_HEAP_DESC d = {}; d.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; d.Count = 2; Check(dev->CreateQueryHeap(&d, IID_PPV_ARGS(&times)), "queries"); } UINT64 ticks = 1; queue->GetTimestampFrequency(&ticks);
    const UINT pitch = (W * 8 + 255) & ~255u; auto back = Buffer((UINT64)pitch * H, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST), stamp = Buffer(16, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);

    struct Case { const char* name; UINT steps; bool air; };
    const Case cases[] = { { "as in the game: haze, one pixel in 16, 4 samples", 4 | 0x230000 | 77u << 24, true }, { "haze, cut-out surfaces solid", 4 | 0x2B0000 | 12u << 24, true }, { "haze without sunlight (no ray)", 4 | 0x330000, true },
        { "no haze, one pixel in 16, 8 samples", 8 | 0x230000, false }, { "no haze, one pixel in 4", 8 | 0x10000, false }, { "no haze, not packed", 8, false } };
    auto trace = [&](const Case& c, int cs, std::vector<uint16_t>& out, int runs) {
        const bool packed = c.steps & 0x10000; const UINT sh = packed ? 1 + ((c.steps >> 17) & 3) : 0, w = (W + (1u << sh) - 1) >> sh, h = (H + (1u << sh) - 1) >> sh; const UINT size = W | H << 16; std::vector<double> ms;
        float k[32] = {}; k[0] = 1 / sx; k[7] = 1; k[9] = 1 / sy; k[14] = 1 / B; k[15] = -A / B; memcpy(&k[16], &size, 4); memcpy(&k[17], &c.steps, 4); k[18] = 12000; k[19] = 5e-6f; const float sun[3] = { 0.413f, -0.680f, 0.606f }; memcpy(&k[20], sun, 12); k[23] = 0.01f; k[24] = -4000; k[25] = 9000; k[26] = 900;
        if (c.air) { k[27] = 3000; k[28] = 1234; k[29] = 432; k[30] = 450; k[31] = 2.5e-5f; }
        for (int n = 0; n < runs; ++n) {
            Begin(); const auto rest = D3D12_RESOURCE_STATE_COMMON, state = cs ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_RENDER_TARGET, read = cs ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            const float zero[4] = {}; Barrier(target.Get(), rest, D3D12_RESOURCE_STATE_RENDER_TARGET); list->ClearRenderTargetView(rtv, zero, 0, nullptr); if (cs) Barrier(target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, state);
            Barrier(depth.Get(), rest, read); Barrier(atlas.Get(), rest, read); ID3D12DescriptorHeap* hs[] = { heap.Get() }; list->SetDescriptorHeaps(1, hs); list->SetPipelineState(pso[cs].Get()); list->EndQuery(times.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0); const auto table = heap->GetGPUDescriptorHandleForHeapStart();
            if (cs) { list->SetComputeRootSignature(root[1].Get()); list->SetComputeRootDescriptorTable(0, table); list->SetComputeRootShaderResourceView(1, tlas->GetGPUVirtualAddress()); list->SetComputeRoot32BitConstants(2, 32, k, 0); list->SetComputeRootShaderResourceView(3, infos->GetGPUVirtualAddress()); list->SetComputeRootShaderResourceView(4, uvs->GetGPUVirtualAddress()); list->Dispatch((w + 7) / 8, (h + 7) / 8, 1); }
            else { D3D12_VIEWPORT vp = { 0, 0, (float)W, (float)H, 0, 1 }; D3D12_RECT sc = { 0, 0, (LONG)w, (LONG)h }; list->SetGraphicsRootSignature(root[0].Get()); list->SetGraphicsRootDescriptorTable(0, table); list->SetGraphicsRootShaderResourceView(1, tlas->GetGPUVirtualAddress()); list->SetGraphicsRoot32BitConstants(2, 32, k, 0); list->SetGraphicsRootShaderResourceView(3, infos->GetGPUVirtualAddress()); list->SetGraphicsRootShaderResourceView(4, uvs->GetGPUVirtualAddress());
                list->RSSetViewports(1, &vp); list->RSSetScissorRects(1, &sc); list->OMSetRenderTargets(1, &rtv, FALSE, nullptr); list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST); list->DrawInstanced(3, 1, 0, 0); }
            Barrier(target.Get(), state, rest); list->EndQuery(times.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1); Barrier(depth.Get(), read, rest); Barrier(atlas.Get(), read, rest); if (!n) Copy(target.Get(), back.Get(), W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, pitch, false);
            list->ResolveQueryData(times.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2, stamp.Get(), 0); Run(cs ? "the compute shader" : "the pixel shader"); UINT64* t; Check(stamp->Map(0, nullptr, (void**)&t), "map"); ms.push_back((double)(t[1] - t[0]) * 1000 / ticks); stamp->Unmap(0, nullptr);
        }
        out.resize((size_t)W * H * 4); char* from; Check(back->Map(0, nullptr, (void**)&from), "map"); for (UINT y = 0; y < H; ++y) memcpy(&out[(size_t)y * W * 4], from + (size_t)y * pitch, W * 8); back->Unmap(0, nullptr); std::sort(ms.begin(), ms.end()); return ms[ms.size() / 2]; };
    // half-float steps between two values: 1 is the last bit
    auto compare = [&](const std::vector<uint16_t>& a, const std::vector<uint16_t>& b, long& differ, long& written, float& worst) { differ = written = 0; worst = 0; for (size_t i = 0; i < a.size(); i += 4) { written += a[i + 3] != 0 || b[i + 3] != 0; bool d = false; for (int c = 0; c < 4; ++c) if (abs((int)a[i + c] - (int)b[i + c]) > 1) { d = true; const float x = Half(a[i + c]), y = Half(b[i + c]); worst = std::max(worst, c == 3 ? fabsf(x / std::max(y, 1.0f) - 1) : fabsf(x - y)); } differ += d; } };
    FILE* file = nullptr; if (save) fopen_s(&file, save, "wb"); else if (with) fopen_s(&file, with, "rb"); if ((save || with) && !file) { printf("cannot open the file\n"); return 2; }
    for (const Case& c : cases) {
        std::vector<uint16_t> a, b; char line[400]; const double csMs = trace(c, 1, b, 60); long differ, written; float worst; double lit = 0; long n = 0; bool sane = true; for (size_t i = 0; i < b.size(); i += 4) if (b[i + 3]) { ++n; lit += Half(b[i]); for (int k = 0; k < 4; ++k) sane &= std::isfinite(Half(b[i + k])); }
        sprintf_s(line, "%s: compute %.3f ms, %ld pixels traced, lit share %.3f, all numbers finite", c.name, csMs, n, lit / std::max(n, 1L)); Expect(sane && n > 1000, line);
        if (pixel) { const double psMs = trace(c, 0, a, 60); compare(a, b, differ, written, worst); sprintf_s(line, "    the same as the pixel shader (%.3f ms): %ld of %ld pixels differ, by up to %.4f", psMs, differ, written, worst); Expect(differ <= written / 2000, line); }
        if (save) fwrite(b.data(), 2, b.size(), file); if (with) { a.resize(b.size()); if (fread(a.data(), 2, a.size(), file) != a.size()) { printf("the file is too short\n"); return 2; } compare(a, b, differ, written, worst); sprintf_s(line, "    the same as the other card: %ld of %ld pixels differ, by up to %.4f", differ, written, worst); Expect(differ <= written / 100, line); }
    }
    if (file) fclose(file); printf("%d failures\n", failures); return failures ? 1 : 0;
}

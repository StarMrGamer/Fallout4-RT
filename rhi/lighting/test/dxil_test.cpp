// Runs the shader model 6 (DXIL, dxc) builds of the GGX light shaders on Direct3D 12 and compares them with the
// shader model 5 (fxc) builds on Direct3D 11, same inputs, NVIDIA adapter; no game.
//
//   dxil_test.exe <rhi\lighting> <folder with the game's shader bytecode> <output folder> <folder with <name>.cso and <name>.dxil> <full-screen vertex shader, dxc>
//
// For every pixel-shader build without shadow maps, and its DF_RT_INPUTS build (t9 bound):
//   reference        Direct3D 11, fxc bytecode
//   control          Direct3D 12, the same fxc bytecode (shows what the other API alone changes)
//   the thing tested Direct3D 12, dxc bytecode
#define NOMINMAX
#include "harness.h"
#include <d3d12.h>
#include <dxgi1_4.h>

struct Dx12
{
    ComPtr<ID3D12Device> device; ComPtr<ID3D12CommandQueue> queue; ComPtr<ID3D12CommandAllocator> allocator; ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence; HANDLE event = nullptr; UINT64 value = 0; ComPtr<ID3D12RootSignature> root; ComPtr<ID3DBlob> vs;
};
static Dx12 g12;

static bool Create12()
{
    ComPtr<IDXGIFactory1> factory; if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    ComPtr<IDXGIAdapter1> pick;
    for (UINT i = 0;; ++i)
    {
        ComPtr<IDXGIAdapter1> a; if (factory->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d);
        if (wcsstr(d.Description, L"NVIDIA")) { pick = a; Say("Direct3D 12 adapter %u: %ls", i, d.Description); break; }
    }
    if (!pick || FAILED(D3D12CreateDevice(pick.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&g12.device)))) return false;
    D3D12_COMMAND_QUEUE_DESC q = {}; q.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(g12.device->CreateCommandQueue(&q, IID_PPV_ARGS(&g12.queue)))) return false;
    if (FAILED(g12.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g12.allocator)))) return false;
    if (FAILED(g12.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g12.allocator.Get(), nullptr, IID_PPV_ARGS(&g12.list)))) return false;
    g12.list->Close();
    if (FAILED(g12.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&g12.fence)))) return false;
    g12.event = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    // root signature: table t0..t9, b2, b12, static samplers s0..s7 as RunPs sets them (point, s7 linear)
    D3D12_DESCRIPTOR_RANGE range = { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 10, 0, 0, 0 };
    D3D12_ROOT_PARAMETER p[3] = {};
    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[0].DescriptorTable = { 1, &range }; p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[1].Descriptor = { 2, 0 }; p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[2].Descriptor = { 12, 0 }; p[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC s[8] = {};
    for (UINT i = 0; i < 8; ++i)
    {
        s[i].Filter = i == 7 ? D3D12_FILTER_MIN_MAG_MIP_LINEAR : D3D12_FILTER_MIN_MAG_MIP_POINT;
        s[i].AddressU = s[i].AddressV = s[i].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; s[i].MaxLOD = D3D12_FLOAT32_MAX;
        s[i].ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER; s[i].ShaderRegister = i; s[i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    D3D12_ROOT_SIGNATURE_DESC rd = { 3, p, 8, s, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    ComPtr<ID3DBlob> blob, errors;
    if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors))) return false;
    if (FAILED(g12.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&g12.root)))) return false;
    static const char vs[] = "float4 main(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.5, 1.0); }";
    return SUCCEEDED(D3DCompile(vs, sizeof vs - 1, "vs", nullptr, nullptr, "main", "vs_5_0", 0, 0, &g12.vs, &errors));
}

static void Wait12()
{
    g12.queue->Signal(g12.fence.Get(), ++g12.value);
    g12.fence->SetEventOnCompletion(g12.value, g12.event); WaitForSingleObject(g12.event, INFINITE);
}
static D3D12_RESOURCE_BARRIER Transition(ID3D12Resource* r, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER b = {}; b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition = { r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to }; return b;
}
static ComPtr<ID3D12Resource> Buffer12(UINT64 bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state)
{
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = heap;
    D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = bytes; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1; d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> r; g12.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr, IID_PPV_ARGS(&r)); return r;
}
static ComPtr<ID3D12Resource> Texture12(UINT w, UINT h, bool target)
{
    D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; d.SampleDesc.Count = 1;
    d.Flags = target ? D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET : D3D12_RESOURCE_FLAG_NONE;
    ComPtr<ID3D12Resource> r; g12.device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, target ? D3D12_RESOURCE_STATE_RENDER_TARGET : D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&r)); return r;
}

struct Input { UINT w, h; const float* rgba; };

// One full-screen draw of `ps` into two float targets; inputs[i] goes to t(slot[i]).
static bool Run12(const Bytes& vs, const Bytes& ps, UINT w, UINT h, const std::vector<Input>& inputs, const std::vector<int>& slots, const float* cb2, UINT cb2Bytes, const float* cb12, UINT cb12Bytes, Picture& out, std::string& why)
{
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pd = {};
    pd.pRootSignature = g12.root.Get(); pd.VS = { vs.data(), vs.size() }; pd.PS = { ps.data(), ps.size() };
    pd.BlendState.RenderTarget[0].RenderTargetWriteMask = pd.BlendState.RenderTarget[1].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pd.SampleMask = ~0u; pd.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID; pd.RasterizerState.CullMode = D3D12_CULL_MODE_NONE; pd.RasterizerState.DepthClipEnable = TRUE;
    pd.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; pd.NumRenderTargets = 2; pd.RTVFormats[0] = pd.RTVFormats[1] = DXGI_FORMAT_R32G32B32A32_FLOAT; pd.SampleDesc.Count = 1;
    ComPtr<ID3D12PipelineState> pso; HRESULT hr = g12.device->CreateGraphicsPipelineState(&pd, IID_PPV_ARGS(&pso));
    if (FAILED(hr)) { char t[64]; snprintf(t, sizeof t, "pipeline state refused (0x%08x)", (unsigned)hr); why = t; return false; }

    D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 10, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0 };
    ComPtr<ID3D12DescriptorHeap> srvHeap; g12.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srvHeap));
    D3D12_DESCRIPTOR_HEAP_DESC rh = { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 2, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
    ComPtr<ID3D12DescriptorHeap> rtvHeap; g12.device->CreateDescriptorHeap(&rh, IID_PPV_ARGS(&rtvHeap));
    UINT srvStep = g12.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV), rtvStep = g12.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    D3D12_SHADER_RESOURCE_VIEW_DESC nullView = {}; nullView.Format = DXGI_FORMAT_R32G32B32A32_FLOAT; nullView.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    nullView.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; nullView.Texture2D.MipLevels = 1;
    for (UINT i = 0; i < 10; ++i) { D3D12_CPU_DESCRIPTOR_HANDLE at = srvHeap->GetCPUDescriptorHandleForHeapStart(); at.ptr += (SIZE_T)i * srvStep; g12.device->CreateShaderResourceView(nullptr, &nullView, at); }

    g12.allocator->Reset(); g12.list->Reset(g12.allocator.Get(), pso.Get());
    std::vector<ComPtr<ID3D12Resource>> keep;
    for (size_t i = 0; i < inputs.size(); ++i)
    {
        const Input& in = inputs[i];
        ComPtr<ID3D12Resource> tex = Texture12(in.w, in.h, false); keep.push_back(tex);
        D3D12_RESOURCE_DESC td = tex->GetDesc(); D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp; UINT64 total = 0;
        g12.device->GetCopyableFootprints(&td, 0, 1, 0, &fp, nullptr, nullptr, &total);
        ComPtr<ID3D12Resource> up = Buffer12(total, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ); keep.push_back(up);
        uint8_t* m = nullptr; up->Map(0, nullptr, (void**)&m);
        for (UINT y = 0; y < in.h; ++y) memcpy(m + fp.Offset + (size_t)y * fp.Footprint.RowPitch, in.rgba + (size_t)y * in.w * 4, (size_t)in.w * 16);
        up->Unmap(0, nullptr);
        D3D12_TEXTURE_COPY_LOCATION dst = {}; dst.pResource = tex.Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION src = {}; src.pResource = up.Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; src.PlacedFootprint = fp;
        g12.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        D3D12_RESOURCE_BARRIER b = Transition(tex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE); g12.list->ResourceBarrier(1, &b);
        D3D12_CPU_DESCRIPTOR_HANDLE at = srvHeap->GetCPUDescriptorHandleForHeapStart(); at.ptr += (SIZE_T)slots[i] * srvStep;
        g12.device->CreateShaderResourceView(tex.Get(), nullptr, at);
    }
    UINT a2 = (cb2Bytes + 255) & ~255u, a12 = (cb12Bytes + 255) & ~255u;
    ComPtr<ID3D12Resource> cb = Buffer12(a2 + a12, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    { uint8_t* m = nullptr; cb->Map(0, nullptr, (void**)&m); memset(m, 0, a2 + a12); memcpy(m, cb2, cb2Bytes); memcpy(m + a2, cb12, cb12Bytes); cb->Unmap(0, nullptr); }
    ComPtr<ID3D12Resource> target[2] = { Texture12(w, h, true), Texture12(w, h, true) };
    D3D12_CPU_DESCRIPTOR_HANDLE rtv[2]; const float clear[4] = { -1, -1, -1, -1 };
    for (int i = 0; i < 2; ++i) { rtv[i] = rtvHeap->GetCPUDescriptorHandleForHeapStart(); rtv[i].ptr += (SIZE_T)i * rtvStep; g12.device->CreateRenderTargetView(target[i].Get(), nullptr, rtv[i]); g12.list->ClearRenderTargetView(rtv[i], clear, 0, nullptr); }
    g12.list->SetGraphicsRootSignature(g12.root.Get());
    ID3D12DescriptorHeap* heaps[1] = { srvHeap.Get() }; g12.list->SetDescriptorHeaps(1, heaps);
    g12.list->SetGraphicsRootDescriptorTable(0, srvHeap->GetGPUDescriptorHandleForHeapStart());
    g12.list->SetGraphicsRootConstantBufferView(1, cb->GetGPUVirtualAddress()); g12.list->SetGraphicsRootConstantBufferView(2, cb->GetGPUVirtualAddress() + a2);
    g12.list->OMSetRenderTargets(2, rtv, FALSE, nullptr);
    D3D12_VIEWPORT vp = { 0, 0, (float)w, (float)h, 0, 1 }; D3D12_RECT sc = { 0, 0, (LONG)w, (LONG)h }; g12.list->RSSetViewports(1, &vp); g12.list->RSSetScissorRects(1, &sc);
    g12.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST); g12.list->DrawInstanced(3, 1, 0, 0);
    ComPtr<ID3D12Resource> back[2]; D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp[2];
    for (int i = 0; i < 2; ++i)
    {
        D3D12_RESOURCE_DESC td = target[i]->GetDesc(); UINT64 total = 0; g12.device->GetCopyableFootprints(&td, 0, 1, 0, &fp[i], nullptr, nullptr, &total);
        back[i] = Buffer12(total, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_RESOURCE_BARRIER b = Transition(target[i].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE); g12.list->ResourceBarrier(1, &b);
        D3D12_TEXTURE_COPY_LOCATION src = {}; src.pResource = target[i].Get(); src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION dst = {}; dst.pResource = back[i].Get(); dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint = fp[i];
        g12.list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    g12.list->Close(); ID3D12CommandList* lists[1] = { g12.list.Get() }; g12.queue->ExecuteCommandLists(1, lists); Wait12();
    hr = g12.device->GetDeviceRemovedReason(); if (FAILED(hr)) { why = "device removed"; return false; }
    for (int i = 0; i < 2; ++i)
    {
        std::vector<float>& v = i ? out.specular : out.diffuse; v.resize((size_t)w * h * 4);
        uint8_t* m = nullptr; back[i]->Map(0, nullptr, (void**)&m);
        for (UINT y = 0; y < h; ++y) memcpy(&v[(size_t)y * w * 4], m + fp[i].Offset + (size_t)y * fp[i].Footprint.RowPitch, (size_t)w * 16);
        back[i]->Unmap(0, nullptr);
    }
    return true;
}

int main(int argc, char** argv)
{
    if (argc < 5) { printf("usage: dxil_test <rhi\\lighting> <bytecode folder> <output folder> <compiled shader folder>\n"); return 2; }
    char full[MAX_PATH];
    GetFullPathNameA(argv[1], MAX_PATH, full, nullptr); g_lighting = full;
    GetFullPathNameA(argv[2], MAX_PATH, full, nullptr); g_shaders = full;
    GetFullPathNameA(argv[3], MAX_PATH, full, nullptr); g_out = full;
    GetFullPathNameA(argv[4], MAX_PATH, full, nullptr); std::string cso = full;
    CreateDirectoryA(g_out.c_str(), nullptr);
    g_report = fopen((g_out + "\\dxil_report.txt").c_str(), "w");
    if (!CreateDevice()) { Say("no Direct3D 11 device"); return 1; }
    if (!Create12()) { Say("no Direct3D 12 device on the NVIDIA adapter"); return 1; }
    ComPtr<ID3DBlob> code, errors;
    static const char vs[] = "float4 main(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.5, 1.0); }";
    D3DCompile(vs, sizeof vs - 1, "vs", nullptr, nullptr, "main", "vs_5_0", 0, 0, &code, &errors);
    g_device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_vs);
    D3D11_SAMPLER_DESC sd = {}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
    g_device->CreateSamplerState(&sd, &g_point); sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; g_device->CreateSamplerState(&sd, &g_linear);
    if (!LoadVariants()) return 1;
    // the vertex shader of each pipeline comes from the same compiler as its pixel shader
    Bytes vs5((const uint8_t*)g12.vs->GetBufferPointer(), (const uint8_t*)g12.vs->GetBufferPointer() + g12.vs->GetBufferSize()), vs6;
    if (argc < 6 || !ReadFile(argv[5], vs6)) { Say("no shader model 6 vertex shader given"); return 1; }

    Say("== shader model 6 builds on Direct3D 12 against shader model 5 builds on Direct3D 11 (GGX builds, 96 x 64 random G-buffer) ==");
    int runs = 0, ok = 0, controlOk = 0; double worst = 0, worstControl = 0; size_t values = 0, over = 0, overControl = 0;
    for (const Variant& v : g_variants)
    {
        if (v.stage != "ps" || v.defines.find("DF_SHADOW") != std::string::npos) continue;
        for (int rt = 0; rt < 2; ++rt)
        {
            std::string name = v.name + (rt ? "_rt" : "");
            Bytes dxbc, dxil;
            if (!ReadFile(cso + "\\" + name + ".cso", dxbc) || !ReadFile(cso + "\\" + name + ".dxil", dxil)) { Check(false, "%s: compiled files missing in %s", name.c_str(), cso.c_str()); continue; }
            Scene s; RandomScene(s, 96, 64, 777u + (uint32_t)runs, 1.0f); LightRows(s, v.defines.find("DF_SUN") != std::string::npos);
            std::mt19937 rng(91u + runs); std::uniform_real_distribution<float> u(0.0f, 1.0f);
            std::vector<float> traced((size_t)s.w * s.h * 4); for (float& c : traced) c = u(rng);
            Tex tTraced = MakeTex(s.w, s.h, traced.data(), false);
            std::vector<float> projected = ReadBack(s.tProjected);
            Picture p11; RunPs(dxbc, s, p11, rt ? tTraced.srv.Get() : nullptr);
            std::vector<Input> inputs = { { s.w, s.h, s.albedo.data() }, { s.w, s.h, s.normal.data() }, { s.w, s.h, s.material.data() }, { s.w, s.h, s.depth.data() }, { s.tProjected.w, s.tProjected.h, projected.data() } };
            std::vector<int> slots = { 0, 1, 2, 3, 7 };
            if (rt) { inputs.push_back({ s.w, s.h, traced.data() }); slots.push_back(9); }
            ++runs; std::string why; Picture control, p12;
            bool c = Run12(vs5, dxbc, s.w, s.h, inputs, slots, s.cb2, sizeof s.cb2, s.cb12, sizeof s.cb12, control, why);
            if (!c) Say("    %s: fxc bytecode on Direct3D 12: %s", name.c_str(), why.c_str());
            bool t = Run12(vs6, dxil, s.w, s.h, inputs, slots, s.cb2, sizeof s.cb2, s.cb12, sizeof s.cb12, p12, why);
            if (!t) { Say("    %s: dxc bytecode on Direct3D 12: %s", name.c_str(), why.c_str()); continue; }
            Difference d; Compare(p11.diffuse, p12.diffuse, d); Compare(p11.specular, p12.specular, d);
            values += d.count; over += d.over1; worst = std::max(worst, d.worst);
            if (d.over1 == 0 && d.nanMismatch == 0) ++ok; else Say("    %s: %zu of %zu values differ by more than 1 %% (worst %.3g: %g vs %g)", name.c_str(), d.over1, d.count, d.worst, d.worstA, d.worstB);
            if (c) { Difference dc; Compare(p11.diffuse, control.diffuse, dc); Compare(p11.specular, control.specular, dc); overControl += dc.over1; worstControl = std::max(worstControl, dc.worst); if (dc.over1 == 0 && dc.nanMismatch == 0) ++controlOk; }
        }
    }
    Check(runs > 0 && controlOk == runs, "control, the fxc builds on Direct3D 12 against Direct3D 11: %d of %d builds without a value over 1 %% (worst relative difference %.2e)", controlOk, runs, worstControl);
    Check(runs > 0 && ok == runs, "the dxc (DXIL) builds on Direct3D 12 against the fxc builds on Direct3D 11: %d of %d builds, %zu of %zu values over 1 %%, worst relative difference %.2e", ok, runs, over, values, worst);
    HRESULT removed = g12.device->GetDeviceRemovedReason();
    Check(removed == S_OK && g_device->GetDeviceRemovedReason() == S_OK, "both devices still present at the end");
    Say("\n%s: %d failure(s)", g_failures ? "FAILED" : "ALL PASSED", g_failures);
    if (g_report) fclose(g_report);
    return g_failures ? 1 : 0;
}

// See rt_rayregen.h.
#include "rt_rayregen.h"
#include "rt_nrd.h"      // the camera's split into view and projection
#include <cstdio>
#include <cstring>
#ifdef F4RHI_RAYREGEN
#include "api/include/ffx_api.h"
#include "api/include/dx12/ffx_api_dx12.h"
#include "denoisers/include/ffx_denoiser.h"
#include "rt_rayregen_geometry_cs.h"
#include "rt_rayregen_signal_cs.h"
using Microsoft::WRL::ComPtr;
#endif

namespace rtp {

#ifndef F4RHI_RAYREGEN
struct RayRegen::Impl {};
RayRegen::RayRegen() : p_(nullptr) {}
RayRegen::~RayRegen() {}
bool RayRegen::Init(ID3D12Device5*, void (*)(const char*)) { return false; }
bool RayRegen::Ready() const { return false; }
const char* RayRegen::Error() const { return "this build has no Ray Regeneration (no FidelityFX SDK with its denoiser at build time)"; }
bool RayRegen::Fits(UINT, UINT) const { return true; }
bool RayRegen::Denoise(ID3D12GraphicsCommandList4*, Reflections&, const ReflectFrame&, const ReflectSignal&, bool) { return false; }
#else
namespace {
enum { T_DEPTH, T_MOTION, T_NORMAL, T_SIGNAL, T_ALBEDO, T_OUT, T_COUNT };
const DXGI_FORMAT kFormats[T_COUNT] = { DXGI_FORMAT_R32_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT };
const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
const float kMetres = 0.01428f;   // a scene unit
void (*g_log)(const char*);
void Message(uint32_t type, const wchar_t* text)
{
    static int said = 0; if (!g_log || said++ >= 10) return;
    char t[500]; snprintf(t, sizeof t, "Ray Regeneration says (%s): %ls", type == FFX_API_MESSAGE_TYPE_ERROR ? "error" : "warning", text ? text : L""); g_log(t);
}
void Barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* const* r, UINT n, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER b[T_COUNT] = {};
    for (UINT i = 0; i < n; ++i) { b[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b[i].Transition = { r[i], D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to }; }
    list->ResourceBarrier(n, b);
}
}
struct RayRegen::Impl {
    ComPtr<ID3D12Device5> device; ComPtr<ID3D12RootSignature> root; ComPtr<ID3D12PipelineState> geometry, signal; ComPtr<ID3D12Resource> t[T_COUNT];
    PfnFfxCreateContext create = nullptr; PfnFfxDestroyContext destroy = nullptr; PfnFfxConfigure configure = nullptr; PfnFfxQuery query = nullptr; PfnFfxDispatch dispatch = nullptr;
    ffxContext context = nullptr; UINT w = 0, h = 0, frame = 0; bool ready = false, fresh = true; char error[200] = "not started";
    bool Fail(const char* what, unsigned code) { snprintf(error, sizeof error, "%s (0x%x)", what, code); ready = false; return false; }
    void Drop() { if (context) destroy(&context, nullptr); context = nullptr; for (auto& x : t) x.Reset(); w = h = 0; }
    bool Size(UINT width, UINT height, float stability)
    {
        Drop();
        ffxCreateBackendDX12Desc backend = {}; backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12; backend.device = device.Get();
        ffxCreateContextDescDenoiser d = {}; d.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_DENOISER; d.header.pNext = &backend.header; d.version = FFX_DENOISER_VERSION;
        d.maxRenderSize = { width, height }; d.signalFlags = FFX_DENOISER_SIGNAL_INDIRECT_SPECULAR;
        const ffxReturnCode_t r = create(&context, &d.header, nullptr);
        if (r != FFX_API_RETURN_OK || !context) { context = nullptr; return Fail("AMD's denoiser did not start", r); }
        ffxConfigureDescDenoiserKeyValue key = {}; key.header.type = FFX_API_CONFIGURE_DESC_TYPE_DENOISER_KEYVALUE; key.key = FFX_API_CONFIGURE_DENOISER_KEY_STABILITY_BIAS; key.count = 1; key.data = &stability;
        configure(&context, &key.header);   // (refused: AMD's default stays, softer but usable)
        for (int i = 0; i < T_COUNT; ++i) {
            D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT; D3D12_RESOURCE_DESC rd = {}; rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; rd.Width = width; rd.Height = height;
            rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.Format = kFormats[i]; rd.SampleDesc.Count = 1; rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            const HRESULT hr = device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, kWrite, nullptr, IID_PPV_ARGS(&t[i])); if (FAILED(hr)) { Drop(); return Fail("no textures", (unsigned)hr); }
        }
        w = width; h = height; fresh = true; return true;
    }
};
RayRegen::RayRegen() : p_(new Impl) {}
RayRegen::~RayRegen() { delete p_; }   // (the context is left to the process's end: AMD's library may already be unloaded here)
bool RayRegen::Ready() const { return p_->ready; }
const char* RayRegen::Error() const { return p_->error; }
bool RayRegen::Fits(UINT width, UINT height) const { return !p_->context || (p_->w == width && p_->h == height); }

bool RayRegen::Init(ID3D12Device5* device, void (*log)(const char*))
{
    Impl& i = *p_; i.device = device; g_log = log;
    char path[MAX_PATH]; const DWORD n = GetModuleFileNameA(nullptr, path, sizeof path); char* slash = n && n < sizeof path ? strrchr(path, '\\') : nullptr;
    const char kDll[] = "amd_fidelityfx_loader_dx12.dll"; if (!slash || (size_t)(slash + 1 - path) + sizeof kDll > sizeof path) return i.Fail("no path", 0);
    memcpy(slash + 1, kDll, sizeof kDll);   // from beside the executable and nowhere else, as f4up.cpp
    const HMODULE m = LoadLibraryExA(path, nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS); if (!m) return i.Fail("amd_fidelityfx_loader_dx12.dll is not beside the executable", GetLastError());
    i.create = (PfnFfxCreateContext)GetProcAddress(m, "ffxCreateContext"); i.destroy = (PfnFfxDestroyContext)GetProcAddress(m, "ffxDestroyContext"); i.configure = (PfnFfxConfigure)GetProcAddress(m, "ffxConfigure");
    i.query = (PfnFfxQuery)GetProcAddress(m, "ffxQuery"); i.dispatch = (PfnFfxDispatch)GetProcAddress(m, "ffxDispatch");
    if (!i.create || !i.destroy || !i.configure || !i.query || !i.dispatch) return i.Fail("AMD's loader lacks the functions this was written for", 0);
    uint64_t count = 0; ffxQueryDescGetVersions q = {}; q.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS; q.createDescType = FFX_API_EFFECT_ID_DENOISER; q.device = device; q.outputCount = &count;
    const ffxReturnCode_t r = i.query(nullptr, &q.header); if (r != FFX_API_RETURN_OK || !count) return i.Fail("AMD's loader offers no Ray Regeneration for this card; is amd_fidelityfx_denoiser_dx12.dll beside it?", r);
    ffxConfigureDescGlobalDebug say = {}; say.header.type = FFX_API_CONFIGURE_DESC_TYPE_GLOBALDEBUG; say.effectId = FFX_API_EFFECT_ID_DENOISER; say.fpMessage = Message; say.debugLevel = FFX_API_CONFIGURE_GLOBALDEBUG_LEVEL_WARNINGS; i.configure(nullptr, &say.header);
    i.ready = true; i.error[0] = 0; return true;
}

bool RayRegen::Denoise(ID3D12GraphicsCommandList4* list, Reflections& pass, const ReflectFrame& frame, const ReflectSignal& s, bool reset)
{
    Impl& i = *p_; if (!i.ready) return false;
    if (i.root.Get() != pass.RootSignature()) {
        i.root = pass.RootSignature(); D3D12_COMPUTE_PIPELINE_STATE_DESC d = {}; d.pRootSignature = i.root.Get(); HRESULT hr;
        d.CS = { kRtRayregenGeometryCs, sizeof kRtRayregenGeometryCs }; if (FAILED(hr = i.device->CreateComputePipelineState(&d, IID_PPV_ARGS(&i.geometry)))) return i.Fail("no pipeline", (unsigned)hr);
        d.CS = { kRtRayregenSignalCs, sizeof kRtRayregenSignalCs }; if (FAILED(hr = i.device->CreateComputePipelineState(&d, IID_PPV_ARGS(&i.signal)))) return i.Fail("no pipeline", (unsigned)hr);
    }
    if ((i.w != s.width || i.h != s.height) && !i.Size(s.width, s.height, stability)) return false;
    const Constants& c = frame.scene.c; const UINT rw = (UINT)c.size[0], rh = (UINT)c.size[1];
    rtnrd::Camera cam; rtnrd::Denoiser::Unjitter(c.clipToWorld, c.jitter, rw, rh, cam.clipToWorld); memcpy(cam.worldToPrevClip, c.worldToPrevClip, sizeof cam.worldToPrevClip);
    rtnrd::Denoiser::Views views; if (!rtnrd::Denoiser::Decompose(cam, views)) return false;   // (no perspective this frame)

    UINT unit; memcpy(&unit, &kMetres, sizeof unit);
    { ID3D12Resource* srv[6] = { s.geo }; ID3D12Resource* uav[3] = { i.t[T_DEPTH].Get(), i.t[T_MOTION].Get(), i.t[T_NORMAL].Get() }; pass.Custom(list, frame, i.geometry.Get(), "reflect rayregen inputs", s.width, s.height, srv, uav, 0, unit, true); }
    { ID3D12Resource* srv[6] = { s.geo, nullptr, s.raw }; ID3D12Resource* uav[3] = { i.t[T_SIGNAL].Get(), i.t[T_ALBEDO].Get(), nullptr }; pass.Custom(list, frame, i.signal.Get(), "reflect rayregen inputs", s.width, s.height, srv, uav, 0, unit, true); }
    ID3D12Resource* in[T_OUT]; for (int k = 0; k < T_OUT; ++k) in[k] = i.t[k].Get();
    Barrier(list, in, T_OUT, kWrite, kRead);

    ffxDispatchDescDenoiserIndirectSpecular sp = {}; sp.header.type = FFX_API_DISPATCH_DESC_TYPE_DENOISER_INDIRECT_SPECULAR;
    auto input = [&](int k) { return ffxApiGetResourceDX12(i.t[k].Get(), FFX_API_RESOURCE_STATE_COMPUTE_READ, FFX_API_RESOURCE_USAGE_READ_ONLY); };
    sp.signal.input = input(T_SIGNAL); sp.signal.output = ffxApiGetResourceDX12(i.t[T_OUT].Get(), FFX_API_RESOURCE_STATE_UNORDERED_ACCESS, FFX_API_RESOURCE_USAGE_UAV);
    ffxDispatchDescDenoiser d = {}; d.header.type = FFX_API_DISPATCH_DESC_TYPE_DENOISER; d.header.pNext = &sp.header; d.commandList = list;
    d.linearDepth = input(T_DEPTH); d.motionVectors = input(T_MOTION); d.normals = input(T_NORMAL); d.specularAlbedo = input(T_ALBEDO);
    d.motionVectorScale = { 1, 1, 1 };
    // a traced pixel is the corner pixel of its block, so on the traced grid everything lies (ratio - 1) / 2 of the game's pixels further on
    const float k = 1.0f / s.ratio, corner = 0.5f * (s.ratio - 1); d.jitterOffsets = { (c.jitter[0] + corner) * k, (c.jitter[1] + corner) * k };
    d.cameraPositionDelta = { (c.prevCameraPos[0] - c.cameraPos[0]) * kMetres, (c.prevCameraPos[1] - c.cameraPos[1]) * kMetres, (c.prevCameraPos[2] - c.cameraPos[2]) * kMetres };
    // AMD's matrices multiply row vectors: ours, transposed; lengths in metres
    float view[16], proj[16]; for (int r = 0; r < 4; ++r) for (int q = 0; q < 4; ++q) { view[q * 4 + r] = (float)(views.worldToView[r * 4 + q] * (q == 3 && r < 3 ? kMetres : 1)); proj[q * 4 + r] = (float)(views.viewToClip[r * 4 + q] * (q == 3 && r == 2 ? kMetres : 1)); }
    static_assert(sizeof d.view == sizeof view, "a matrix is sixteen floats"); memcpy(&d.view, view, sizeof view); memcpy(&d.projection, proj, sizeof proj);
    d.linearDepthBounds.min = 0.01f; d.linearDepthBounds.max = 1e5f; d.renderSize = { s.width, s.height }; d.frameIndex = ++i.frame; if (reset || i.fresh) d.flags |= FFX_DENOISER_DISPATCH_RESET;
    const ffxReturnCode_t r = i.dispatch(&i.context, &d.header);
    Barrier(list, in, T_OUT, kRead, kWrite);
    if (r != FFX_API_RETURN_OK) return i.Fail("AMD's denoiser refused a frame", r);
    i.fresh = false;

    ID3D12Resource* out = i.t[T_OUT].Get(); Barrier(list, &out, 1, kWrite, D3D12_RESOURCE_STATE_COPY_SOURCE); Barrier(list, &s.dest, 1, kWrite, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION to = {}, from = {}; to.pResource = s.dest; from.pResource = out; to.Type = from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
    Barrier(list, &out, 1, D3D12_RESOURCE_STATE_COPY_SOURCE, kWrite); Barrier(list, &s.dest, 1, D3D12_RESOURCE_STATE_COPY_DEST, kWrite);
    if (pass.mark) pass.mark(list, "reflect rayregen");
    return true;
}
#endif

}

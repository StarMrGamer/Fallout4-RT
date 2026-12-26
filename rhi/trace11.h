// trace11.h - logging proxies around ID3D11Device / ID3D11DeviceContext.
//
// Purpose: hand the game proxies instead of the real Direct3D 11 device and contexts so that one
// play session yields ground-truth statistics of the API surface actually used (the specification
// for a Direct3D 12 reimplementation of these interfaces).
//
// Usage (include in exactly one translation unit of the DLL):
//     trace11::Wrap(&device, &immediateContext);   // after D3D11CreateDevice*
//     trace11::Frame();                            // once per Present
//     trace11::Report(MyLogLine);                  // any time, repeatedly; one call per text line
//     trace11::Real(device)                        // unwrap (returns the argument if not a proxy)
//
// Notes:
//  * Only the device and the device contexts are wrapped. Child objects (buffers, textures, views,
//    states, shaders, command lists, queries) are the real objects, so their own methods are not
//    counted and ID3D11DeviceChild::GetDevice on them returns the REAL device, not the proxy.
//  * Interfaces the proxies do not implement (IDXGIDevice, ID3D11Multithread, ID3D11InfoQueue,
//    ID3DUserDefinedAnnotation, ...) are forwarded to the real object by QueryInterface; a
//    QueryInterface back from such an interface also lands on the real object.
//  * Real() returns a borrowed pointer (no AddRef); it is valid while the proxy is alive.
//  * Report() lines carry no trailing newline.

#pragma once
#ifndef TRACE11_H_INCLUDED
#define TRACE11_H_INCLUDED

#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <d3d11sdklayers.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace trace11 {

// ---------------------------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------------------------
inline void Wrap(ID3D11Device** device, ID3D11DeviceContext** immediate);
inline void Report(void (*log)(const char* line));
inline void Frame();
inline ID3D11Device* Real(ID3D11Device* device);
inline ID3D11DeviceContext* Real(ID3D11DeviceContext* context);

namespace detail {

// ---------------------------------------------------------------------------------------------
// Method lists (X-macros): one counter and one name per interface method.
// ---------------------------------------------------------------------------------------------
#define TRACE11_DEV_METHODS(X) \
    X(QueryInterface) X(AddRef) X(Release) \
    X(CreateBuffer) X(CreateTexture1D) X(CreateTexture2D) X(CreateTexture3D) \
    X(CreateShaderResourceView) X(CreateUnorderedAccessView) X(CreateRenderTargetView) \
    X(CreateDepthStencilView) X(CreateInputLayout) X(CreateVertexShader) X(CreateGeometryShader) \
    X(CreateGeometryShaderWithStreamOutput) X(CreatePixelShader) X(CreateHullShader) \
    X(CreateDomainShader) X(CreateComputeShader) X(CreateClassLinkage) X(CreateBlendState) \
    X(CreateDepthStencilState) X(CreateRasterizerState) X(CreateSamplerState) X(CreateQuery) \
    X(CreatePredicate) X(CreateCounter) X(CreateDeferredContext) X(OpenSharedResource) \
    X(CheckFormatSupport) X(CheckMultisampleQualityLevels) X(CheckCounterInfo) X(CheckCounter) \
    X(CheckFeatureSupport) X(GetPrivateData) X(SetPrivateData) X(SetPrivateDataInterface) \
    X(GetFeatureLevel) X(GetCreationFlags) X(GetDeviceRemovedReason) X(GetImmediateContext) \
    X(SetExceptionMode) X(GetExceptionMode) \
    /* ID3D11Device1 */ \
    X(GetImmediateContext1) X(CreateDeferredContext1) X(CreateBlendState1) \
    X(CreateRasterizerState1) X(CreateDeviceContextState) X(OpenSharedResource1) \
    X(OpenSharedResourceByName) \
    /* ID3D11Device2 */ \
    X(GetImmediateContext2) X(CreateDeferredContext2) X(GetResourceTiling) \
    X(CheckMultisampleQualityLevels1) \
    /* ID3D11Device3 */ \
    X(CreateTexture2D1) X(CreateTexture3D1) X(CreateRasterizerState2) \
    X(CreateShaderResourceView1) X(CreateUnorderedAccessView1) X(CreateRenderTargetView1) \
    X(CreateQuery1) X(GetImmediateContext3) X(CreateDeferredContext3) X(WriteToSubresource) \
    X(ReadFromSubresource) \
    /* ID3D11Device4 / 5 */ \
    X(RegisterDeviceRemovedEvent) X(UnregisterDeviceRemoved) X(OpenSharedFence) X(CreateFence)

#define TRACE11_CTX_STAGE_METHODS(X, P) \
    X(P##SetShaderResources) X(P##SetSamplers) X(P##SetConstantBuffers) X(P##SetConstantBuffers1) \
    X(P##SetShader) X(P##GetShaderResources) X(P##GetSamplers) X(P##GetConstantBuffers) \
    X(P##GetConstantBuffers1) X(P##GetShader)

#define TRACE11_CTX_METHODS(X) \
    X(QueryInterface) X(AddRef) X(Release) \
    X(GetDevice) X(GetPrivateData) X(SetPrivateData) X(SetPrivateDataInterface) \
    TRACE11_CTX_STAGE_METHODS(X, VS) TRACE11_CTX_STAGE_METHODS(X, PS) \
    TRACE11_CTX_STAGE_METHODS(X, GS) TRACE11_CTX_STAGE_METHODS(X, HS) \
    TRACE11_CTX_STAGE_METHODS(X, DS) TRACE11_CTX_STAGE_METHODS(X, CS) \
    X(Draw) X(DrawIndexed) X(DrawInstanced) X(DrawIndexedInstanced) X(DrawAuto) \
    X(DrawInstancedIndirect) X(DrawIndexedInstancedIndirect) X(Dispatch) X(DispatchIndirect) \
    X(Map) X(Unmap) X(IASetInputLayout) X(IASetVertexBuffers) X(IASetIndexBuffer) \
    X(IASetPrimitiveTopology) X(Begin) X(End) X(GetData) X(SetPredication) \
    X(OMSetRenderTargets) X(OMSetRenderTargetsAndUnorderedAccessViews) X(OMSetBlendState) \
    X(OMSetDepthStencilState) X(SOSetTargets) X(RSSetState) X(RSSetViewports) \
    X(RSSetScissorRects) X(CopySubresourceRegion) X(CopyResource) X(UpdateSubresource) \
    X(CopyStructureCount) X(ClearRenderTargetView) X(ClearUnorderedAccessViewUint) \
    X(ClearUnorderedAccessViewFloat) X(ClearDepthStencilView) X(GenerateMips) \
    X(SetResourceMinLOD) X(GetResourceMinLOD) X(ResolveSubresource) X(ExecuteCommandList) \
    X(CSSetUnorderedAccessViews) X(CSGetUnorderedAccessViews) \
    X(IAGetInputLayout) X(IAGetVertexBuffers) X(IAGetIndexBuffer) X(IAGetPrimitiveTopology) \
    X(GetPredication) X(OMGetRenderTargets) X(OMGetRenderTargetsAndUnorderedAccessViews) \
    X(OMGetBlendState) X(OMGetDepthStencilState) X(SOGetTargets) X(RSGetState) \
    X(RSGetViewports) X(RSGetScissorRects) X(ClearState) X(Flush) X(GetType) \
    X(GetContextFlags) X(FinishCommandList) \
    /* ID3D11DeviceContext1 */ \
    X(CopySubresourceRegion1) X(UpdateSubresource1) X(DiscardResource) X(DiscardView) \
    X(SwapDeviceContextState) X(ClearView) X(DiscardView1) \
    /* ID3D11DeviceContext2 */ \
    X(UpdateTileMappings) X(CopyTileMappings) X(CopyTiles) X(UpdateTiles) X(ResizeTilePool) \
    X(TiledResourceBarrier) X(IsAnnotationEnabled) X(SetMarkerInt) X(BeginEventInt) X(EndEvent) \
    /* ID3D11DeviceContext3 / 4 */ \
    X(Flush1) X(SetHardwareProtectionState) X(GetHardwareProtectionState) X(Signal) X(Wait)

#define TRACE11_X_ENUM_D(n) D_##n,
#define TRACE11_X_ENUM_C(n) C_##n,
#define TRACE11_X_NAME(n) #n,

enum DevMethod : int { TRACE11_DEV_METHODS(TRACE11_X_ENUM_D) D_COUNT };
enum CtxMethod : int { TRACE11_CTX_METHODS(TRACE11_X_ENUM_C) C_COUNT };

inline const char* const kDevNames[D_COUNT] = { TRACE11_DEV_METHODS(TRACE11_X_NAME) };
inline const char* const kCtxNames[C_COUNT] = { TRACE11_CTX_METHODS(TRACE11_X_NAME) };

// ---------------------------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------------------------
inline std::string Fmt(const char* f, ...) {
    char b[2048];
    va_list a;
    va_start(a, f);
    int n = vsnprintf(b, sizeof(b), f, a);
    va_end(a);
    if (n < 0) n = 0;
    if (n >= static_cast<int>(sizeof(b))) n = static_cast<int>(sizeof(b)) - 1;
    return std::string(b, static_cast<size_t>(n));
}

inline void UpMax(std::atomic<uint32_t>& a, uint32_t v) noexcept {
    uint32_t c = a.load(std::memory_order_relaxed);
    while (v > c && !a.compare_exchange_weak(c, v, std::memory_order_relaxed)) {}
}

// Lock-free histogram keyed by a packed 64-bit integer (fixed open-addressing table, N = 2^k).
template <size_t N>
struct IntHist {
    std::atomic<uint64_t> key[N];   // stored as key + 1; 0 = empty slot
    std::atomic<uint64_t> cnt[N];
    std::atomic<uint64_t> overflow;

    void Add(uint64_t k) noexcept {
        const uint64_t kk = k + 1;
        size_t i = static_cast<size_t>((kk * 0x9E3779B97F4A7C15ull) >> 40) & (N - 1);
        for (size_t probe = 0; probe < N; ++probe, i = (i + 1) & (N - 1)) {
            uint64_t cur = key[i].load(std::memory_order_relaxed);
            if (cur == 0 && key[i].compare_exchange_strong(cur, kk, std::memory_order_relaxed))
                cur = kk;
            if (cur == kk) {
                cnt[i].fetch_add(1, std::memory_order_relaxed);
                return;
            }
        }
        overflow.fetch_add(1, std::memory_order_relaxed);
    }
    // Entries sorted by count, descending.
    std::vector<std::pair<uint64_t, uint64_t>> Sorted() const {
        std::vector<std::pair<uint64_t, uint64_t>> v;
        for (size_t i = 0; i < N; ++i) {
            const uint64_t k = key[i].load(std::memory_order_relaxed);
            if (k) v.emplace_back(k - 1, cnt[i].load(std::memory_order_relaxed));
        }
        std::sort(v.begin(), v.end(),
                  [](const std::pair<uint64_t, uint64_t>& a, const std::pair<uint64_t, uint64_t>& b) {
                      return a.second != b.second ? a.second > b.second : a.first < b.first;
                  });
        return v;
    }
};

// Mutex-protected histogram keyed by a string, with a cap on distinct keys and three optional
// per-key aggregates (min of v, max of v, max of v2).
struct Hist {
    struct Entry {
        uint64_t n = 0, lo = ~0ull, hi = 0, hi2 = 0;
    };
    explicit Hist(size_t cap_ = 400) : cap(cap_) {}
    void Add(const std::string& k, uint64_t v = 0, uint64_t v2 = 0) {
        std::lock_guard<std::mutex> lock(m);
        ++total;
        auto it = map.find(k);
        if (it == map.end()) {
            if (map.size() >= cap) it = map.emplace("<other: distinct-key cap reached>", Entry()).first;
            else it = map.emplace(k, Entry()).first;
        }
        Entry& e = it->second;
        ++e.n;
        if (v < e.lo) e.lo = v;
        if (v > e.hi) e.hi = v;
        if (v2 > e.hi2) e.hi2 = v2;
    }
    std::mutex m;
    std::unordered_map<std::string, Entry> map;
    size_t cap;
    uint64_t total = 0;
};

// ---------------------------------------------------------------------------------------------
// Name tables
// ---------------------------------------------------------------------------------------------
inline const char* const kFormatNames[] = {
    "UNKNOWN", "R32G32B32A32_TYPELESS", "R32G32B32A32_FLOAT", "R32G32B32A32_UINT",
    "R32G32B32A32_SINT", "R32G32B32_TYPELESS", "R32G32B32_FLOAT", "R32G32B32_UINT",
    "R32G32B32_SINT", "R16G16B16A16_TYPELESS", "R16G16B16A16_FLOAT", "R16G16B16A16_UNORM",
    "R16G16B16A16_UINT", "R16G16B16A16_SNORM", "R16G16B16A16_SINT", "R32G32_TYPELESS",
    "R32G32_FLOAT", "R32G32_UINT", "R32G32_SINT", "R32G8X24_TYPELESS", "D32_FLOAT_S8X24_UINT",
    "R32_FLOAT_X8X24_TYPELESS", "X32_TYPELESS_G8X24_UINT", "R10G10B10A2_TYPELESS",
    "R10G10B10A2_UNORM", "R10G10B10A2_UINT", "R11G11B10_FLOAT", "R8G8B8A8_TYPELESS",
    "R8G8B8A8_UNORM", "R8G8B8A8_UNORM_SRGB", "R8G8B8A8_UINT", "R8G8B8A8_SNORM", "R8G8B8A8_SINT",
    "R16G16_TYPELESS", "R16G16_FLOAT", "R16G16_UNORM", "R16G16_UINT", "R16G16_SNORM",
    "R16G16_SINT", "R32_TYPELESS", "D32_FLOAT", "R32_FLOAT", "R32_UINT", "R32_SINT",
    "R24G8_TYPELESS", "D24_UNORM_S8_UINT", "R24_UNORM_X8_TYPELESS", "X24_TYPELESS_G8_UINT",
    "R8G8_TYPELESS", "R8G8_UNORM", "R8G8_UINT", "R8G8_SNORM", "R8G8_SINT", "R16_TYPELESS",
    "R16_FLOAT", "D16_UNORM", "R16_UNORM", "R16_UINT", "R16_SNORM", "R16_SINT", "R8_TYPELESS",
    "R8_UNORM", "R8_UINT", "R8_SNORM", "R8_SINT", "A8_UNORM", "R1_UNORM", "R9G9B9E5_SHAREDEXP",
    "R8G8_B8G8_UNORM", "G8R8_G8B8_UNORM", "BC1_TYPELESS", "BC1_UNORM", "BC1_UNORM_SRGB",
    "BC2_TYPELESS", "BC2_UNORM", "BC2_UNORM_SRGB", "BC3_TYPELESS", "BC3_UNORM", "BC3_UNORM_SRGB",
    "BC4_TYPELESS", "BC4_UNORM", "BC4_SNORM", "BC5_TYPELESS", "BC5_UNORM", "BC5_SNORM",
    "B5G6R5_UNORM", "B5G5R5A1_UNORM", "B8G8R8A8_UNORM", "B8G8R8X8_UNORM",
    "R10G10B10_XR_BIAS_A2_UNORM", "B8G8R8A8_TYPELESS", "B8G8R8A8_UNORM_SRGB",
    "B8G8R8X8_TYPELESS", "B8G8R8X8_UNORM_SRGB", "BC6H_TYPELESS", "BC6H_UF16", "BC6H_SF16",
    "BC7_TYPELESS", "BC7_UNORM", "BC7_UNORM_SRGB", "AYUV", "Y410", "Y416", "NV12", "P010", "P016",
    "420_OPAQUE", "YUY2", "Y210", "Y216", "NV11", "AI44", "IA44", "P8", "A8P8", "B4G4R4A4_UNORM",
};
static_assert(sizeof(kFormatNames) / sizeof(kFormatNames[0]) == 116, "format table size");
static_assert(DXGI_FORMAT_R8G8B8A8_UNORM == 28 && DXGI_FORMAT_D24_UNORM_S8_UINT == 45 &&
              DXGI_FORMAT_BC1_UNORM == 71 && DXGI_FORMAT_B8G8R8A8_UNORM == 87 &&
              DXGI_FORMAT_BC7_UNORM_SRGB == 99 && DXGI_FORMAT_B4G4R4A4_UNORM == 115,
              "format table order");

inline std::string FormatName(UINT f) {
    if (f < sizeof(kFormatNames) / sizeof(kFormatNames[0])) return kFormatNames[f];
    return Fmt("FORMAT#%u", f);
}
template <size_t N>
inline std::string EnumName(const char* const (&names)[N], UINT v) {
    if (v < N && names[v][0]) return names[v];
    return Fmt("#%u", v);
}

inline const char* const kUsageNames[] = { "DEFAULT", "IMMUTABLE", "DYNAMIC", "STAGING" };
inline const char* const kDimNames[] = { "UNKNOWN", "BUFFER", "TEX1D", "TEX2D", "TEX3D" };
inline const char* const kMapNames[] = { "MAP#0", "READ", "WRITE", "READ_WRITE", "WRITE_DISCARD",
                                         "WRITE_NO_OVERWRITE", "MAP#6", "MAP#7" };
inline const char* const kSrvDims[] = { "UNKNOWN", "BUFFER", "TEXTURE1D", "TEXTURE1DARRAY",
    "TEXTURE2D", "TEXTURE2DARRAY", "TEXTURE2DMS", "TEXTURE2DMSARRAY", "TEXTURE3D", "TEXTURECUBE",
    "TEXTURECUBEARRAY", "BUFFEREX" };
inline const char* const kRtvDims[] = { "UNKNOWN", "BUFFER", "TEXTURE1D", "TEXTURE1DARRAY",
    "TEXTURE2D", "TEXTURE2DARRAY", "TEXTURE2DMS", "TEXTURE2DMSARRAY", "TEXTURE3D" };
inline const char* const kDsvDims[] = { "UNKNOWN", "TEXTURE1D", "TEXTURE1DARRAY", "TEXTURE2D",
    "TEXTURE2DARRAY", "TEXTURE2DMS", "TEXTURE2DMSARRAY" };
inline const char* const kUavDims[] = { "UNKNOWN", "BUFFER", "TEXTURE1D", "TEXTURE1DARRAY",
    "TEXTURE2D", "TEXTURE2DARRAY", "", "", "TEXTURE3D" };
inline const char* const kQueryNames[] = { "EVENT", "OCCLUSION", "TIMESTAMP",
    "TIMESTAMP_DISJOINT", "PIPELINE_STATISTICS", "OCCLUSION_PREDICATE", "SO_STATISTICS",
    "SO_OVERFLOW_PREDICATE", "SO_STATISTICS_STREAM0", "SO_OVERFLOW_PREDICATE_STREAM0",
    "SO_STATISTICS_STREAM1", "SO_OVERFLOW_PREDICATE_STREAM1", "SO_STATISTICS_STREAM2",
    "SO_OVERFLOW_PREDICATE_STREAM2", "SO_STATISTICS_STREAM3", "SO_OVERFLOW_PREDICATE_STREAM3" };
inline const char* const kFeatureNames[] = { "THREADING", "DOUBLES", "FORMAT_SUPPORT",
    "FORMAT_SUPPORT2", "D3D10_X_HARDWARE_OPTIONS", "D3D11_OPTIONS", "ARCHITECTURE_INFO",
    "D3D9_OPTIONS", "SHADER_MIN_PRECISION_SUPPORT", "D3D9_SHADOW_SUPPORT", "D3D11_OPTIONS1",
    "D3D9_SIMPLE_INSTANCING_SUPPORT", "MARKER_SUPPORT", "D3D9_OPTIONS1", "D3D11_OPTIONS2",
    "D3D11_OPTIONS3", "GPU_VIRTUAL_ADDRESS_SUPPORT", "D3D11_OPTIONS4", "SHADER_CACHE",
    "D3D11_OPTIONS5", "DISPLAYABLE" };
inline const char* const kDrawNames[] = { "Draw", "DrawIndexed", "DrawInstanced",
    "DrawIndexedInstanced", "DrawAuto", "DrawInstancedIndirect", "DrawIndexedInstancedIndirect",
    "DRAW#7" };
inline const char* const kStageNames[] = { "VS", "PS", "GS", "HS", "DS", "CS" };
inline const char* const kKindNames[] = { "immediate", "deferred" };

inline std::string TopologyName(UINT t) {
    static const char* const low[] = { "UNDEFINED", "POINTLIST", "LINELIST", "LINESTRIP",
                                       "TRIANGLELIST", "TRIANGLESTRIP" };
    static const char* const adj[] = { "LINELIST_ADJ", "LINESTRIP_ADJ", "TRIANGLELIST_ADJ",
                                       "TRIANGLESTRIP_ADJ" };
    if (t <= 5) return low[t];
    if (t >= 10 && t <= 13) return adj[t - 10];
    if (t >= 33 && t <= 64) return Fmt("%u_CONTROL_POINT_PATCHLIST", t - 32);
    return Fmt("TOPOLOGY#%u", t);
}

inline std::string BindName(UINT b) {
    static const char* const bits[] = { "VB", "IB", "CB", "SRV", "SO", "RT", "DS", "UAV", "DEC", "VENC" };
    if (!b) return "0";
    std::string s;
    for (UINT i = 0; i < 10; ++i)
        if (b & (1u << i)) {
            if (!s.empty()) s += '|';
            s += bits[i];
        }
    if (b >> 10) s += Fmt("|0x%x", b & ~0x3FFu);
    return s;
}
inline const char* CpuName(UINT c) {
    const bool w = (c & D3D11_CPU_ACCESS_WRITE) != 0, r = (c & D3D11_CPU_ACCESS_READ) != 0;
    return w ? (r ? "RW" : "W") : (r ? "R" : "-");
}
inline std::string ResultTail(HRESULT hr, const void* out) {
    if (FAILED(hr)) return Fmt(" [FAILED 0x%08lX]", static_cast<unsigned long>(hr));
    if (!out) return " [validate-only, null out pointer]";
    return std::string();
}

// Dimension / usage / bind flags / format of a resource (cheap immutable getters).
struct ResInfo {
    UINT dim = 0, usage = 0, bind = 0, format = 0;
};
inline ResInfo Info(ID3D11Resource* r) {
    ResInfo i;
    if (!r) return i;
    D3D11_RESOURCE_DIMENSION d = D3D11_RESOURCE_DIMENSION_UNKNOWN;
    r->GetType(&d);
    i.dim = static_cast<UINT>(d);
    switch (d) {
    case D3D11_RESOURCE_DIMENSION_BUFFER: {
        D3D11_BUFFER_DESC b;
        static_cast<ID3D11Buffer*>(r)->GetDesc(&b);
        i.usage = b.Usage; i.bind = b.BindFlags;
        break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE1D: {
        D3D11_TEXTURE1D_DESC t;
        static_cast<ID3D11Texture1D*>(r)->GetDesc(&t);
        i.usage = t.Usage; i.bind = t.BindFlags; i.format = t.Format;
        break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE2D: {
        D3D11_TEXTURE2D_DESC t;
        static_cast<ID3D11Texture2D*>(r)->GetDesc(&t);
        i.usage = t.Usage; i.bind = t.BindFlags; i.format = t.Format;
        break;
    }
    case D3D11_RESOURCE_DIMENSION_TEXTURE3D: {
        D3D11_TEXTURE3D_DESC t;
        static_cast<ID3D11Texture3D*>(r)->GetDesc(&t);
        i.usage = t.Usage; i.bind = t.BindFlags; i.format = t.Format;
        break;
    }
    default: break;
    }
    return i;
}

// ---------------------------------------------------------------------------------------------
// Global statistics
// ---------------------------------------------------------------------------------------------
enum SlotId : int {
    // stage * 3 + { 0 = shader resources, 1 = samplers, 2 = constant buffers } for 6 stages
    SL_CSUAV = 18, SL_IAVB, SL_VIEWPORT, SL_SCISSOR, SL_SOTARGET, SL_COUNT
};
struct SlotStat {
    std::atomic<uint32_t> maxEnd;       // highest slot index touched + 1
    std::atomic<uint32_t> maxNonNull;   // highest slot index bound non-null + 1
    std::atomic<uint32_t> maxCount;     // largest count in one call
};

inline std::atomic<uint64_t> g_frames;
inline std::atomic<uint64_t> g_dev[D_COUNT];
inline std::atomic<uint64_t> g_ctx[2][C_COUNT];        // [immediate / deferred]
inline IntHist<64> g_threads[3];                       // [device / immediate / deferred] by thread id
inline SlotStat g_slots[2][SL_COUNT];
inline std::atomic<uint64_t> g_shaderSet[2][6][3];     // [kind][stage][non-null, null, class instances]
inline std::atomic<uint64_t> g_cmdList[2][2][2];       // [kind][Finish, Execute][restore flag]
inline IntHist<1024> g_mapHist;
inline IntHist<512> g_drawHist;
inline IntHist<512> g_omHist;
inline IntHist<512> g_updateHist;
inline IntHist<1024> g_copyHist;

inline Hist g_hBuffer, g_hTexture, g_hView, g_hInputLayout, g_hShader, g_hQuery, g_hDeferred,
    g_hFormatSupport, g_hFeature;
inline Hist g_hBlend(4096), g_hDepthStencil(4096), g_hRasterizer(4096), g_hSampler(4096);

struct QiTable {
    struct Entry {
        GUID iid;
        uint64_t n, ok;
        int how;   // 0 = proxy returned, 1 = forwarded to the real object, 2 = refused by proxy
    };
    void Add(REFIID iid, HRESULT hr, int how) {
        std::lock_guard<std::mutex> lock(m);
        for (Entry& e : v)
            if (IsEqualGUID(e.iid, iid)) {
                ++e.n;
                if (SUCCEEDED(hr)) ++e.ok;
                return;
            }
        if (v.size() < 256) v.push_back(Entry{ iid, 1, SUCCEEDED(hr) ? 1u : 0u, how });
    }
    std::mutex m;
    std::vector<Entry> v;
};
inline QiTable g_qi[2];   // [device, contexts]

// Private IIDs used to recognise the proxies.
inline const GUID kIID_DeviceProxy = { 0x7c1e11d0, 0x4f2a, 0x4b61, { 0x9a, 0x11, 0x54, 0x52, 0x41, 0x43, 0x45, 0x01 } };
inline const GUID kIID_ContextProxy = { 0x7c1e11d0, 0x4f2a, 0x4b61, { 0x9a, 0x11, 0x54, 0x52, 0x41, 0x43, 0x45, 0x02 } };

struct IidName {
    GUID iid;
    const char* name;
};
inline const IidName kIidNames[] = {
    { __uuidof(IUnknown), "IUnknown" },
    { __uuidof(ID3D11DeviceChild), "ID3D11DeviceChild" },
    { __uuidof(ID3D11Device), "ID3D11Device" },
    { __uuidof(ID3D11Device1), "ID3D11Device1" },
    { __uuidof(ID3D11Device2), "ID3D11Device2" },
    { __uuidof(ID3D11Device3), "ID3D11Device3" },
    { __uuidof(ID3D11Device4), "ID3D11Device4" },
    { __uuidof(ID3D11Device5), "ID3D11Device5" },
    { __uuidof(ID3D11DeviceContext), "ID3D11DeviceContext" },
    { __uuidof(ID3D11DeviceContext1), "ID3D11DeviceContext1" },
    { __uuidof(ID3D11DeviceContext2), "ID3D11DeviceContext2" },
    { __uuidof(ID3D11DeviceContext3), "ID3D11DeviceContext3" },
    { __uuidof(ID3D11DeviceContext4), "ID3D11DeviceContext4" },
    { __uuidof(IDXGIObject), "IDXGIObject" },
    { __uuidof(IDXGIDevice), "IDXGIDevice" },
    { __uuidof(IDXGIDevice1), "IDXGIDevice1" },
    { __uuidof(IDXGIDevice2), "IDXGIDevice2" },
    { __uuidof(IDXGIDevice3), "IDXGIDevice3" },
    { __uuidof(IDXGIDevice4), "IDXGIDevice4" },
    { __uuidof(IDXGIDeviceSubObject), "IDXGIDeviceSubObject" },
    { __uuidof(ID3D11Multithread), "ID3D11Multithread (= ID3D10Multithread)" },
    { __uuidof(ID3D11InfoQueue), "ID3D11InfoQueue" },
    { __uuidof(ID3D11Debug), "ID3D11Debug" },
    { __uuidof(ID3D11SwitchToRef), "ID3D11SwitchToRef" },
    { __uuidof(ID3D11TracingDevice), "ID3D11TracingDevice" },
    { __uuidof(ID3DUserDefinedAnnotation), "ID3DUserDefinedAnnotation" },
    { __uuidof(ID3D11VideoDevice), "ID3D11VideoDevice" },
    { __uuidof(ID3D11VideoDevice1), "ID3D11VideoDevice1" },
    { __uuidof(ID3D11VideoContext), "ID3D11VideoContext" },
    { __uuidof(ID3D11VideoContext1), "ID3D11VideoContext1" },
    { { 0x9b7e4c0f, 0x342c, 0x4106, { 0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0 } }, "ID3D10Device" },
    { { 0x9b7e4c8f, 0x342c, 0x4106, { 0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0 } }, "ID3D10Device1" },
    { { 0x85611e73, 0x70a9, 0x490e, { 0x96, 0x14, 0xa9, 0xe3, 0x02, 0x77, 0x79, 0x04 } }, "ID3D11On12Device" },
    { { 0x189819f1, 0x1db6, 0x4b57, { 0xbe, 0x54, 0x18, 0x21, 0x33, 0x9b, 0x85, 0xf7 } }, "ID3D12Device" },
};

// ---------------------------------------------------------------------------------------------
// Key builders for the creation histograms
// ---------------------------------------------------------------------------------------------
inline std::string TextureKey(const char* what, UINT format, UINT usage, UINT bind, UINT cpu,
                              UINT misc, UINT mips, UINT arraySize, UINT samples, UINT quality,
                              bool init) {
    return Fmt("%s fmt=%s usage=%s bind=%s cpu=%s misc=0x%x mips=%u array=%u samples=%u/%u init=%s",
               what, FormatName(format).c_str(), EnumName(kUsageNames, usage).c_str(),
               BindName(bind).c_str(), CpuName(cpu), misc, mips, arraySize, samples, quality,
               init ? "yes" : "no");
}

template <size_t N>
inline std::string ViewKey(const char* what, ID3D11Resource* res, bool hasDesc, UINT format,
                           UINT dim, const char* const (&dimNames)[N], UINT flags) {
    const ResInfo ri = Info(res);
    const std::string resource = Fmt("resource=%s/%s", EnumName(kDimNames, ri.dim).c_str(),
                                     FormatName(ri.format).c_str());
    if (!hasDesc) return Fmt("%s null desc; %s", what, resource.c_str());
    return Fmt("%s fmt=%s dim=%s flags=0x%x; %s", what, FormatName(format).c_str(),
               EnumName(dimNames, dim).c_str(), flags, resource.c_str());
}

template <class RT>
inline std::string BlendTargetKey(UINT i, const RT& r) {
    if (!r.BlendEnable) return Fmt(" rt%u[off mask=%x]", i, static_cast<unsigned>(r.RenderTargetWriteMask));
    return Fmt(" rt%u[src=%d dst=%d op=%d srcA=%d dstA=%d opA=%d mask=%x]", i,
               static_cast<int>(r.SrcBlend), static_cast<int>(r.DestBlend), static_cast<int>(r.BlendOp),
               static_cast<int>(r.SrcBlendAlpha), static_cast<int>(r.DestBlendAlpha),
               static_cast<int>(r.BlendOpAlpha), static_cast<unsigned>(r.RenderTargetWriteMask));
}
inline std::string BlendKey(const D3D11_BLEND_DESC& d) {
    std::string s = Fmt("a2c=%d indep=%d", d.AlphaToCoverageEnable != 0, d.IndependentBlendEnable != 0);
    const UINT n = d.IndependentBlendEnable ? 8u : 1u;
    for (UINT i = 0; i < n; ++i) s += BlendTargetKey(i, d.RenderTarget[i]);
    return s;
}
inline std::string BlendKey1(const D3D11_BLEND_DESC1& d) {
    std::string s = Fmt("[v1] a2c=%d indep=%d", d.AlphaToCoverageEnable != 0, d.IndependentBlendEnable != 0);
    const UINT n = d.IndependentBlendEnable ? 8u : 1u;
    for (UINT i = 0; i < n; ++i) {
        s += BlendTargetKey(i, d.RenderTarget[i]);
        if (d.RenderTarget[i].LogicOpEnable) s += Fmt("{logicop=%d}", static_cast<int>(d.RenderTarget[i].LogicOp));
    }
    return s;
}
inline std::string DepthStencilKey(const D3D11_DEPTH_STENCIL_DESC& d) {
    std::string s = Fmt("depth=%d write=%d func=%d stencil=%d", d.DepthEnable != 0,
                        static_cast<int>(d.DepthWriteMask), static_cast<int>(d.DepthFunc),
                        d.StencilEnable != 0);
    if (d.StencilEnable)
        s += Fmt(" rmask=%02x wmask=%02x front[fail=%d zfail=%d pass=%d func=%d] back[fail=%d zfail=%d pass=%d func=%d]",
                 static_cast<unsigned>(d.StencilReadMask), static_cast<unsigned>(d.StencilWriteMask),
                 static_cast<int>(d.FrontFace.StencilFailOp), static_cast<int>(d.FrontFace.StencilDepthFailOp),
                 static_cast<int>(d.FrontFace.StencilPassOp), static_cast<int>(d.FrontFace.StencilFunc),
                 static_cast<int>(d.BackFace.StencilFailOp), static_cast<int>(d.BackFace.StencilDepthFailOp),
                 static_cast<int>(d.BackFace.StencilPassOp), static_cast<int>(d.BackFace.StencilFunc));
    return s;
}
template <class D>
inline std::string RasterizerKey(const D& d) {
    return Fmt("fill=%d cull=%d ccw=%d bias=%d clamp=%g slope=%g clip=%d scissor=%d ms=%d aaline=%d",
               static_cast<int>(d.FillMode), static_cast<int>(d.CullMode), d.FrontCounterClockwise != 0,
               static_cast<int>(d.DepthBias), static_cast<double>(d.DepthBiasClamp),
               static_cast<double>(d.SlopeScaledDepthBias), d.DepthClipEnable != 0,
               d.ScissorEnable != 0, d.MultisampleEnable != 0, d.AntialiasedLineEnable != 0);
}
inline std::string SamplerKey(const D3D11_SAMPLER_DESC& d) {
    return Fmt("filter=0x%x u=%d v=%d w=%d lodbias=%g aniso=%u cmp=%d border=[%g,%g,%g,%g] lod=[%g,%g]",
               static_cast<unsigned>(d.Filter), static_cast<int>(d.AddressU), static_cast<int>(d.AddressV),
               static_cast<int>(d.AddressW), static_cast<double>(d.MipLODBias), d.MaxAnisotropy,
               static_cast<int>(d.ComparisonFunc), static_cast<double>(d.BorderColor[0]),
               static_cast<double>(d.BorderColor[1]), static_cast<double>(d.BorderColor[2]),
               static_cast<double>(d.BorderColor[3]), static_cast<double>(d.MinLOD),
               static_cast<double>(d.MaxLOD));
}
inline std::string InputLayoutKey(const D3D11_INPUT_ELEMENT_DESC* e, UINT n) {
    std::string s = Fmt("%u elem:", n);
    for (UINT i = 0; e && i < n; ++i) {
        s += Fmt(" %s%u/%s/slot%u/", e[i].SemanticName ? e[i].SemanticName : "?", e[i].SemanticIndex,
                 FormatName(e[i].Format).c_str(), e[i].InputSlot);
        if (e[i].AlignedByteOffset == D3D11_APPEND_ALIGNED_ELEMENT) s += "append";
        else s += Fmt("+%u", e[i].AlignedByteOffset);
        s += Fmt("/%s%u;", e[i].InputSlotClass == D3D11_INPUT_PER_INSTANCE_DATA ? "INST" : "VTX",
                 e[i].InstanceDataStepRate);
    }
    return s;
}

// ---------------------------------------------------------------------------------------------
// Hot-path helpers for the context proxy
// ---------------------------------------------------------------------------------------------
template <class T>
inline void Slots(int kind, int id, UINT start, UINT n, T* const* pp) noexcept {
    SlotStat& s = g_slots[kind][id];
    UpMax(s.maxCount, n);
    UpMax(s.maxEnd, start + n);
    if (pp)
        for (UINT i = n; i-- > 0;)
            if (pp[i]) {
                UpMax(s.maxNonNull, start + i + 1);
                break;
            }
}
inline void SlotsPlain(int kind, int id, UINT n) noexcept {
    SlotStat& s = g_slots[kind][id];
    UpMax(s.maxCount, n);
    UpMax(s.maxEnd, n);
    UpMax(s.maxNonNull, n);
}
inline void ShaderSet(int kind, int stage, bool nonNull, bool classInstances) noexcept {
    g_shaderSet[kind][stage][nonNull ? 0 : 1].fetch_add(1, std::memory_order_relaxed);
    if (classInstances) g_shaderSet[kind][stage][2].fetch_add(1, std::memory_order_relaxed);
}

enum CopyOp : uint64_t { OP_CopyResource, OP_CopySubresourceRegion, OP_CopySubresourceRegion1,
                         OP_ResolveSubresource, OP_GenerateMips };
inline void CountCopy(int kind, CopyOp op, ID3D11Resource* dst, ID3D11Resource* src, bool box,
                      UINT resolveFormat) {
    const ResInfo d = Info(dst), s = Info(src);
    g_copyHist.Add(static_cast<uint64_t>(kind) | (static_cast<uint64_t>(op) << 1) |
                   (static_cast<uint64_t>(d.dim & 7) << 4) |
                   (static_cast<uint64_t>(d.format & 0xFF) << 7) |
                   (static_cast<uint64_t>(s.format & 0xFF) << 15) |
                   (static_cast<uint64_t>(d.usage & 3) << 23) |
                   (static_cast<uint64_t>(s.usage & 3) << 25) |
                   (static_cast<uint64_t>(box ? 1 : 0) << 27) |
                   (static_cast<uint64_t>(resolveFormat & 0xFF) << 28));
}
inline void CountUpdate(int kind, bool v1, ID3D11Resource* dst, UINT sub, bool box, UINT copyFlags) {
    const ResInfo d = Info(dst);
    g_updateHist.Add(static_cast<uint64_t>(kind) | (static_cast<uint64_t>(d.dim & 7) << 1) |
                     (static_cast<uint64_t>(d.usage & 3) << 4) |
                     (static_cast<uint64_t>(box ? 1 : 0) << 6) |
                     (static_cast<uint64_t>(d.bind & 0x3FF) << 7) |
                     (static_cast<uint64_t>(sub ? 1 : 0) << 17) |
                     (static_cast<uint64_t>(v1 ? 1 : 0) << 18) |
                     (static_cast<uint64_t>(copyFlags & 3) << 19));
}

class ContextProxy;

// ---------------------------------------------------------------------------------------------
// Device proxy
// ---------------------------------------------------------------------------------------------
#define TRACE11_D(r, ret, name, params, args) \
    ret STDMETHODCALLTYPE name params override { Hit(D_##name); return r->name args; }

class DeviceProxy final : public ID3D11Device5 {
public:
    ID3D11Device* r0_;
    ID3D11Device1* r1_ = nullptr;
    ID3D11Device2* r2_ = nullptr;
    ID3D11Device3* r3_ = nullptr;
    ID3D11Device4* r4_ = nullptr;
    ID3D11Device5* r5_ = nullptr;
    ContextProxy* imm_ = nullptr;      // owned; lives exactly as long as the device proxy
    std::atomic<ULONG> refs_{ 1 };     // COM reference count of the device proxy
    std::atomic<LONG> life_{ 1 };      // device refs + immediate-context refs + deferred contexts

    explicit DeviceProxy(ID3D11Device* real) : r0_(real) {   // takes over the caller's reference
        real->QueryInterface(__uuidof(ID3D11Device1), reinterpret_cast<void**>(&r1_));
        real->QueryInterface(__uuidof(ID3D11Device2), reinterpret_cast<void**>(&r2_));
        real->QueryInterface(__uuidof(ID3D11Device3), reinterpret_cast<void**>(&r3_));
        real->QueryInterface(__uuidof(ID3D11Device4), reinterpret_cast<void**>(&r4_));
        real->QueryInterface(__uuidof(ID3D11Device5), reinterpret_cast<void**>(&r5_));
    }
    ~DeviceProxy();

    static void Hit(int id) noexcept {
        g_dev[id].fetch_add(1, std::memory_order_relaxed);
        g_threads[0].Add(GetCurrentThreadId());
    }
    void LifeAdd() noexcept { life_.fetch_add(1, std::memory_order_relaxed); }
    void LifeRelease() noexcept {
        if (life_.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this;
    }
    ULONG Ref() noexcept {
        LifeAdd();
        return refs_.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    ULONG Unref() noexcept {
        const ULONG r = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        LifeRelease();
        return r;
    }
    inline ContextProxy* NewDeferred(ID3D11DeviceContext* real);
    inline ContextProxy* Immediate();   // AddRef'd

    // ---- IUnknown ----
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualGUID(riid, kIID_DeviceProxy)) {
            Ref();
            *ppv = this;
            return S_OK;
        }
        Hit(D_QueryInterface);
        int how = 1;
        HRESULT hr;
        const bool mine = IsEqualGUID(riid, __uuidof(IUnknown)) || IsEqualGUID(riid, __uuidof(ID3D11Device));
        const bool v1 = IsEqualGUID(riid, __uuidof(ID3D11Device1)), v2 = IsEqualGUID(riid, __uuidof(ID3D11Device2)),
                   v3 = IsEqualGUID(riid, __uuidof(ID3D11Device3)), v4 = IsEqualGUID(riid, __uuidof(ID3D11Device4)),
                   v5 = IsEqualGUID(riid, __uuidof(ID3D11Device5));
        if (mine || v1 || v2 || v3 || v4 || v5) {
            const bool supported = mine || (v1 && r1_) || (v2 && r2_) || (v3 && r3_) || (v4 && r4_) || (v5 && r5_);
            if (supported) {
                Ref();
                *ppv = static_cast<ID3D11Device5*>(this);
                hr = S_OK;
                how = 0;
            } else {
                *ppv = nullptr;
                hr = E_NOINTERFACE;
                how = 2;
            }
        } else {
            hr = r0_->QueryInterface(riid, ppv);
        }
        g_qi[0].Add(riid, hr, how);
        return hr;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { Hit(D_AddRef); return Ref(); }
    ULONG STDMETHODCALLTYPE Release() override { Hit(D_Release); return Unref(); }

    // ---- ID3D11Device: resources ----
    HRESULT STDMETHODCALLTYPE CreateBuffer(const D3D11_BUFFER_DESC* d, const D3D11_SUBRESOURCE_DATA* init,
                                           ID3D11Buffer** pp) override {
        Hit(D_CreateBuffer);
        const HRESULT hr = r0_->CreateBuffer(d, init, pp);
        if (d)
            g_hBuffer.Add(Fmt("usage=%s bind=%s cpu=%s misc=0x%x stride=%u init=%s%s",
                              EnumName(kUsageNames, d->Usage).c_str(), BindName(d->BindFlags).c_str(),
                              CpuName(d->CPUAccessFlags), d->MiscFlags, d->StructureByteStride,
                              init ? "yes" : "no", ResultTail(hr, pp).c_str()),
                          d->ByteWidth);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateTexture1D(const D3D11_TEXTURE1D_DESC* d, const D3D11_SUBRESOURCE_DATA* init,
                                              ID3D11Texture1D** pp) override {
        Hit(D_CreateTexture1D);
        const HRESULT hr = r0_->CreateTexture1D(d, init, pp);
        if (d)
            g_hTexture.Add(TextureKey("Texture1D", d->Format, d->Usage, d->BindFlags, d->CPUAccessFlags,
                                      d->MiscFlags, d->MipLevels, d->ArraySize, 1, 0, init != nullptr) +
                               ResultTail(hr, pp),
                           d->Width, 1);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateTexture2D(const D3D11_TEXTURE2D_DESC* d, const D3D11_SUBRESOURCE_DATA* init,
                                              ID3D11Texture2D** pp) override {
        Hit(D_CreateTexture2D);
        const HRESULT hr = r0_->CreateTexture2D(d, init, pp);
        if (d)
            g_hTexture.Add(TextureKey("Texture2D", d->Format, d->Usage, d->BindFlags, d->CPUAccessFlags,
                                      d->MiscFlags, d->MipLevels, d->ArraySize, d->SampleDesc.Count,
                                      d->SampleDesc.Quality, init != nullptr) +
                               ResultTail(hr, pp),
                           d->Width, d->Height);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateTexture3D(const D3D11_TEXTURE3D_DESC* d, const D3D11_SUBRESOURCE_DATA* init,
                                              ID3D11Texture3D** pp) override {
        Hit(D_CreateTexture3D);
        const HRESULT hr = r0_->CreateTexture3D(d, init, pp);
        if (d)
            g_hTexture.Add(TextureKey("Texture3D", d->Format, d->Usage, d->BindFlags, d->CPUAccessFlags,
                                      d->MiscFlags, d->MipLevels, d->Depth, 1, 0, init != nullptr) +
                               ResultTail(hr, pp),
                           d->Width, d->Height);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateTexture2D1(const D3D11_TEXTURE2D_DESC1* d, const D3D11_SUBRESOURCE_DATA* init,
                                               ID3D11Texture2D1** pp) override {
        Hit(D_CreateTexture2D1);
        const HRESULT hr = r3_->CreateTexture2D1(d, init, pp);
        if (d)
            g_hTexture.Add(TextureKey("Texture2D1", d->Format, d->Usage, d->BindFlags, d->CPUAccessFlags,
                                      d->MiscFlags, d->MipLevels, d->ArraySize, d->SampleDesc.Count,
                                      d->SampleDesc.Quality, init != nullptr) +
                               ResultTail(hr, pp),
                           d->Width, d->Height);
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateTexture3D1(const D3D11_TEXTURE3D_DESC1* d, const D3D11_SUBRESOURCE_DATA* init,
                                               ID3D11Texture3D1** pp) override {
        Hit(D_CreateTexture3D1);
        const HRESULT hr = r3_->CreateTexture3D1(d, init, pp);
        if (d)
            g_hTexture.Add(TextureKey("Texture3D1", d->Format, d->Usage, d->BindFlags, d->CPUAccessFlags,
                                      d->MiscFlags, d->MipLevels, d->Depth, 1, 0, init != nullptr) +
                               ResultTail(hr, pp),
                           d->Width, d->Height);
        return hr;
    }

    // ---- views ----
    HRESULT STDMETHODCALLTYPE CreateShaderResourceView(ID3D11Resource* res, const D3D11_SHADER_RESOURCE_VIEW_DESC* d,
                                                       ID3D11ShaderResourceView** pp) override {
        Hit(D_CreateShaderResourceView);
        const HRESULT hr = r0_->CreateShaderResourceView(res, d, pp);
        g_hView.Add(ViewKey("SRV", res, d != nullptr, d ? d->Format : 0, d ? d->ViewDimension : 0, kSrvDims,
                            d && d->ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX ? d->BufferEx.Flags : 0) +
                    ResultTail(hr, pp));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateUnorderedAccessView(ID3D11Resource* res, const D3D11_UNORDERED_ACCESS_VIEW_DESC* d,
                                                        ID3D11UnorderedAccessView** pp) override {
        Hit(D_CreateUnorderedAccessView);
        const HRESULT hr = r0_->CreateUnorderedAccessView(res, d, pp);
        g_hView.Add(ViewKey("UAV", res, d != nullptr, d ? d->Format : 0, d ? d->ViewDimension : 0, kUavDims,
                            d && d->ViewDimension == D3D11_UAV_DIMENSION_BUFFER ? d->Buffer.Flags : 0) +
                    ResultTail(hr, pp));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateRenderTargetView(ID3D11Resource* res, const D3D11_RENDER_TARGET_VIEW_DESC* d,
                                                     ID3D11RenderTargetView** pp) override {
        Hit(D_CreateRenderTargetView);
        const HRESULT hr = r0_->CreateRenderTargetView(res, d, pp);
        g_hView.Add(ViewKey("RTV", res, d != nullptr, d ? d->Format : 0, d ? d->ViewDimension : 0, kRtvDims, 0) +
                    ResultTail(hr, pp));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateDepthStencilView(ID3D11Resource* res, const D3D11_DEPTH_STENCIL_VIEW_DESC* d,
                                                     ID3D11DepthStencilView** pp) override {
        Hit(D_CreateDepthStencilView);
        const HRESULT hr = r0_->CreateDepthStencilView(res, d, pp);
        g_hView.Add(ViewKey("DSV", res, d != nullptr, d ? d->Format : 0, d ? d->ViewDimension : 0, kDsvDims,
                            d ? d->Flags : 0) +
                    ResultTail(hr, pp));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateShaderResourceView1(ID3D11Resource* res, const D3D11_SHADER_RESOURCE_VIEW_DESC1* d,
                                                        ID3D11ShaderResourceView1** pp) override {
        Hit(D_CreateShaderResourceView1);
        const HRESULT hr = r3_->CreateShaderResourceView1(res, d, pp);
        g_hView.Add(ViewKey("SRV1", res, d != nullptr, d ? d->Format : 0, d ? d->ViewDimension : 0, kSrvDims,
                            d && d->ViewDimension == D3D11_SRV_DIMENSION_BUFFEREX ? d->BufferEx.Flags : 0) +
                    ResultTail(hr, pp));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateUnorderedAccessView1(ID3D11Resource* res, const D3D11_UNORDERED_ACCESS_VIEW_DESC1* d,
                                                         ID3D11UnorderedAccessView1** pp) override {
        Hit(D_CreateUnorderedAccessView1);
        const HRESULT hr = r3_->CreateUnorderedAccessView1(res, d, pp);
        g_hView.Add(ViewKey("UAV1", res, d != nullptr, d ? d->Format : 0, d ? d->ViewDimension : 0, kUavDims,
                            d && d->ViewDimension == D3D11_UAV_DIMENSION_BUFFER ? d->Buffer.Flags : 0) +
                    ResultTail(hr, pp));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateRenderTargetView1(ID3D11Resource* res, const D3D11_RENDER_TARGET_VIEW_DESC1* d,
                                                      ID3D11RenderTargetView1** pp) override {
        Hit(D_CreateRenderTargetView1);
        const HRESULT hr = r3_->CreateRenderTargetView1(res, d, pp);
        g_hView.Add(ViewKey("RTV1", res, d != nullptr, d ? d->Format : 0, d ? d->ViewDimension : 0, kRtvDims, 0) +
                    ResultTail(hr, pp));
        return hr;
    }

    // ---- shaders / input layouts ----
    HRESULT STDMETHODCALLTYPE CreateInputLayout(const D3D11_INPUT_ELEMENT_DESC* e, UINT n, const void* code,
                                                SIZE_T len, ID3D11InputLayout** pp) override {
        Hit(D_CreateInputLayout);
        const HRESULT hr = r0_->CreateInputLayout(e, n, code, len, pp);
        g_hInputLayout.Add(InputLayoutKey(e, n) + ResultTail(hr, pp));
        return hr;
    }
#define TRACE11_SHADER(name, T) \
    HRESULT STDMETHODCALLTYPE name(const void* code, SIZE_T len, ID3D11ClassLinkage* linkage, T** pp) override { \
        Hit(D_##name); \
        const HRESULT hr = r0_->name(code, len, linkage, pp); \
        g_hShader.Add(Fmt(#name " linkage=%s%s", linkage ? "yes" : "no", ResultTail(hr, pp).c_str()), len); \
        return hr; \
    }
    TRACE11_SHADER(CreateVertexShader, ID3D11VertexShader)
    TRACE11_SHADER(CreateGeometryShader, ID3D11GeometryShader)
    TRACE11_SHADER(CreatePixelShader, ID3D11PixelShader)
    TRACE11_SHADER(CreateHullShader, ID3D11HullShader)
    TRACE11_SHADER(CreateDomainShader, ID3D11DomainShader)
    TRACE11_SHADER(CreateComputeShader, ID3D11ComputeShader)
#undef TRACE11_SHADER
    HRESULT STDMETHODCALLTYPE CreateGeometryShaderWithStreamOutput(
        const void* code, SIZE_T len, const D3D11_SO_DECLARATION_ENTRY* so, UINT numEntries, const UINT* strides,
        UINT numStrides, UINT rasterizedStream, ID3D11ClassLinkage* linkage, ID3D11GeometryShader** pp) override {
        Hit(D_CreateGeometryShaderWithStreamOutput);
        const HRESULT hr = r0_->CreateGeometryShaderWithStreamOutput(code, len, so, numEntries, strides, numStrides,
                                                                     rasterizedStream, linkage, pp);
        g_hShader.Add(Fmt("CreateGeometryShaderWithStreamOutput entries=%u strides=%u linkage=%s%s", numEntries,
                          numStrides, linkage ? "yes" : "no", ResultTail(hr, pp).c_str()),
                      len);
        return hr;
    }
    TRACE11_D(r0_, HRESULT, CreateClassLinkage, (ID3D11ClassLinkage** pp), (pp))

    // ---- state objects ----
    HRESULT STDMETHODCALLTYPE CreateBlendState(const D3D11_BLEND_DESC* d, ID3D11BlendState** pp) override {
        Hit(D_CreateBlendState);
        const HRESULT hr = r0_->CreateBlendState(d, pp);
        if (d) g_hBlend.Add(BlendKey(*d) + ResultTail(hr, pp));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateBlendState1(const D3D11_BLEND_DESC1* d, ID3D11BlendState1** pp) override {
        Hit(D_CreateBlendState1);
        const HRESULT hr = r1_->CreateBlendState1(d, pp);
        if (d) g_hBlend.Add(BlendKey1(*d) + ResultTail(hr, pp));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateDepthStencilState(const D3D11_DEPTH_STENCIL_DESC* d,
                                                      ID3D11DepthStencilState** pp) override {
        Hit(D_CreateDepthStencilState);
        const HRESULT hr = r0_->CreateDepthStencilState(d, pp);
        if (d) g_hDepthStencil.Add(DepthStencilKey(*d) + ResultTail(hr, pp));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateRasterizerState(const D3D11_RASTERIZER_DESC* d,
                                                    ID3D11RasterizerState** pp) override {
        Hit(D_CreateRasterizerState);
        const HRESULT hr = r0_->CreateRasterizerState(d, pp);
        if (d) g_hRasterizer.Add(RasterizerKey(*d) + ResultTail(hr, pp));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateRasterizerState1(const D3D11_RASTERIZER_DESC1* d,
                                                     ID3D11RasterizerState1** pp) override {
        Hit(D_CreateRasterizerState1);
        const HRESULT hr = r1_->CreateRasterizerState1(d, pp);
        if (d) g_hRasterizer.Add("[v1] " + RasterizerKey(*d) + Fmt(" forcedSamples=%u", d->ForcedSampleCount) +
                                 ResultTail(hr, pp));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateRasterizerState2(const D3D11_RASTERIZER_DESC2* d,
                                                     ID3D11RasterizerState2** pp) override {
        Hit(D_CreateRasterizerState2);
        const HRESULT hr = r3_->CreateRasterizerState2(d, pp);
        if (d) g_hRasterizer.Add("[v2] " + RasterizerKey(*d) +
                                 Fmt(" forcedSamples=%u conservative=%d", d->ForcedSampleCount,
                                     static_cast<int>(d->ConservativeRaster)) +
                                 ResultTail(hr, pp));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateSamplerState(const D3D11_SAMPLER_DESC* d, ID3D11SamplerState** pp) override {
        Hit(D_CreateSamplerState);
        const HRESULT hr = r0_->CreateSamplerState(d, pp);
        if (d) g_hSampler.Add(SamplerKey(*d) + ResultTail(hr, pp));
        return hr;
    }

    // ---- queries ----
    HRESULT STDMETHODCALLTYPE CreateQuery(const D3D11_QUERY_DESC* d, ID3D11Query** pp) override {
        Hit(D_CreateQuery);
        const HRESULT hr = r0_->CreateQuery(d, pp);
        if (d) g_hQuery.Add(Fmt("CreateQuery type=%s misc=0x%x%s", EnumName(kQueryNames, d->Query).c_str(),
                                d->MiscFlags, ResultTail(hr, pp).c_str()));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateQuery1(const D3D11_QUERY_DESC1* d, ID3D11Query1** pp) override {
        Hit(D_CreateQuery1);
        const HRESULT hr = r3_->CreateQuery1(d, pp);
        if (d) g_hQuery.Add(Fmt("CreateQuery1 type=%s misc=0x%x ctxType=%d%s", EnumName(kQueryNames, d->Query).c_str(),
                                d->MiscFlags, static_cast<int>(d->ContextType), ResultTail(hr, pp).c_str()));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreatePredicate(const D3D11_QUERY_DESC* d, ID3D11Predicate** pp) override {
        Hit(D_CreatePredicate);
        const HRESULT hr = r0_->CreatePredicate(d, pp);
        if (d) g_hQuery.Add(Fmt("CreatePredicate type=%s misc=0x%x%s", EnumName(kQueryNames, d->Query).c_str(),
                                d->MiscFlags, ResultTail(hr, pp).c_str()));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CreateCounter(const D3D11_COUNTER_DESC* d, ID3D11Counter** pp) override {
        Hit(D_CreateCounter);
        const HRESULT hr = r0_->CreateCounter(d, pp);
        if (d) g_hQuery.Add(Fmt("CreateCounter counter=%d misc=0x%x%s", static_cast<int>(d->Counter), d->MiscFlags,
                                ResultTail(hr, pp).c_str()));
        return hr;
    }

    // ---- contexts (defined after ContextProxy) ----
    inline HRESULT STDMETHODCALLTYPE CreateDeferredContext(UINT flags, ID3D11DeviceContext** pp) override;
    inline HRESULT STDMETHODCALLTYPE CreateDeferredContext1(UINT flags, ID3D11DeviceContext1** pp) override;
    inline HRESULT STDMETHODCALLTYPE CreateDeferredContext2(UINT flags, ID3D11DeviceContext2** pp) override;
    inline HRESULT STDMETHODCALLTYPE CreateDeferredContext3(UINT flags, ID3D11DeviceContext3** pp) override;
    inline void STDMETHODCALLTYPE GetImmediateContext(ID3D11DeviceContext** pp) override;
    inline void STDMETHODCALLTYPE GetImmediateContext1(ID3D11DeviceContext1** pp) override;
    inline void STDMETHODCALLTYPE GetImmediateContext2(ID3D11DeviceContext2** pp) override;
    inline void STDMETHODCALLTYPE GetImmediateContext3(ID3D11DeviceContext3** pp) override;

    // ---- capability checks ----
    HRESULT STDMETHODCALLTYPE CheckFormatSupport(DXGI_FORMAT f, UINT* support) override {
        Hit(D_CheckFormatSupport);
        const HRESULT hr = r0_->CheckFormatSupport(f, support);
        g_hFormatSupport.Add(Fmt("CheckFormatSupport %s -> 0x%08x%s", FormatName(f).c_str(),
                                 support && SUCCEEDED(hr) ? *support : 0u, ResultTail(hr, support).c_str()));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CheckMultisampleQualityLevels(DXGI_FORMAT f, UINT samples, UINT* levels) override {
        Hit(D_CheckMultisampleQualityLevels);
        const HRESULT hr = r0_->CheckMultisampleQualityLevels(f, samples, levels);
        g_hFormatSupport.Add(Fmt("CheckMultisampleQualityLevels %s samples=%u -> levels=%u%s", FormatName(f).c_str(),
                                 samples, levels && SUCCEEDED(hr) ? *levels : 0u, ResultTail(hr, levels).c_str()));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CheckMultisampleQualityLevels1(DXGI_FORMAT f, UINT samples, UINT flags,
                                                             UINT* levels) override {
        Hit(D_CheckMultisampleQualityLevels1);
        const HRESULT hr = r2_->CheckMultisampleQualityLevels1(f, samples, flags, levels);
        g_hFormatSupport.Add(Fmt("CheckMultisampleQualityLevels1 %s samples=%u flags=0x%x -> levels=%u%s",
                                 FormatName(f).c_str(), samples, flags, levels && SUCCEEDED(hr) ? *levels : 0u,
                                 ResultTail(hr, levels).c_str()));
        return hr;
    }
    HRESULT STDMETHODCALLTYPE CheckFeatureSupport(D3D11_FEATURE feature, void* data, UINT size) override {
        Hit(D_CheckFeatureSupport);
        const HRESULT hr = r0_->CheckFeatureSupport(feature, data, size);
        std::string key = Fmt("feature=%s size=%u", EnumName(kFeatureNames, static_cast<UINT>(feature)).c_str(), size);
        if ((feature == D3D11_FEATURE_FORMAT_SUPPORT || feature == D3D11_FEATURE_FORMAT_SUPPORT2) && data &&
            size >= sizeof(DXGI_FORMAT))
            key += " fmt=" + FormatName(static_cast<UINT>(*static_cast<const DXGI_FORMAT*>(data)));
        g_hFeature.Add(key + ResultTail(hr, data));
        return hr;
    }

    // ---- plain forwarding ----
    TRACE11_D(r0_, HRESULT, OpenSharedResource, (HANDLE h, REFIID riid, void** pp), (h, riid, pp))
    TRACE11_D(r0_, void, CheckCounterInfo, (D3D11_COUNTER_INFO* info), (info))
    TRACE11_D(r0_, HRESULT, CheckCounter,
              (const D3D11_COUNTER_DESC* d, D3D11_COUNTER_TYPE* type, UINT* active, LPSTR name, UINT* nameLen,
               LPSTR units, UINT* unitsLen, LPSTR desc, UINT* descLen),
              (d, type, active, name, nameLen, units, unitsLen, desc, descLen))
    TRACE11_D(r0_, HRESULT, GetPrivateData, (REFGUID guid, UINT* size, void* data), (guid, size, data))
    TRACE11_D(r0_, HRESULT, SetPrivateData, (REFGUID guid, UINT size, const void* data), (guid, size, data))
    TRACE11_D(r0_, HRESULT, SetPrivateDataInterface, (REFGUID guid, const IUnknown* data), (guid, data))
    TRACE11_D(r0_, D3D_FEATURE_LEVEL, GetFeatureLevel, (), ())
    TRACE11_D(r0_, UINT, GetCreationFlags, (), ())
    TRACE11_D(r0_, HRESULT, GetDeviceRemovedReason, (), ())
    TRACE11_D(r0_, HRESULT, SetExceptionMode, (UINT flags), (flags))
    TRACE11_D(r0_, UINT, GetExceptionMode, (), ())
    // ID3D11Device1
    TRACE11_D(r1_, HRESULT, CreateDeviceContextState,
              (UINT flags, const D3D_FEATURE_LEVEL* levels, UINT numLevels, UINT sdk, REFIID emulated,
               D3D_FEATURE_LEVEL* chosen, ID3DDeviceContextState** pp),
              (flags, levels, numLevels, sdk, emulated, chosen, pp))
    TRACE11_D(r1_, HRESULT, OpenSharedResource1, (HANDLE h, REFIID riid, void** pp), (h, riid, pp))
    TRACE11_D(r1_, HRESULT, OpenSharedResourceByName, (LPCWSTR name, DWORD access, REFIID riid, void** pp),
              (name, access, riid, pp))
    // ID3D11Device2
    TRACE11_D(r2_, void, GetResourceTiling,
              (ID3D11Resource* res, UINT* numTiles, D3D11_PACKED_MIP_DESC* packed, D3D11_TILE_SHAPE* shape,
               UINT* numTilings, UINT first, D3D11_SUBRESOURCE_TILING* tilings),
              (res, numTiles, packed, shape, numTilings, first, tilings))
    // ID3D11Device3
    TRACE11_D(r3_, void, WriteToSubresource,
              (ID3D11Resource* dst, UINT sub, const D3D11_BOX* box, const void* data, UINT rowPitch, UINT depthPitch),
              (dst, sub, box, data, rowPitch, depthPitch))
    TRACE11_D(r3_, void, ReadFromSubresource,
              (void* data, UINT rowPitch, UINT depthPitch, ID3D11Resource* src, UINT sub, const D3D11_BOX* box),
              (data, rowPitch, depthPitch, src, sub, box))
    // ID3D11Device4 / 5
    TRACE11_D(r4_, HRESULT, RegisterDeviceRemovedEvent, (HANDLE h, DWORD* cookie), (h, cookie))
    TRACE11_D(r4_, void, UnregisterDeviceRemoved, (DWORD cookie), (cookie))
    TRACE11_D(r5_, HRESULT, OpenSharedFence, (HANDLE h, REFIID riid, void** pp), (h, riid, pp))
    TRACE11_D(r5_, HRESULT, CreateFence, (UINT64 initial, D3D11_FENCE_FLAG flags, REFIID riid, void** pp),
              (initial, flags, riid, pp))
};

// ---------------------------------------------------------------------------------------------
// Context proxy (immediate and deferred)
// ---------------------------------------------------------------------------------------------
#define TRACE11_C(r, ret, name, params, args) \
    ret STDMETHODCALLTYPE name params override { Hit(C_##name); return r->name args; }

#define TRACE11_DRAW(id, name, params, args) \
    void STDMETHODCALLTYPE name params override { \
        Hit(C_##name); \
        g_drawHist.Add(static_cast<uint64_t>(kind_) | (id << 1) | (static_cast<uint64_t>(topo_) << 4)); \
        r0_->name args; \
    }

// All per-stage methods: Set/Get ShaderResources, Samplers, ConstantBuffers(1), Shader.
#define TRACE11_STAGE(P, ST, ShaderT) \
    void STDMETHODCALLTYPE P##SetShaderResources(UINT s, UINT n, ID3D11ShaderResourceView* const* p) override { \
        Hit(C_##P##SetShaderResources); Slots(kind_, ST * 3 + 0, s, n, p); r0_->P##SetShaderResources(s, n, p); } \
    void STDMETHODCALLTYPE P##SetSamplers(UINT s, UINT n, ID3D11SamplerState* const* p) override { \
        Hit(C_##P##SetSamplers); Slots(kind_, ST * 3 + 1, s, n, p); r0_->P##SetSamplers(s, n, p); } \
    void STDMETHODCALLTYPE P##SetConstantBuffers(UINT s, UINT n, ID3D11Buffer* const* p) override { \
        Hit(C_##P##SetConstantBuffers); Slots(kind_, ST * 3 + 2, s, n, p); r0_->P##SetConstantBuffers(s, n, p); } \
    void STDMETHODCALLTYPE P##SetConstantBuffers1(UINT s, UINT n, ID3D11Buffer* const* p, const UINT* first, \
                                                  const UINT* num) override { \
        Hit(C_##P##SetConstantBuffers1); Slots(kind_, ST * 3 + 2, s, n, p); \
        r1_->P##SetConstantBuffers1(s, n, p, first, num); } \
    void STDMETHODCALLTYPE P##SetShader(ShaderT* sh, ID3D11ClassInstance* const* ci, UINT nci) override { \
        Hit(C_##P##SetShader); ShaderSet(kind_, ST, sh != nullptr, ci != nullptr && nci != 0); \
        r0_->P##SetShader(sh, ci, nci); } \
    void STDMETHODCALLTYPE P##GetShaderResources(UINT s, UINT n, ID3D11ShaderResourceView** p) override { \
        Hit(C_##P##GetShaderResources); r0_->P##GetShaderResources(s, n, p); } \
    void STDMETHODCALLTYPE P##GetSamplers(UINT s, UINT n, ID3D11SamplerState** p) override { \
        Hit(C_##P##GetSamplers); r0_->P##GetSamplers(s, n, p); } \
    void STDMETHODCALLTYPE P##GetConstantBuffers(UINT s, UINT n, ID3D11Buffer** p) override { \
        Hit(C_##P##GetConstantBuffers); r0_->P##GetConstantBuffers(s, n, p); } \
    void STDMETHODCALLTYPE P##GetConstantBuffers1(UINT s, UINT n, ID3D11Buffer** p, UINT* first, \
                                                  UINT* num) override { \
        Hit(C_##P##GetConstantBuffers1); r1_->P##GetConstantBuffers1(s, n, p, first, num); } \
    void STDMETHODCALLTYPE P##GetShader(ShaderT** sh, ID3D11ClassInstance** ci, UINT* nci) override { \
        Hit(C_##P##GetShader); r0_->P##GetShader(sh, ci, nci); }

class ContextProxy final : public ID3D11DeviceContext4 {
public:
    DeviceProxy* const dev_;
    ID3D11DeviceContext* r0_;
    ID3D11DeviceContext1* r1_ = nullptr;
    ID3D11DeviceContext2* r2_ = nullptr;
    ID3D11DeviceContext3* r3_ = nullptr;
    ID3D11DeviceContext4* r4_ = nullptr;
    const int kind_;                 // 0 = immediate, 1 = deferred
    std::atomic<ULONG> refs_;
    UINT topo_ = 0;                  // primitive topology last set through this proxy

    // Takes over the caller's reference to 'real'. An immediate proxy is owned by the device
    // proxy (each of its references keeps the device proxy alive); a deferred proxy owns itself.
    ContextProxy(DeviceProxy* dev, ID3D11DeviceContext* real, bool immediate, ULONG initialRefs)
        : dev_(dev), r0_(real), kind_(immediate ? 0 : 1), refs_(initialRefs) {
        real->QueryInterface(__uuidof(ID3D11DeviceContext1), reinterpret_cast<void**>(&r1_));
        real->QueryInterface(__uuidof(ID3D11DeviceContext2), reinterpret_cast<void**>(&r2_));
        real->QueryInterface(__uuidof(ID3D11DeviceContext3), reinterpret_cast<void**>(&r3_));
        real->QueryInterface(__uuidof(ID3D11DeviceContext4), reinterpret_cast<void**>(&r4_));
        if (immediate) {
            for (ULONG i = 0; i < initialRefs; ++i) dev_->LifeAdd();
        } else {
            dev_->LifeAdd();
        }
    }
    ~ContextProxy() {
        if (r4_) r4_->Release();
        if (r3_) r3_->Release();
        if (r2_) r2_->Release();
        if (r1_) r1_->Release();
        r0_->Release();
    }

    void Hit(int id) const noexcept {
        g_ctx[kind_][id].fetch_add(1, std::memory_order_relaxed);
        g_threads[1 + kind_].Add(GetCurrentThreadId());
    }
    ULONG Ref() noexcept {
        if (kind_ == 0) dev_->LifeAdd();
        return refs_.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    ULONG Unref() noexcept {
        const ULONG r = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (kind_ == 0) {
            dev_->LifeRelease();   // may destroy the device proxy and this object with it
        } else if (r == 0) {
            DeviceProxy* dev = dev_;
            delete this;
            dev->LifeRelease();
        }
        return r;
    }

    // ---- IUnknown ----
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualGUID(riid, kIID_ContextProxy)) {
            Ref();
            *ppv = this;
            return S_OK;
        }
        Hit(C_QueryInterface);
        int how = 1;
        HRESULT hr;
        const bool mine = IsEqualGUID(riid, __uuidof(IUnknown)) || IsEqualGUID(riid, __uuidof(ID3D11DeviceChild)) ||
                          IsEqualGUID(riid, __uuidof(ID3D11DeviceContext));
        const bool v1 = IsEqualGUID(riid, __uuidof(ID3D11DeviceContext1)),
                   v2 = IsEqualGUID(riid, __uuidof(ID3D11DeviceContext2)),
                   v3 = IsEqualGUID(riid, __uuidof(ID3D11DeviceContext3)),
                   v4 = IsEqualGUID(riid, __uuidof(ID3D11DeviceContext4));
        if (mine || v1 || v2 || v3 || v4) {
            const bool supported = mine || (v1 && r1_) || (v2 && r2_) || (v3 && r3_) || (v4 && r4_);
            if (supported) {
                Ref();
                *ppv = static_cast<ID3D11DeviceContext4*>(this);
                hr = S_OK;
                how = 0;
            } else {
                *ppv = nullptr;
                hr = E_NOINTERFACE;
                how = 2;
            }
        } else {
            hr = r0_->QueryInterface(riid, ppv);
        }
        g_qi[1].Add(riid, hr, how);
        return hr;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { Hit(C_AddRef); return Ref(); }
    ULONG STDMETHODCALLTYPE Release() override { Hit(C_Release); return Unref(); }

    // ---- ID3D11DeviceChild ----
    void STDMETHODCALLTYPE GetDevice(ID3D11Device** pp) override {
        Hit(C_GetDevice);
        if (!pp) return;
        dev_->Ref();
        *pp = dev_;
    }
    TRACE11_C(r0_, HRESULT, GetPrivateData, (REFGUID guid, UINT* size, void* data), (guid, size, data))
    TRACE11_C(r0_, HRESULT, SetPrivateData, (REFGUID guid, UINT size, const void* data), (guid, size, data))
    TRACE11_C(r0_, HRESULT, SetPrivateDataInterface, (REFGUID guid, const IUnknown* data), (guid, data))

    // ---- shader stages ----
    TRACE11_STAGE(VS, 0, ID3D11VertexShader)
    TRACE11_STAGE(PS, 1, ID3D11PixelShader)
    TRACE11_STAGE(GS, 2, ID3D11GeometryShader)
    TRACE11_STAGE(HS, 3, ID3D11HullShader)
    TRACE11_STAGE(DS, 4, ID3D11DomainShader)
    TRACE11_STAGE(CS, 5, ID3D11ComputeShader)

    // ---- draws ----
    TRACE11_DRAW(0ull, Draw, (UINT count, UINT start), (count, start))
    TRACE11_DRAW(1ull, DrawIndexed, (UINT count, UINT start, INT base), (count, start, base))
    TRACE11_DRAW(2ull, DrawInstanced, (UINT count, UINT instances, UINT start, UINT startInstance),
                 (count, instances, start, startInstance))
    TRACE11_DRAW(3ull, DrawIndexedInstanced, (UINT count, UINT instances, UINT start, INT base, UINT startInstance),
                 (count, instances, start, base, startInstance))
    TRACE11_DRAW(4ull, DrawAuto, (), ())
    TRACE11_DRAW(5ull, DrawInstancedIndirect, (ID3D11Buffer* args, UINT offset), (args, offset))
    TRACE11_DRAW(6ull, DrawIndexedInstancedIndirect, (ID3D11Buffer* args, UINT offset), (args, offset))
    TRACE11_C(r0_, void, Dispatch, (UINT x, UINT y, UINT z), (x, y, z))
    TRACE11_C(r0_, void, DispatchIndirect, (ID3D11Buffer* args, UINT offset), (args, offset))

    // ---- Map / Unmap ----
    HRESULT STDMETHODCALLTYPE Map(ID3D11Resource* res, UINT sub, D3D11_MAP type, UINT flags,
                                  D3D11_MAPPED_SUBRESOURCE* mapped) override {
        Hit(C_Map);
        const HRESULT hr = r0_->Map(res, sub, type, flags, mapped);
        const ResInfo i = Info(res);
        g_mapHist.Add(static_cast<uint64_t>(kind_) | (static_cast<uint64_t>(i.dim & 7) << 1) |
                      (static_cast<uint64_t>(i.usage & 3) << 4) |
                      (static_cast<uint64_t>(static_cast<UINT>(type) & 7) << 6) |
                      (static_cast<uint64_t>((flags & D3D11_MAP_FLAG_DO_NOT_WAIT) ? 1 : 0) << 9) |
                      (static_cast<uint64_t>((flags & ~static_cast<UINT>(D3D11_MAP_FLAG_DO_NOT_WAIT)) ? 1 : 0) << 10) |
                      (static_cast<uint64_t>(sub ? 1 : 0) << 11) |
                      (static_cast<uint64_t>(i.bind & 0x3FF) << 12) |
                      (static_cast<uint64_t>(FAILED(hr) ? 1 : 0) << 22));
        return hr;
    }
    TRACE11_C(r0_, void, Unmap, (ID3D11Resource* res, UINT sub), (res, sub))

    // ---- input assembler ----
    TRACE11_C(r0_, void, IASetInputLayout, (ID3D11InputLayout* layout), (layout))
    void STDMETHODCALLTYPE IASetVertexBuffers(UINT s, UINT n, ID3D11Buffer* const* p, const UINT* strides,
                                              const UINT* offsets) override {
        Hit(C_IASetVertexBuffers);
        Slots(kind_, SL_IAVB, s, n, p);
        r0_->IASetVertexBuffers(s, n, p, strides, offsets);
    }
    TRACE11_C(r0_, void, IASetIndexBuffer, (ID3D11Buffer* buffer, DXGI_FORMAT format, UINT offset),
              (buffer, format, offset))
    void STDMETHODCALLTYPE IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY topology) override {
        Hit(C_IASetPrimitiveTopology);
        topo_ = static_cast<UINT>(topology) & 0x7F;
        r0_->IASetPrimitiveTopology(topology);
    }
    TRACE11_C(r0_, void, IAGetInputLayout, (ID3D11InputLayout** layout), (layout))
    TRACE11_C(r0_, void, IAGetVertexBuffers, (UINT s, UINT n, ID3D11Buffer** p, UINT* strides, UINT* offsets),
              (s, n, p, strides, offsets))
    TRACE11_C(r0_, void, IAGetIndexBuffer, (ID3D11Buffer** buffer, DXGI_FORMAT* format, UINT* offset),
              (buffer, format, offset))
    TRACE11_C(r0_, void, IAGetPrimitiveTopology, (D3D11_PRIMITIVE_TOPOLOGY* topology), (topology))

    // ---- queries / predication ----
    TRACE11_C(r0_, void, Begin, (ID3D11Asynchronous* async), (async))
    TRACE11_C(r0_, void, End, (ID3D11Asynchronous* async), (async))
    TRACE11_C(r0_, HRESULT, GetData, (ID3D11Asynchronous* async, void* data, UINT size, UINT flags),
              (async, data, size, flags))
    TRACE11_C(r0_, void, SetPredication, (ID3D11Predicate* predicate, BOOL value), (predicate, value))
    TRACE11_C(r0_, void, GetPredication, (ID3D11Predicate** predicate, BOOL* value), (predicate, value))

    // ---- output merger ----
    void STDMETHODCALLTYPE OMSetRenderTargets(UINT n, ID3D11RenderTargetView* const* rtvs,
                                              ID3D11DepthStencilView* dsv) override {
        Hit(C_OMSetRenderTargets);
        CountOM(0, n, rtvs, dsv, 0, 0);
        r0_->OMSetRenderTargets(n, rtvs, dsv);
    }
    void STDMETHODCALLTYPE OMSetRenderTargetsAndUnorderedAccessViews(
        UINT n, ID3D11RenderTargetView* const* rtvs, ID3D11DepthStencilView* dsv, UINT uavStart, UINT numUavs,
        ID3D11UnorderedAccessView* const* uavs, const UINT* initialCounts) override {
        Hit(C_OMSetRenderTargetsAndUnorderedAccessViews);
        CountOM(1, n, rtvs, dsv, uavStart, numUavs);
        r0_->OMSetRenderTargetsAndUnorderedAccessViews(n, rtvs, dsv, uavStart, numUavs, uavs, initialCounts);
    }
    void CountOM(uint64_t variant, UINT n, ID3D11RenderTargetView* const* rtvs, ID3D11DepthStencilView* dsv,
                 UINT uavStart, UINT numUavs) const noexcept {
        // 31 encodes D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL / D3D11_KEEP_UNORDERED_ACCESS_VIEWS
        const bool keepRT = n == 0xFFFFFFFFu;
        uint64_t nonNull = 0;
        if (!keepRT && rtvs)
            for (UINT i = 0; i < n && i < 8; ++i)
                if (rtvs[i]) ++nonNull;
        const uint64_t nr = keepRT ? 31u : (n > 30 ? 30u : n);
        const uint64_t nu = numUavs == 0xFFFFFFFFu ? 31u : (numUavs > 30 ? 30u : numUavs);
        g_omHist.Add(static_cast<uint64_t>(kind_) | (variant << 1) | (nr << 2) | (nonNull << 7) |
                     (static_cast<uint64_t>(dsv ? 1 : 0) << 11) | (nu << 12) |
                     (static_cast<uint64_t>(uavStart & 0xF) << 17));
    }
    TRACE11_C(r0_, void, OMSetBlendState, (ID3D11BlendState* state, const FLOAT factor[4], UINT mask),
              (state, factor, mask))
    TRACE11_C(r0_, void, OMSetDepthStencilState, (ID3D11DepthStencilState* state, UINT ref), (state, ref))
    TRACE11_C(r0_, void, OMGetRenderTargets, (UINT n, ID3D11RenderTargetView** rtvs, ID3D11DepthStencilView** dsv),
              (n, rtvs, dsv))
    TRACE11_C(r0_, void, OMGetRenderTargetsAndUnorderedAccessViews,
              (UINT n, ID3D11RenderTargetView** rtvs, ID3D11DepthStencilView** dsv, UINT uavStart, UINT numUavs,
               ID3D11UnorderedAccessView** uavs),
              (n, rtvs, dsv, uavStart, numUavs, uavs))
    TRACE11_C(r0_, void, OMGetBlendState, (ID3D11BlendState** state, FLOAT factor[4], UINT* mask),
              (state, factor, mask))
    TRACE11_C(r0_, void, OMGetDepthStencilState, (ID3D11DepthStencilState** state, UINT* ref), (state, ref))

    // ---- stream output / rasterizer ----
    void STDMETHODCALLTYPE SOSetTargets(UINT n, ID3D11Buffer* const* p, const UINT* offsets) override {
        Hit(C_SOSetTargets);
        Slots(kind_, SL_SOTARGET, 0, n, p);
        r0_->SOSetTargets(n, p, offsets);
    }
    TRACE11_C(r0_, void, SOGetTargets, (UINT n, ID3D11Buffer** p), (n, p))
    TRACE11_C(r0_, void, RSSetState, (ID3D11RasterizerState* state), (state))
    void STDMETHODCALLTYPE RSSetViewports(UINT n, const D3D11_VIEWPORT* viewports) override {
        Hit(C_RSSetViewports);
        SlotsPlain(kind_, SL_VIEWPORT, n);
        r0_->RSSetViewports(n, viewports);
    }
    void STDMETHODCALLTYPE RSSetScissorRects(UINT n, const D3D11_RECT* rects) override {
        Hit(C_RSSetScissorRects);
        SlotsPlain(kind_, SL_SCISSOR, n);
        r0_->RSSetScissorRects(n, rects);
    }
    TRACE11_C(r0_, void, RSGetState, (ID3D11RasterizerState** state), (state))
    TRACE11_C(r0_, void, RSGetViewports, (UINT* n, D3D11_VIEWPORT* viewports), (n, viewports))
    TRACE11_C(r0_, void, RSGetScissorRects, (UINT* n, D3D11_RECT* rects), (n, rects))

    // ---- copies / updates ----
    void STDMETHODCALLTYPE CopySubresourceRegion(ID3D11Resource* dst, UINT dstSub, UINT x, UINT y, UINT z,
                                                 ID3D11Resource* src, UINT srcSub, const D3D11_BOX* box) override {
        Hit(C_CopySubresourceRegion);
        CountCopy(kind_, OP_CopySubresourceRegion, dst, src, box != nullptr, 0);
        r0_->CopySubresourceRegion(dst, dstSub, x, y, z, src, srcSub, box);
    }
    void STDMETHODCALLTYPE CopySubresourceRegion1(ID3D11Resource* dst, UINT dstSub, UINT x, UINT y, UINT z,
                                                  ID3D11Resource* src, UINT srcSub, const D3D11_BOX* box,
                                                  UINT copyFlags) override {
        Hit(C_CopySubresourceRegion1);
        CountCopy(kind_, OP_CopySubresourceRegion1, dst, src, box != nullptr, 0);
        r1_->CopySubresourceRegion1(dst, dstSub, x, y, z, src, srcSub, box, copyFlags);
    }
    void STDMETHODCALLTYPE CopyResource(ID3D11Resource* dst, ID3D11Resource* src) override {
        Hit(C_CopyResource);
        CountCopy(kind_, OP_CopyResource, dst, src, false, 0);
        r0_->CopyResource(dst, src);
    }
    void STDMETHODCALLTYPE ResolveSubresource(ID3D11Resource* dst, UINT dstSub, ID3D11Resource* src, UINT srcSub,
                                              DXGI_FORMAT format) override {
        Hit(C_ResolveSubresource);
        CountCopy(kind_, OP_ResolveSubresource, dst, src, false, static_cast<UINT>(format));
        r0_->ResolveSubresource(dst, dstSub, src, srcSub, format);
    }
    void STDMETHODCALLTYPE GenerateMips(ID3D11ShaderResourceView* srv) override {
        Hit(C_GenerateMips);
        if (srv) {
            D3D11_SHADER_RESOURCE_VIEW_DESC vd;
            srv->GetDesc(&vd);
            ID3D11Resource* res = nullptr;
            srv->GetResource(&res);
            CountCopy(kind_, OP_GenerateMips, res, res, false, static_cast<UINT>(vd.Format));
            if (res) res->Release();
        }
        r0_->GenerateMips(srv);
    }
    void STDMETHODCALLTYPE UpdateSubresource(ID3D11Resource* dst, UINT sub, const D3D11_BOX* box, const void* data,
                                             UINT rowPitch, UINT depthPitch) override {
        Hit(C_UpdateSubresource);
        CountUpdate(kind_, false, dst, sub, box != nullptr, 0);
        r0_->UpdateSubresource(dst, sub, box, data, rowPitch, depthPitch);
    }
    void STDMETHODCALLTYPE UpdateSubresource1(ID3D11Resource* dst, UINT sub, const D3D11_BOX* box, const void* data,
                                              UINT rowPitch, UINT depthPitch, UINT copyFlags) override {
        Hit(C_UpdateSubresource1);
        CountUpdate(kind_, true, dst, sub, box != nullptr, copyFlags);
        r1_->UpdateSubresource1(dst, sub, box, data, rowPitch, depthPitch, copyFlags);
    }
    TRACE11_C(r0_, void, CopyStructureCount, (ID3D11Buffer* dst, UINT offset, ID3D11UnorderedAccessView* src),
              (dst, offset, src))

    // ---- clears / misc ----
    TRACE11_C(r0_, void, ClearRenderTargetView, (ID3D11RenderTargetView* rtv, const FLOAT color[4]), (rtv, color))
    TRACE11_C(r0_, void, ClearUnorderedAccessViewUint, (ID3D11UnorderedAccessView* uav, const UINT values[4]),
              (uav, values))
    TRACE11_C(r0_, void, ClearUnorderedAccessViewFloat, (ID3D11UnorderedAccessView* uav, const FLOAT values[4]),
              (uav, values))
    TRACE11_C(r0_, void, ClearDepthStencilView, (ID3D11DepthStencilView* dsv, UINT flags, FLOAT depth, UINT8 stencil),
              (dsv, flags, depth, stencil))
    TRACE11_C(r0_, void, SetResourceMinLOD, (ID3D11Resource* res, FLOAT lod), (res, lod))
    TRACE11_C(r0_, FLOAT, GetResourceMinLOD, (ID3D11Resource* res), (res))
    void STDMETHODCALLTYPE CSSetUnorderedAccessViews(UINT s, UINT n, ID3D11UnorderedAccessView* const* p,
                                                     const UINT* initialCounts) override {
        Hit(C_CSSetUnorderedAccessViews);
        Slots(kind_, SL_CSUAV, s, n, p);
        r0_->CSSetUnorderedAccessViews(s, n, p, initialCounts);
    }
    TRACE11_C(r0_, void, CSGetUnorderedAccessViews, (UINT s, UINT n, ID3D11UnorderedAccessView** p), (s, n, p))
    void STDMETHODCALLTYPE ClearState() override {
        Hit(C_ClearState);
        topo_ = 0;
        r0_->ClearState();
    }
    TRACE11_C(r0_, void, Flush, (), ())
    TRACE11_C(r0_, D3D11_DEVICE_CONTEXT_TYPE, GetType, (), ())
    TRACE11_C(r0_, UINT, GetContextFlags, (), ())

    // ---- command lists ----
    void STDMETHODCALLTYPE ExecuteCommandList(ID3D11CommandList* list, BOOL restore) override {
        Hit(C_ExecuteCommandList);
        g_cmdList[kind_][1][restore ? 1 : 0].fetch_add(1, std::memory_order_relaxed);
        if (!restore) topo_ = 0;   // context state is reset to defaults
        r0_->ExecuteCommandList(list, restore);
    }
    HRESULT STDMETHODCALLTYPE FinishCommandList(BOOL restore, ID3D11CommandList** list) override {
        Hit(C_FinishCommandList);
        g_cmdList[kind_][0][restore ? 1 : 0].fetch_add(1, std::memory_order_relaxed);
        if (!restore) topo_ = 0;
        return r0_->FinishCommandList(restore, list);
    }

    // ---- ID3D11DeviceContext1 ----
    TRACE11_C(r1_, void, DiscardResource, (ID3D11Resource* res), (res))
    TRACE11_C(r1_, void, DiscardView, (ID3D11View* view), (view))
    TRACE11_C(r1_, void, SwapDeviceContextState, (ID3DDeviceContextState* state, ID3DDeviceContextState** prev),
              (state, prev))
    TRACE11_C(r1_, void, ClearView, (ID3D11View* view, const FLOAT color[4], const D3D11_RECT* rects, UINT n),
              (view, color, rects, n))
    TRACE11_C(r1_, void, DiscardView1, (ID3D11View* view, const D3D11_RECT* rects, UINT n), (view, rects, n))

    // ---- ID3D11DeviceContext2 ----
    TRACE11_C(r2_, HRESULT, UpdateTileMappings,
              (ID3D11Resource* res, UINT numRegions, const D3D11_TILED_RESOURCE_COORDINATE* coords,
               const D3D11_TILE_REGION_SIZE* sizes, ID3D11Buffer* pool, UINT numRanges, const UINT* rangeFlags,
               const UINT* poolOffsets, const UINT* tileCounts, UINT flags),
              (res, numRegions, coords, sizes, pool, numRanges, rangeFlags, poolOffsets, tileCounts, flags))
    TRACE11_C(r2_, HRESULT, CopyTileMappings,
              (ID3D11Resource* dst, const D3D11_TILED_RESOURCE_COORDINATE* dstCoord, ID3D11Resource* src,
               const D3D11_TILED_RESOURCE_COORDINATE* srcCoord, const D3D11_TILE_REGION_SIZE* size, UINT flags),
              (dst, dstCoord, src, srcCoord, size, flags))
    TRACE11_C(r2_, void, CopyTiles,
              (ID3D11Resource* res, const D3D11_TILED_RESOURCE_COORDINATE* coord, const D3D11_TILE_REGION_SIZE* size,
               ID3D11Buffer* buffer, UINT64 offset, UINT flags),
              (res, coord, size, buffer, offset, flags))
    TRACE11_C(r2_, void, UpdateTiles,
              (ID3D11Resource* res, const D3D11_TILED_RESOURCE_COORDINATE* coord, const D3D11_TILE_REGION_SIZE* size,
               const void* data, UINT flags),
              (res, coord, size, data, flags))
    TRACE11_C(r2_, HRESULT, ResizeTilePool, (ID3D11Buffer* pool, UINT64 size), (pool, size))
    TRACE11_C(r2_, void, TiledResourceBarrier, (ID3D11DeviceChild* before, ID3D11DeviceChild* after), (before, after))
    TRACE11_C(r2_, BOOL, IsAnnotationEnabled, (), ())
    TRACE11_C(r2_, void, SetMarkerInt, (LPCWSTR label, INT data), (label, data))
    TRACE11_C(r2_, void, BeginEventInt, (LPCWSTR label, INT data), (label, data))
    TRACE11_C(r2_, void, EndEvent, (), ())

    // ---- ID3D11DeviceContext3 / 4 ----
    TRACE11_C(r3_, void, Flush1, (D3D11_CONTEXT_TYPE type, HANDLE event), (type, event))
    TRACE11_C(r3_, void, SetHardwareProtectionState, (BOOL enabled), (enabled))
    TRACE11_C(r3_, void, GetHardwareProtectionState, (BOOL* enabled), (enabled))
    TRACE11_C(r4_, HRESULT, Signal, (ID3D11Fence* fence, UINT64 value), (fence, value))
    TRACE11_C(r4_, HRESULT, Wait, (ID3D11Fence* fence, UINT64 value), (fence, value))
};

// ---------------------------------------------------------------------------------------------
// Device proxy: members that need the complete ContextProxy
// ---------------------------------------------------------------------------------------------
inline DeviceProxy::~DeviceProxy() {
    delete imm_;   // releases the real immediate context
    if (r5_) r5_->Release();
    if (r4_) r4_->Release();
    if (r3_) r3_->Release();
    if (r2_) r2_->Release();
    if (r1_) r1_->Release();
    r0_->Release();
}
inline ContextProxy* DeviceProxy::NewDeferred(ID3D11DeviceContext* real) {
    return new ContextProxy(this, real, false, 1);
}
inline ContextProxy* DeviceProxy::Immediate() {
    imm_->Ref();
    return imm_;
}

#define TRACE11_DEFERRED(name, T, r) \
    inline HRESULT STDMETHODCALLTYPE DeviceProxy::name(UINT flags, T** pp) { \
        Hit(D_##name); \
        if (!pp) { \
            const HRESULT hrv = r->name(flags, nullptr); \
            g_hDeferred.Add(Fmt(#name " flags=0x%x%s", flags, ResultTail(hrv, nullptr).c_str())); \
            return hrv; \
        } \
        T* real = nullptr; \
        const HRESULT hr = r->name(flags, &real); \
        g_hDeferred.Add(Fmt(#name " flags=0x%x%s", flags, ResultTail(hr, pp).c_str())); \
        *pp = (SUCCEEDED(hr) && real) ? NewDeferred(real) : nullptr; \
        return hr; \
    }
TRACE11_DEFERRED(CreateDeferredContext, ID3D11DeviceContext, r0_)
TRACE11_DEFERRED(CreateDeferredContext1, ID3D11DeviceContext1, r1_)
TRACE11_DEFERRED(CreateDeferredContext2, ID3D11DeviceContext2, r2_)
TRACE11_DEFERRED(CreateDeferredContext3, ID3D11DeviceContext3, r3_)
#undef TRACE11_DEFERRED

#define TRACE11_IMMEDIATE(name, T) \
    inline void STDMETHODCALLTYPE DeviceProxy::name(T** pp) { \
        Hit(D_##name); \
        if (pp) *pp = Immediate(); \
    }
TRACE11_IMMEDIATE(GetImmediateContext, ID3D11DeviceContext)
TRACE11_IMMEDIATE(GetImmediateContext1, ID3D11DeviceContext1)
TRACE11_IMMEDIATE(GetImmediateContext2, ID3D11DeviceContext2)
TRACE11_IMMEDIATE(GetImmediateContext3, ID3D11DeviceContext3)
#undef TRACE11_IMMEDIATE

// ---------------------------------------------------------------------------------------------
// Report helpers
// ---------------------------------------------------------------------------------------------
struct Out {
    void (*sink)(const char*);
    uint64_t frames;
    void L(const char* f, ...) const {
        char b[4096];
        va_list a;
        va_start(a, f);
        vsnprintf(b, sizeof(b), f, a);
        va_end(a);
        b[sizeof(b) - 1] = 0;
        sink(b);
    }
    double PerFrame(uint64_t n) const { return frames ? static_cast<double>(n) / static_cast<double>(frames) : 0.0; }
};
typedef unsigned long long ull;

inline void DumpCalls(const Out& o, const char* title, const std::atomic<uint64_t>* counts,
                      const char* const* names, int n) {
    std::vector<std::pair<uint64_t, int>> v;
    uint64_t total = 0;
    for (int i = 0; i < n; ++i) {
        const uint64_t c = counts[i].load(std::memory_order_relaxed);
        if (c) v.emplace_back(c, i);
        total += c;
    }
    std::sort(v.begin(), v.end(), [](const std::pair<uint64_t, int>& a, const std::pair<uint64_t, int>& b) {
        return a.first != b.first ? a.first > b.first : a.second < b.second;
    });
    o.L("[calls: %s] total=%llu (%.2f/frame), %d of %d methods used", title, static_cast<ull>(total),
        o.PerFrame(total), static_cast<int>(v.size()), n);
    for (const auto& e : v)
        o.L("  %12llu %12.2f/frame  %s", static_cast<ull>(e.first), o.PerFrame(e.first), names[e.second]);
}

inline void DumpThreads(const Out& o, const char* title, const IntHist<64>& h) {
    const auto v = h.Sorted();
    std::string s = Fmt("[threads: %s] %d thread(s):", title, static_cast<int>(v.size()));
    for (const auto& e : v) s += Fmt(" tid %llu=%llu", static_cast<ull>(e.first), static_cast<ull>(e.second));
    const uint64_t ov = h.overflow.load(std::memory_order_relaxed);
    if (ov) s += Fmt(" (+%llu calls from further threads, table full)", static_cast<ull>(ov));
    o.L("%s", s.c_str());
}

// mode: 0 = count, 1 = count + min/max bytes, 2 = count + max width x height
inline void DumpHist(const Out& o, const char* title, Hist& h, int mode) {
    std::vector<std::pair<std::string, Hist::Entry>> v;
    uint64_t total;
    {
        std::lock_guard<std::mutex> lock(h.m);
        v.assign(h.map.begin(), h.map.end());
        total = h.total;
    }
    if (v.empty()) return;
    std::sort(v.begin(), v.end(),
              [](const std::pair<std::string, Hist::Entry>& a, const std::pair<std::string, Hist::Entry>& b) {
                  return a.second.n != b.second.n ? a.second.n > b.second.n : a.first < b.first;
              });
    o.L("[%s] calls=%llu (%.2f/frame), distinct=%d", title, static_cast<ull>(total), o.PerFrame(total),
        static_cast<int>(v.size()));
    for (const auto& e : v) {
        if (mode == 1)
            o.L("  %10llu  %s  bytes=%llu..%llu", static_cast<ull>(e.second.n), e.first.c_str(),
                static_cast<ull>(e.second.lo), static_cast<ull>(e.second.hi));
        else if (mode == 2)
            o.L("  %10llu  %s  max=%llux%llu", static_cast<ull>(e.second.n), e.first.c_str(),
                static_cast<ull>(e.second.hi), static_cast<ull>(e.second.hi2));
        else
            o.L("  %10llu  %s", static_cast<ull>(e.second.n), e.first.c_str());
    }
}

template <size_t N, class Decode>
inline void DumpIntHist(const Out& o, const char* title, const IntHist<N>& h, Decode decode) {
    const auto v = h.Sorted();
    if (v.empty()) return;
    uint64_t total = h.overflow.load(std::memory_order_relaxed);
    for (const auto& e : v) total += e.second;
    o.L("[%s] calls=%llu (%.2f/frame), distinct=%d", title, static_cast<ull>(total), o.PerFrame(total),
        static_cast<int>(v.size()));
    for (const auto& e : v)
        o.L("  %10llu %10.2f/frame  %s", static_cast<ull>(e.second), o.PerFrame(e.second), decode(e.first).c_str());
    const uint64_t ov = h.overflow.load(std::memory_order_relaxed);
    if (ov) o.L("  %10llu  <table full, not classified>", static_cast<ull>(ov));
}

inline std::string GuidString(const GUID& g) {
    std::string s = Fmt("{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", static_cast<unsigned long>(g.Data1),
                        static_cast<unsigned>(g.Data2), static_cast<unsigned>(g.Data3), g.Data4[0], g.Data4[1],
                        g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    for (const IidName& n : kIidNames)
        if (IsEqualGUID(n.iid, g)) return s + " " + n.name;
    return s + " (unknown)";
}

inline void DumpQi(const Out& o, const char* title, QiTable& t) {
    std::vector<QiTable::Entry> v;
    {
        std::lock_guard<std::mutex> lock(t.m);
        v = t.v;
    }
    if (v.empty()) return;
    std::sort(v.begin(), v.end(), [](const QiTable::Entry& a, const QiTable::Entry& b) { return a.n > b.n; });
    o.L("[QueryInterface: %s] distinct IIDs=%d", title, static_cast<int>(v.size()));
    static const char* const how[] = { "proxy", "forwarded to real object", "refused (real object lacks it)" };
    for (const auto& e : v)
        o.L("  %10llu  ok=%llu  %s -> %s", static_cast<ull>(e.n), static_cast<ull>(e.ok), GuidString(e.iid).c_str(),
            how[e.how]);
}

inline void DumpNeverCalled(const Out& o, const char* title, const std::vector<const char*>& names) {
    o.L("  %s: %d method(s)", title, static_cast<int>(names.size()));
    std::string line;
    for (const char* n : names) {
        if (line.size() + strlen(n) > 104) {
            o.L("    %s", line.c_str());
            line.clear();
        }
        if (!line.empty()) line += ' ';
        line += n;
    }
    if (!line.empty()) o.L("    %s", line.c_str());
}

inline bool IsStateGetter(const char* n) {
    if (!strcmp(n, "GetPredication") || !strcmp(n, "ClearState") || !strcmp(n, "Flush") || !strcmp(n, "Flush1"))
        return true;
    return strlen(n) > 5 && !strncmp(n + 2, "Get", 3);   // VSGet*, IAGet*, OMGet*, RSGet*, SOGet*, CSGet* ...
}

}  // namespace detail

// ---------------------------------------------------------------------------------------------
// Public API implementation
// ---------------------------------------------------------------------------------------------
inline ID3D11Device* Real(ID3D11Device* device) {
    if (!device) return nullptr;
    void* p = nullptr;
    if (SUCCEEDED(device->QueryInterface(detail::kIID_DeviceProxy, &p)) && p) {
        detail::DeviceProxy* proxy = static_cast<detail::DeviceProxy*>(p);
        ID3D11Device* real = proxy->r0_;
        proxy->Unref();
        return real;
    }
    return device;
}

inline ID3D11DeviceContext* Real(ID3D11DeviceContext* context) {
    if (!context) return nullptr;
    void* p = nullptr;
    if (SUCCEEDED(context->QueryInterface(detail::kIID_ContextProxy, &p)) && p) {
        detail::ContextProxy* proxy = static_cast<detail::ContextProxy*>(p);
        ID3D11DeviceContext* real = proxy->r0_;
        proxy->Unref();
        return real;
    }
    return context;
}

// Replaces *device (and *immediate, if given) with proxies. The proxies take over the references
// the caller held on the real objects; the caller then owns one reference on each proxy.
// 'immediate' may be null, or point to a null pointer: the immediate context is then fetched
// from the device (and returned through 'immediate' when that is non-null).
inline void Wrap(ID3D11Device** device, ID3D11DeviceContext** immediate) {
    if (!device || !*device) return;
    if (Real(*device) != *device) return;   // already wrapped
    ID3D11Device* realDevice = *device;
    ID3D11DeviceContext* realContext = (immediate && *immediate) ? *immediate : nullptr;
    if (!realContext) realDevice->GetImmediateContext(&realContext);

    detail::DeviceProxy* dev = new detail::DeviceProxy(realDevice);
    const ULONG contextRefs = (immediate != nullptr) ? 1u : 0u;
    dev->imm_ = new detail::ContextProxy(dev, realContext, true, contextRefs);
    *device = dev;
    if (immediate) *immediate = dev->imm_;
}

inline void Frame() { detail::g_frames.fetch_add(1, std::memory_order_relaxed); }

inline void Report(void (*log)(const char* line)) {
    using namespace detail;
    if (!log) return;
    const Out o{ log, g_frames.load(std::memory_order_relaxed) };
    o.L("==== trace11 report: frames=%llu ====", static_cast<ull>(o.frames));

    // ---- per-method call counters ----
    DumpCalls(o, "device", g_dev, kDevNames, D_COUNT);
    DumpCalls(o, "immediate context", g_ctx[0], kCtxNames, C_COUNT);
    DumpCalls(o, "deferred contexts (pooled)", g_ctx[1], kCtxNames, C_COUNT);
    DumpThreads(o, "device", g_threads[0]);
    DumpThreads(o, "immediate context", g_threads[1]);
    DumpThreads(o, "deferred contexts", g_threads[2]);

    // ---- QueryInterface ----
    DumpQi(o, "device", g_qi[0]);
    DumpQi(o, "contexts", g_qi[1]);

    // ---- creation histograms ----
    DumpHist(o, "CreateBuffer", g_hBuffer, 1);
    DumpHist(o, "CreateTexture1D/2D/3D (max = largest width x height)", g_hTexture, 2);
    DumpHist(o, "CreateShaderResourceView/RenderTargetView/DepthStencilView/UnorderedAccessView", g_hView, 0);
    DumpHist(o, "CreateBlendState: distinct descs (enum values numeric; fields of disabled targets omitted)",
             g_hBlend, 0);
    DumpHist(o, "CreateDepthStencilState: distinct descs (stencil fields omitted when stencil=0)", g_hDepthStencil, 0);
    DumpHist(o, "CreateRasterizerState: distinct descs", g_hRasterizer, 0);
    DumpHist(o, "CreateSamplerState: distinct descs", g_hSampler, 0);
    DumpHist(o, "CreateInputLayout: distinct element lists (semantic/format/slot/offset/class+step)",
             g_hInputLayout, 0);
    DumpHist(o, "Create*Shader (bytes = bytecode size)", g_hShader, 1);
    DumpHist(o, "CreateQuery/Predicate/Counter", g_hQuery, 0);
    DumpHist(o, "CreateDeferredContext", g_hDeferred, 0);
    DumpHist(o, "CheckFormatSupport/CheckMultisampleQualityLevels", g_hFormatSupport, 0);
    DumpHist(o, "CheckFeatureSupport", g_hFeature, 0);

    // ---- context usage ----
    DumpIntHist(o, "Map: context, resource dimension/usage/bind, map type, flags", g_mapHist, [](uint64_t k) {
        std::string s = Fmt("%s %s usage=%s bind=%s %s", kKindNames[k & 1],
                            EnumName(kDimNames, static_cast<UINT>((k >> 1) & 7)).c_str(),
                            kUsageNames[(k >> 4) & 3], BindName(static_cast<UINT>((k >> 12) & 0x3FF)).c_str(),
                            kMapNames[(k >> 6) & 7]);
        if ((k >> 9) & 1) s += " DO_NOT_WAIT";
        if ((k >> 10) & 1) s += " other-flags";
        s += ((k >> 11) & 1) ? " subresource!=0" : " subresource=0";
        if ((k >> 22) & 1) s += " [FAILED]";
        return s;
    });
    DumpIntHist(o, "UpdateSubresource: context, resource dimension/usage/bind, box", g_updateHist, [](uint64_t k) {
        std::string s = Fmt("%s %s %s usage=%s bind=%s box=%s %s", kKindNames[k & 1],
                            ((k >> 18) & 1) ? "UpdateSubresource1" : "UpdateSubresource",
                            EnumName(kDimNames, static_cast<UINT>((k >> 1) & 7)).c_str(), kUsageNames[(k >> 4) & 3],
                            BindName(static_cast<UINT>((k >> 7) & 0x3FF)).c_str(), ((k >> 6) & 1) ? "yes" : "no",
                            ((k >> 17) & 1) ? "subresource!=0" : "subresource=0");
        if ((k >> 19) & 3) s += Fmt(" copyflags=0x%x", static_cast<unsigned>((k >> 19) & 3));
        return s;
    });
    DumpIntHist(o, "CopyResource/CopySubresourceRegion/ResolveSubresource/GenerateMips", g_copyHist, [](uint64_t k) {
        static const char* const ops[] = { "CopyResource", "CopySubresourceRegion", "CopySubresourceRegion1",
                                           "ResolveSubresource", "GenerateMips", "?", "?", "?" };
        const UINT op = static_cast<UINT>((k >> 1) & 7);
        std::string s = Fmt("%s %s %s dst=%s/%s", kKindNames[k & 1], ops[op],
                            EnumName(kDimNames, static_cast<UINT>((k >> 4) & 7)).c_str(),
                            FormatName(static_cast<UINT>((k >> 7) & 0xFF)).c_str(), kUsageNames[(k >> 23) & 3]);
        if (op != OP_GenerateMips)
            s += Fmt(" src=%s/%s", FormatName(static_cast<UINT>((k >> 15) & 0xFF)).c_str(),
                     kUsageNames[(k >> 25) & 3]);
        if (op == OP_CopySubresourceRegion || op == OP_CopySubresourceRegion1)
            s += ((k >> 27) & 1) ? " box=yes" : " box=no";
        if (op == OP_ResolveSubresource)
            s += " resolve-format=" + FormatName(static_cast<UINT>((k >> 28) & 0xFF));
        if (op == OP_GenerateMips) s += " view-format=" + FormatName(static_cast<UINT>((k >> 28) & 0xFF));
        return s;
    });
    DumpIntHist(o, "Draw calls by method and primitive topology at draw time", g_drawHist, [](uint64_t k) {
        return Fmt("%s %s %s", kKindNames[k & 1], kDrawNames[(k >> 1) & 7],
                   TopologyName(static_cast<UINT>((k >> 4) & 0x7F)).c_str());
    });
    DumpIntHist(o, "OMSetRenderTargets[AndUnorderedAccessViews]: targets / depth", g_omHist, [](uint64_t k) {
        const UINT nr = static_cast<UINT>((k >> 2) & 31), nu = static_cast<UINT>((k >> 12) & 31);
        std::string s = Fmt("%s %s", kKindNames[k & 1],
                            ((k >> 1) & 1) ? "OMSetRenderTargetsAndUnorderedAccessViews" : "OMSetRenderTargets");
        if (nr == 31) s += " rtvs=KEEP";
        else s += Fmt(" rtvs=%u (non-null %u)", nr, static_cast<UINT>((k >> 7) & 15));
        s += ((k >> 11) & 1) ? " depth=yes" : " depth=no";
        if ((k >> 1) & 1) {
            if (nu == 31) s += " uavs=KEEP";
            else s += Fmt(" uavs=%u uavStart=%u", nu, static_cast<UINT>((k >> 17) & 15));
        }
        return s;
    });

    // ---- binding ranges ----
    o.L("[binding slots] highest slot touched / highest slot bound non-null / largest count in one call");
    for (int kind = 0; kind < 2; ++kind)
        for (int id = 0; id < SL_COUNT; ++id) {
            const SlotStat& s = g_slots[kind][id];
            const uint32_t end = s.maxEnd.load(std::memory_order_relaxed);
            const uint32_t count = s.maxCount.load(std::memory_order_relaxed);
            const uint32_t nonNull = s.maxNonNull.load(std::memory_order_relaxed);
            if (!end && !count) continue;
            std::string name;
            static const char* const kinds3[] = { "SetShaderResources", "SetSamplers", "SetConstantBuffers[1]" };
            static const char* const extra[] = { "CSSetUnorderedAccessViews", "IASetVertexBuffers", "RSSetViewports",
                                                 "RSSetScissorRects", "SOSetTargets" };
            if (id < 18) name = std::string(kStageNames[id / 3]) + kinds3[id % 3];
            else name = extra[id - 18];
            o.L("  %-9s %-28s max slot=%d  max non-null slot=%d  max count=%u", kKindNames[kind], name.c_str(),
                static_cast<int>(end) - 1, static_cast<int>(nonNull) - 1, count);
        }

    o.L("[shader stages] XSSetShader calls: non-null / null / with class instances");
    for (int kind = 0; kind < 2; ++kind)
        for (int st = 0; st < 6; ++st) {
            const uint64_t a = g_shaderSet[kind][st][0].load(std::memory_order_relaxed),
                           b = g_shaderSet[kind][st][1].load(std::memory_order_relaxed),
                           c = g_shaderSet[kind][st][2].load(std::memory_order_relaxed);
            if (kind == 1 && !a && !b && !c) continue;
            o.L("  %-9s %s  non-null=%llu (%.2f/frame)  null=%llu  class-instances=%llu%s", kKindNames[kind],
                kStageNames[st], static_cast<ull>(a), o.PerFrame(a), static_cast<ull>(b), static_cast<ull>(c),
                a ? "" : "  (stage never gets a shader)");
        }

    // ---- command lists ----
    o.L("[command lists] RestoreState flag histogram");
    for (int kind = 0; kind < 2; ++kind)
        for (int which = 0; which < 2; ++which) {
            const uint64_t f = g_cmdList[kind][which][0].load(std::memory_order_relaxed),
                           t = g_cmdList[kind][which][1].load(std::memory_order_relaxed);
            if (!f && !t) continue;
            o.L("  %-9s %-18s restore=FALSE: %llu (%.2f/frame)  restore=TRUE: %llu (%.2f/frame)", kKindNames[kind],
                which ? "ExecuteCommandList" : "FinishCommandList", static_cast<ull>(f), o.PerFrame(f),
                static_cast<ull>(t), o.PerFrame(t));
        }

    // ---- state getters / ClearState / Flush ----
    o.L("[state getters, ClearState, Flush]");
    {
        std::vector<std::pair<uint64_t, std::string>> v;
        for (int kind = 0; kind < 2; ++kind)
            for (int i = 0; i < C_COUNT; ++i) {
                const uint64_t c = g_ctx[kind][i].load(std::memory_order_relaxed);
                if (c && IsStateGetter(kCtxNames[i]))
                    v.emplace_back(c, Fmt("%-9s %s", kKindNames[kind], kCtxNames[i]));
            }
        std::sort(v.begin(), v.end(), [](const std::pair<uint64_t, std::string>& a,
                                         const std::pair<uint64_t, std::string>& b) { return a.first > b.first; });
        if (v.empty()) o.L("  (none called)");
        for (const auto& e : v)
            o.L("  %12llu %12.2f/frame  %s", static_cast<ull>(e.first), o.PerFrame(e.first), e.second.c_str());
    }

    // ---- never called ----
    o.L("[methods never called]");
    {
        std::vector<const char*> dev, ctxAny, ctxImm, ctxDef;
        for (int i = 0; i < D_COUNT; ++i)
            if (!g_dev[i].load(std::memory_order_relaxed)) dev.push_back(kDevNames[i]);
        bool anyDeferred = false;
        for (int i = 0; i < C_COUNT; ++i) {
            const uint64_t a = g_ctx[0][i].load(std::memory_order_relaxed),
                           b = g_ctx[1][i].load(std::memory_order_relaxed);
            if (b) anyDeferred = true;
            if (!a && !b) ctxAny.push_back(kCtxNames[i]);
            else if (!a) ctxImm.push_back(kCtxNames[i]);
            else if (!b) ctxDef.push_back(kCtxNames[i]);
        }
        DumpNeverCalled(o, "device", dev);
        DumpNeverCalled(o, "context (neither immediate nor deferred)", ctxAny);
        if (!ctxImm.empty()) DumpNeverCalled(o, "context (used on deferred only, never on immediate)", ctxImm);
        if (anyDeferred) DumpNeverCalled(o, "context (used on immediate only, never on deferred)", ctxDef);
        else o.L("  deferred contexts: no method was ever called on a deferred context");
    }
    o.L("==== end of trace11 report ====");
}

#undef TRACE11_DEV_METHODS
#undef TRACE11_CTX_STAGE_METHODS
#undef TRACE11_CTX_METHODS
#undef TRACE11_X_ENUM_D
#undef TRACE11_X_ENUM_C
#undef TRACE11_X_NAME
#undef TRACE11_D
#undef TRACE11_C
#undef TRACE11_DRAW
#undef TRACE11_STAGE

}  // namespace trace11

#endif  // TRACE11_H_INCLUDED

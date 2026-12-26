// See rt_nrd.h. With F4RHI_NRD: NRD's headers (the SDK's Include folder), the shader headers of rt_nrd.hlsl and
// rt_nrd_config.h (rhi\out\rt, made by the build scripts) and a library that implements NRD.h (NRD.lib built by
// rhi\rt\nrd\build_nrd.ps1, or the stand-in of rhi\rt\test\nrd_mock.cpp in the test program).
#include "rt_nrd.h"
#include "rt_passes.h"
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdarg>
#include <vector>

namespace rtnrd {

// ---- the camera NRD is given ----------------------------------------------------------------------------------------
// NRD wants a view matrix and a projection; the passes have the product's inverse (clipToWorld) and last frame's
// product. A perspective world-to-clip matrix M (rows x, y, z, w; column vectors) splits exactly: its w row is the
// view's forward axis and offset times a scale; the x row is (sx * right + ox * forward), likewise y; the z row is
// A * forward + B. That gives worldToView = [right; up; forward] (view depth positive in front: left-handed, w = +z,
// which is what NRD takes without converting) and viewToClip = [sx 0 ox 0; 0 sy oy 0; 0 0 A B; 0 0 1 0].
static bool Invert4(const double* m, double* out)
{
    double a[4][8];
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) { a[r][c] = m[r * 4 + c]; a[r][c + 4] = r == c ? 1.0 : 0.0; }
    for (int c = 0; c < 4; ++c) {
        int best = c; for (int r = c + 1; r < 4; ++r) if (std::fabs(a[r][c]) > std::fabs(a[best][c])) best = r;
        if (std::fabs(a[best][c]) < 1e-300) return false;
        if (best != c) for (int k = 0; k < 8; ++k) { const double t = a[c][k]; a[c][k] = a[best][k]; a[best][k] = t; }
        const double d = 1.0 / a[c][c]; for (int k = 0; k < 8; ++k) a[c][k] *= d;
        for (int r = 0; r < 4; ++r) if (r != c) { const double f = a[r][c]; if (f != 0) for (int k = 0; k < 8; ++k) a[r][k] -= f * a[c][k]; }
    }
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) out[r * 4 + c] = a[r][c + 4];
    return true;
}
static bool Split(const double* M, double* worldToView, double* viewToClip, double* wScale)
{
    const double s = std::sqrt(M[12] * M[12] + M[13] * M[13] + M[14] * M[14]);
    if (!(s > 1e-30)) return false;   // no perspective (an orthographic matrix has a constant w)
    double m[16]; for (int i = 0; i < 16; ++i) m[i] = M[i] / s;
    const double f[3] = { m[12], m[13], m[14] }, fw = m[15];
    double axis[2][3], off[2], scale[2], centre[2];
    for (int r = 0; r < 2; ++r) {
        const double* row = m + r * 4; centre[r] = row[0] * f[0] + row[1] * f[1] + row[2] * f[2];
        double v[3] = { row[0] - centre[r] * f[0], row[1] - centre[r] * f[1], row[2] - centre[r] * f[2] };
        scale[r] = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); if (!(scale[r] > 1e-30)) return false;
        for (int k = 0; k < 3; ++k) axis[r][k] = v[k] / scale[r];
        off[r] = (row[3] - centre[r] * fw) / scale[r];
    }
    const double A = m[8] * f[0] + m[9] * f[1] + m[10] * f[2], B = m[11] - A * fw;
    const double w2v[16] = { axis[0][0], axis[0][1], axis[0][2], off[0], axis[1][0], axis[1][1], axis[1][2], off[1], f[0], f[1], f[2], fw, 0, 0, 0, 1 };
    const double v2c[16] = { scale[0], 0, centre[0], 0, 0, scale[1], centre[1], 0, 0, 0, A, B, 0, 0, 1, 0 };
    memcpy(worldToView, w2v, sizeof w2v); memcpy(viewToClip, v2c, sizeof v2c); if (wScale) *wScale = s;
    return true;
}
bool Denoiser::Decompose(const Camera& c, Views& o)
{
    double inv[16], now[16], prev[16];
    for (int i = 0; i < 16; ++i) { inv[i] = c.clipToWorld[i]; prev[i] = c.worldToPrevClip[i]; }
    if (!Invert4(inv, now) || !Split(now, o.worldToView, o.viewToClip, &o.wScale)) return false;
    if (!Split(prev, o.worldToViewPrev, o.viewToClipPrev, nullptr)) { memcpy(o.worldToViewPrev, o.worldToView, sizeof o.worldToView); memcpy(o.viewToClipPrev, o.viewToClip, sizeof o.viewToClip); }
    return true;
}
// The jittered world-to-clip matrix is J M with J: x += a w, y += b w (a = 2 jx / width, b = -2 jy / height: y is up
// in clip space, down in pixels), so its inverse is inv(M) inv(J) and inv(M) = that times J: column 3 += a col 0 + b col 1.
void Denoiser::Unjitter(const float* m, const float* jitter, UINT w, UINT h, float* out)
{
    const double a = w ? 2.0 * jitter[0] / w : 0, b = h ? -2.0 * jitter[1] / h : 0;
    for (int r = 0; r < 4; ++r) { for (int k = 0; k < 3; ++k) out[r * 4 + k] = m[r * 4 + k]; out[r * 4 + 3] = (float)(m[r * 4 + 3] + a * m[r * 4] + b * m[r * 4 + 1]); }
}

}

#ifndef F4RHI_NRD
// ---- a build without NRD --------------------------------------------------------------------------------------------
namespace rtnrd {
struct Denoiser::Impl {};
Denoiser::Denoiser() : p_(nullptr) {}
Denoiser::~Denoiser() {}
bool Denoiser::Available() { return false; }
const char* Denoiser::Version() { return "none"; }
bool Denoiser::Init(ID3D12Device*, UINT, UINT, const Signal*, UINT) { return false; }
const char* Denoiser::Error() const { return "this build has no NRD (rhi\\build.ps1 -Nrd; docs\\port\\rt_nrd.md)"; }
bool Denoiser::Ready() const { return false; }
bool Denoiser::Begin(ID3D12GraphicsCommandList4*, rtp::Passes&, const Camera&) { return false; }
bool Denoiser::Shadow(ID3D12GraphicsCommandList4*, rtp::Passes&, UINT, const ShadowArgs&, ID3D12Resource*) { return false; }
bool Denoiser::Radiance(ID3D12GraphicsCommandList4*, rtp::Passes&, UINT, const RadianceArgs&, ID3D12Resource*, ID3D12Resource*) { return false; }
ID3D12Resource* Denoiser::Guide(UINT, UINT) const { return nullptr; }
UINT64 Denoiser::TextureBytes() const { return 0; }
UINT Denoiser::Dispatches() const { return 0; }
UINT Denoiser::Width() const { return 0; } UINT Denoiser::Height() const { return 0; }
}
#else
// ---- with NRD -------------------------------------------------------------------------------------------------------
#include "NRD.h"
#include "rt_nrd_config.h"        // RTNRD_NORMAL_ENCODING, RTNRD_ROUGHNESS_ENCODING: what rt_nrd.hlsl was compiled for
#include "rt_nrd_guides_cs.h"
#include "rt_nrd_sigma_in_cs.h"
#include "rt_nrd_sigma_out_cs.h"
#include "rt_nrd_radiance_out_cs.h"
#include "rt_nrd_radiance_in_cs.h"

using Microsoft::WRL::ComPtr;
namespace rtnrd {

static const D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, kWrite = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
enum { kFrames = 4 };   // descriptor sets and constants are kept this many frames before their slots come round again

static DXGI_FORMAT Dxgi(nrd::Format f)
{
    switch (f) {
    case nrd::Format::R8_UNORM: return DXGI_FORMAT_R8_UNORM;             case nrd::Format::R8_SNORM: return DXGI_FORMAT_R8_SNORM;
    case nrd::Format::R8_UINT: return DXGI_FORMAT_R8_UINT;               case nrd::Format::R8_SINT: return DXGI_FORMAT_R8_SINT;
    case nrd::Format::RG8_UNORM: return DXGI_FORMAT_R8G8_UNORM;          case nrd::Format::RG8_SNORM: return DXGI_FORMAT_R8G8_SNORM;
    case nrd::Format::RG8_UINT: return DXGI_FORMAT_R8G8_UINT;            case nrd::Format::RG8_SINT: return DXGI_FORMAT_R8G8_SINT;
    case nrd::Format::RGBA8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;    case nrd::Format::RGBA8_SNORM: return DXGI_FORMAT_R8G8B8A8_SNORM;
    case nrd::Format::RGBA8_UINT: return DXGI_FORMAT_R8G8B8A8_UINT;      case nrd::Format::RGBA8_SINT: return DXGI_FORMAT_R8G8B8A8_SINT;
    case nrd::Format::RGBA8_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case nrd::Format::R16_UNORM: return DXGI_FORMAT_R16_UNORM;           case nrd::Format::R16_SNORM: return DXGI_FORMAT_R16_SNORM;
    case nrd::Format::R16_UINT: return DXGI_FORMAT_R16_UINT;             case nrd::Format::R16_SINT: return DXGI_FORMAT_R16_SINT;
    case nrd::Format::R16_SFLOAT: return DXGI_FORMAT_R16_FLOAT;
    case nrd::Format::RG16_UNORM: return DXGI_FORMAT_R16G16_UNORM;       case nrd::Format::RG16_SNORM: return DXGI_FORMAT_R16G16_SNORM;
    case nrd::Format::RG16_UINT: return DXGI_FORMAT_R16G16_UINT;         case nrd::Format::RG16_SINT: return DXGI_FORMAT_R16G16_SINT;
    case nrd::Format::RG16_SFLOAT: return DXGI_FORMAT_R16G16_FLOAT;
    case nrd::Format::RGBA16_UNORM: return DXGI_FORMAT_R16G16B16A16_UNORM; case nrd::Format::RGBA16_SNORM: return DXGI_FORMAT_R16G16B16A16_SNORM;
    case nrd::Format::RGBA16_UINT: return DXGI_FORMAT_R16G16B16A16_UINT; case nrd::Format::RGBA16_SINT: return DXGI_FORMAT_R16G16B16A16_SINT;
    case nrd::Format::RGBA16_SFLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case nrd::Format::R32_UINT: return DXGI_FORMAT_R32_UINT;             case nrd::Format::R32_SINT: return DXGI_FORMAT_R32_SINT;
    case nrd::Format::R32_SFLOAT: return DXGI_FORMAT_R32_FLOAT;
    case nrd::Format::RG32_UINT: return DXGI_FORMAT_R32G32_UINT;         case nrd::Format::RG32_SINT: return DXGI_FORMAT_R32G32_SINT;
    case nrd::Format::RG32_SFLOAT: return DXGI_FORMAT_R32G32_FLOAT;
    case nrd::Format::RGB32_UINT: return DXGI_FORMAT_R32G32B32_UINT;     case nrd::Format::RGB32_SINT: return DXGI_FORMAT_R32G32B32_SINT;
    case nrd::Format::RGB32_SFLOAT: return DXGI_FORMAT_R32G32B32_FLOAT;
    case nrd::Format::RGBA32_UINT: return DXGI_FORMAT_R32G32B32A32_UINT; case nrd::Format::RGBA32_SINT: return DXGI_FORMAT_R32G32B32A32_SINT;
    case nrd::Format::RGBA32_SFLOAT: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case nrd::Format::R10_G10_B10_A2_UNORM: return DXGI_FORMAT_R10G10B10A2_UNORM; case nrd::Format::R10_G10_B10_A2_UINT: return DXGI_FORMAT_R10G10B10A2_UINT;
    case nrd::Format::R11_G11_B10_UFLOAT: return DXGI_FORMAT_R11G11B10_FLOAT;     case nrd::Format::R9_G9_B9_E5_UFLOAT: return DXGI_FORMAT_R9G9B9E5_SHAREDEXP;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}
static UINT BytesPerPixel(DXGI_FORMAT f)
{
    switch (f) {
    case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_R8_SNORM: case DXGI_FORMAT_R8_UINT: case DXGI_FORMAT_R8_SINT: return 1;
    case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R8G8_SNORM: case DXGI_FORMAT_R8G8_UINT: case DXGI_FORMAT_R8G8_SINT:
    case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_R16_SNORM: case DXGI_FORMAT_R16_UINT: case DXGI_FORMAT_R16_SINT: case DXGI_FORMAT_R16_FLOAT: return 2;
    case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R16G16B16A16_SNORM: case DXGI_FORMAT_R16G16B16A16_UINT: case DXGI_FORMAT_R16G16B16A16_SINT: case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R32G32_UINT: case DXGI_FORMAT_R32G32_SINT: case DXGI_FORMAT_R32G32_FLOAT: return 8;
    case DXGI_FORMAT_R32G32B32_UINT: case DXGI_FORMAT_R32G32B32_SINT: case DXGI_FORMAT_R32G32B32_FLOAT: return 12;
    case DXGI_FORMAT_R32G32B32A32_UINT: case DXGI_FORMAT_R32G32B32A32_SINT: case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
    default: return 4;
    }
}
static const nrd::Denoiser kDenoiser[KIND_COUNT] = { nrd::Denoiser::SIGMA_SHADOW, nrd::Denoiser::SIGMA_SHADOW_TRANSLUCENCY, nrd::Denoiser::RELAX_DIFFUSE, nrd::Denoiser::RELAX_DIFFUSE_SPECULAR };

struct Tex { ComPtr<ID3D12Resource> r; D3D12_RESOURCE_STATES state = kRead; };
struct Guides { UINT ratio = 1, w = 0, h = 0; Tex tex[3]; };   // one set a resolution: view depth, normal + roughness, motion
// One NRD instance a signal, so that each keeps and drops its history by itself (NRD's restart is a setting of the
// whole instance); NRD shares no textures between the denoisers of an instance, so this costs no memory.
struct View {
    UINT ratio = 1, w = 0, h = 0, maxSrv = 1, maxUav = 1;
    nrd::Instance* inst = nullptr; const nrd::InstanceDesc* desc = nullptr;
    std::vector<Tex> permanent, transient; std::vector<ComPtr<ID3D12PipelineState>> pso; ComPtr<ID3D12RootSignature> root;
    Tex* guide = nullptr;         // the Guides::tex of its resolution
    UINT lastFrame = 0; bool ran = false;   // the frame (Camera::frame) it last ran in: a gap means its history is of another time
    UINT rw = 0, rh = 0, rwPrev = 0, rhPrev = 0; float jitterPrev[2] = { 0, 0 };   // the drawn part at its resolution, this frame (Begin) and the last it ran in; that frame's jitter
};
struct Sig { Signal desc = {}; int view = -1; Tex in[2], out[2]; };

struct Denoiser::Impl {
    ComPtr<ID3D12Device> device; UINT width = 0, height = 0, inc = 0;
    std::vector<Guides> guides; std::vector<View> views; std::vector<Sig> sigs;
    nrd::CommonSettings common = {}; bool camReset = false; UINT renderW = 0, renderH = 0; float jitter[2] = { 0, 0 };   // this frame's camera, as Begin left it; the drawn part of the full-size textures
    ComPtr<ID3D12DescriptorHeap> heap; UINT setSize = 0, sets = 0, setAt = 0;
    ComPtr<ID3D12Resource> cb; unsigned char* cbAt = nullptr; UINT cbSlot = 0, cbSlots = 0, cbUsed = 0;
    ComPtr<ID3D12PipelineState> psoGuides, psoSigmaIn, psoSigmaOut, psoRadianceOut, psoRadianceIn; ID3D12RootSignature* passRoot = nullptr;
    UINT64 bytes = 0; UINT dispatches = 0; bool ready = false, began = false; char error[256] = "not initialised";

    bool Fail(const char* fmt, ...) { va_list a; va_start(a, fmt); vsnprintf(error, sizeof error, fmt, a); va_end(a); ready = false; return false; }
    bool Make(Tex& t, UINT w, UINT h, DXGI_FORMAT f)
    {
        D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; d.Width = w; d.Height = h; d.DepthOrArraySize = 1; d.MipLevels = 1; d.Format = f;
        d.SampleDesc.Count = 1; d.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS; t.state = kRead; t.r.Reset();
        if (f == DXGI_FORMAT_UNKNOWN || FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, t.state, nullptr, IID_PPV_ARGS(&t.r)))) return false;
        bytes += (UINT64)w * h * BytesPerPixel(f); return true;
    }
    static void Use(ID3D12GraphicsCommandList4* list, Tex& t, D3D12_RESOURCE_STATES s)
    {
        D3D12_RESOURCE_BARRIER b = {};
        if (t.state == s) { if (s != kWrite) return; b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV; b.UAV.pResource = t.r.Get(); list->ResourceBarrier(1, &b); return; }   // written by the last dispatch too
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION; b.Transition.pResource = t.r.Get(); b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        b.Transition.StateBefore = t.state; b.Transition.StateAfter = s; list->ResourceBarrier(1, &b); t.state = s;
    }
    void Destroy() { for (View& v : views) if (v.inst) nrd::DestroyInstance(*v.inst); views.clear(); guides.clear(); sigs.clear(); heap.Reset(); if (cb && cbAt) cb->Unmap(0, nullptr); cb.Reset(); cbAt = nullptr; ready = false; bytes = 0; }
    Guides* GuidesOf(UINT ratio) { for (Guides& g : guides) if (g.ratio == ratio) return &g; return nullptr; }
    void Common(View& v);

    bool Run(ID3D12GraphicsCommandList4* list, rtp::Passes& passes, UINT signal, Tex* external[2], const char* label);
    void Pass(ID3D12GraphicsCommandList4* list, rtp::Passes& passes, ID3D12PipelineState* pso, const char* label, const char* what, const View& v, ID3D12Resource* a, ID3D12Resource* b, ID3D12Resource* const uav[3], UINT bits, UINT pb = 0, bool game = false);
};

Denoiser::Denoiser() : p_(new Impl) {}
Denoiser::~Denoiser() { p_->Destroy(); delete p_; }
bool Denoiser::Available() { return true; }
const char* Denoiser::Version()
{
    static char text[96]; const nrd::LibraryDesc* l = nrd::GetLibraryDesc();
    static const char* const normals[] = { "RGBA8", "RGBA8 signed", "R10G10B10A2", "RGBA16", "RGBA16 signed" }; static const char* const rough[] = { "squared", "linear", "square root" };
    if (!l) return "none";
    snprintf(text, sizeof text, "%u.%u.%u, normals %s, roughness %s", l->versionMajor, l->versionMinor, l->versionBuild,
             (UINT)l->normalEncoding < 5 ? normals[(UINT)l->normalEncoding] : "?", (UINT)l->roughnessEncoding < 3 ? rough[(UINT)l->roughnessEncoding] : "?");
    return text;
}
const char* Denoiser::Error() const { return p_->error; }
bool Denoiser::Ready() const { return p_->ready; }
UINT64 Denoiser::TextureBytes() const { return p_->bytes; }
UINT Denoiser::Dispatches() const { return p_->dispatches; }
UINT Denoiser::Width() const { return p_->ready ? p_->width : 0; } UINT Denoiser::Height() const { return p_->ready ? p_->height : 0; }
ID3D12Resource* Denoiser::Guide(UINT ratio, UINT which) const { Guides* g = p_->GuidesOf(ratio); return g && which < 3 ? g->tex[which].r.Get() : nullptr; }

bool Denoiser::Init(ID3D12Device* device, UINT width, UINT height, const Signal* signals, UINT count)
{
    Impl& m = *p_; m.Destroy(); m.device = device; m.width = width; m.height = height; m.began = false; m.passRoot = nullptr;
    m.psoGuides.Reset(); m.psoSigmaIn.Reset(); m.psoSigmaOut.Reset(); m.psoRadianceOut.Reset();
    m.inc = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const nrd::LibraryDesc* lib = nrd::GetLibraryDesc();
    if (!lib) return m.Fail("NRD gives no library description");
    if (lib->versionMajor != NRD_VERSION_MAJOR || lib->versionMinor != NRD_VERSION_MINOR) return m.Fail("the NRD library is %u.%u, the headers this was built with %u.%u", lib->versionMajor, lib->versionMinor, NRD_VERSION_MAJOR, NRD_VERSION_MINOR);
    if ((int)lib->normalEncoding != RTNRD_NORMAL_ENCODING || (int)lib->roughnessEncoding != RTNRD_ROUGHNESS_ENCODING)
        return m.Fail("the NRD library packs normals %d and roughness %d, rt_nrd.hlsl was compiled for %d and %d", (int)lib->normalEncoding, (int)lib->roughnessEncoding, RTNRD_NORMAL_ENCODING, RTNRD_ROUGHNESS_ENCODING);
    if (!count || width > 65535 || height > 65535) return m.Fail("no signals, or a size NRD cannot take");
    static const DXGI_FORMAT normalFormat[5] = { DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_SNORM, DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_R16G16B16A16_UNORM, DXGI_FORMAT_R16G16B16A16_SNORM };

    m.sigs.resize(count);
    for (UINT i = 0; i < count; ++i) {
        if (signals[i].kind >= KIND_COUNT || (signals[i].ratio != 1 && signals[i].ratio != 2)) return m.Fail("signal %u: unknown kind or a ratio that is not 1 or 2", i);
        m.sigs[i].desc = signals[i]; m.sigs[i].view = (int)i;
        if (!m.GuidesOf(signals[i].ratio)) { Guides g; g.ratio = signals[i].ratio; g.w = (width + g.ratio - 1) / g.ratio; g.h = (height + g.ratio - 1) / g.ratio; m.guides.push_back(std::move(g)); }
    }
    for (Guides& g : m.guides)
        if (!m.Make(g.tex[0], g.w, g.h, DXGI_FORMAT_R32_FLOAT) || !m.Make(g.tex[1], g.w, g.h, normalFormat[RTNRD_NORMAL_ENCODING]) || !m.Make(g.tex[2], g.w, g.h, DXGI_FORMAT_R16G16_FLOAT)) return m.Fail("guide textures");
    UINT setsAFrame = 0, cbSize = 256;
    m.views.resize(count);
    for (size_t vi = 0; vi < m.views.size(); ++vi) {
        View& v = m.views[vi]; Guides& g = *m.GuidesOf(signals[vi].ratio); v.ratio = g.ratio; v.w = g.w; v.h = g.h; v.guide = g.tex;
        const nrd::DenoiserDesc one = { (nrd::Identifier)vi, kDenoiser[signals[vi].kind] };
        nrd::InstanceCreationDesc cd = {}; cd.denoisers = &one; cd.denoisersNum = 1;
        const nrd::Result r = nrd::CreateInstance(cd, v.inst);
        if (r != nrd::Result::SUCCESS || !v.inst) { v.inst = nullptr; return m.Fail("nrd::CreateInstance -> %u", (UINT)r); }
        v.desc = nrd::GetInstanceDesc(*v.inst); const nrd::InstanceDesc& d = *v.desc;
        v.maxSrv = d.descriptorPoolDesc.perSetTexturesMaxNum ? d.descriptorPoolDesc.perSetTexturesMaxNum : 1;
        v.maxUav = d.descriptorPoolDesc.perSetStorageTexturesMaxNum ? d.descriptorPoolDesc.perSetStorageTexturesMaxNum : 1;
        setsAFrame += d.descriptorPoolDesc.setsMaxNum + 8; if (d.constantBufferMaxDataSize > cbSize) cbSize = d.constantBufferMaxDataSize;

        // one root signature for all of the instance's pipelines: the constants as a root descriptor, one table (textures, then writable textures), NRD's two samplers
        D3D12_DESCRIPTOR_RANGE range[2] = {};
        range[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; range[0].NumDescriptors = v.maxSrv; range[0].BaseShaderRegister = d.resourcesBaseRegisterIndex; range[0].RegisterSpace = d.resourcesSpaceIndex; range[0].OffsetInDescriptorsFromTableStart = 0;
        range[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; range[1].NumDescriptors = v.maxUav; range[1].BaseShaderRegister = d.resourcesBaseRegisterIndex; range[1].RegisterSpace = d.resourcesSpaceIndex; range[1].OffsetInDescriptorsFromTableStart = v.maxSrv;
        D3D12_ROOT_PARAMETER p[2] = {};
        p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[0].Descriptor.ShaderRegister = d.constantBufferRegisterIndex; p[0].Descriptor.RegisterSpace = d.constantBufferAndSamplersSpaceIndex;
        p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[1].DescriptorTable.NumDescriptorRanges = 2; p[1].DescriptorTable.pDescriptorRanges = range;
        std::vector<D3D12_STATIC_SAMPLER_DESC> samplers(d.samplersNum);
        for (uint32_t i = 0; i < d.samplersNum; ++i) {
            D3D12_STATIC_SAMPLER_DESC& s = samplers[i]; s = {}; s.Filter = d.samplers[i] == nrd::Sampler::NEAREST_CLAMP ? D3D12_FILTER_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
            s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; s.MaxLOD = D3D12_FLOAT32_MAX; s.ShaderRegister = d.samplersBaseRegisterIndex + i; s.RegisterSpace = d.constantBufferAndSamplersSpaceIndex;
        }
        D3D12_ROOT_SIGNATURE_DESC rd = {}; rd.NumParameters = 2; rd.pParameters = p; rd.NumStaticSamplers = (UINT)samplers.size(); rd.pStaticSamplers = samplers.data();
        ComPtr<ID3DBlob> blob, err;
        if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &err)) ||
            FAILED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&v.root)))) return m.Fail("NRD root signature (%s)", err ? (const char*)err->GetBufferPointer() : "");
        v.pso.resize(d.pipelinesNum);
        for (uint32_t i = 0; i < d.pipelinesNum; ++i) {
            const nrd::PipelineDesc& pd = d.pipelines[i];
            if (!pd.computeShaderDXIL.bytecode || !pd.computeShaderDXIL.size) return m.Fail("NRD pipeline %u (%s) has no DXIL: the library was built without it", i, pd.shaderIdentifier);
            D3D12_COMPUTE_PIPELINE_STATE_DESC cp = {}; cp.pRootSignature = v.root.Get(); cp.CS.pShaderBytecode = pd.computeShaderDXIL.bytecode; cp.CS.BytecodeLength = (SIZE_T)pd.computeShaderDXIL.size;
            const HRESULT hr = device->CreateComputePipelineState(&cp, IID_PPV_ARGS(&v.pso[i]));
            if (FAILED(hr)) return m.Fail("NRD pipeline %u (%s) -> 0x%08lx", i, pd.shaderIdentifier, hr);
        }
        v.permanent.resize(d.permanentPoolSize); v.transient.resize(d.transientPoolSize);
        for (uint32_t i = 0; i < d.permanentPoolSize + d.transientPoolSize; ++i) {
            const bool perm = i < d.permanentPoolSize; const nrd::TextureDesc& t = perm ? d.permanentPool[i] : d.transientPool[i - d.permanentPoolSize]; const UINT f = t.downsampleFactor ? t.downsampleFactor : 1;
            if (!m.Make(perm ? v.permanent[i] : v.transient[i - d.permanentPoolSize], (v.w + f - 1) / f, (v.h + f - 1) / f, Dxgi(t.format))) return m.Fail("NRD pool texture %u (format %u, 1/%u size)", i, (UINT)t.format, f);
        }
        if (v.maxSrv + v.maxUav > m.setSize) m.setSize = v.maxSrv + v.maxUav;
    }
    for (UINT i = 0; i < count; ++i) {
        Sig& s = m.sigs[i]; const View& v = m.views[s.view]; bool ok = true;
        switch (s.desc.kind) {
        case SIGMA_SHADOW:              ok = m.Make(s.in[0], v.w, v.h, DXGI_FORMAT_R16_FLOAT) && m.Make(s.out[0], v.w, v.h, DXGI_FORMAT_R8_UNORM); break;
        case SIGMA_SHADOW_TRANSLUCENCY: ok = m.Make(s.in[0], v.w, v.h, DXGI_FORMAT_R16_FLOAT) && m.Make(s.in[1], v.w, v.h, DXGI_FORMAT_R8G8B8A8_UNORM) && m.Make(s.out[0], v.w, v.h, DXGI_FORMAT_R8G8B8A8_UNORM); break;
        case RELAX_DIFFUSE:             ok = m.Make(s.out[0], v.w, v.h, DXGI_FORMAT_R16G16B16A16_FLOAT); break;
        default:                        ok = m.Make(s.out[0], v.w, v.h, DXGI_FORMAT_R16G16B16A16_FLOAT) && m.Make(s.out[1], v.w, v.h, DXGI_FORMAT_R16G16B16A16_FLOAT); break;
        }
        if (!ok) return m.Fail("signal %u: textures", i);
    }
    m.sets = setsAFrame * kFrames; m.setAt = 0;
    D3D12_DESCRIPTOR_HEAP_DESC hd = {}; hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV; hd.NumDescriptors = m.sets * m.setSize; hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&m.heap)))) return m.Fail("descriptor heap (%u descriptors)", hd.NumDescriptors);
    m.cbUsed = (cbSize + 255) & ~255u; m.cbSlots = m.sets; m.cbSlot = 0;
    D3D12_HEAP_PROPERTIES up = {}; up.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC bd = {}; bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; bd.Width = (UINT64)m.cbSlots * m.cbUsed; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1; bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device->CreateCommittedResource(&up, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m.cb))) ||
        FAILED(m.cb->Map(0, nullptr, reinterpret_cast<void**>(&m.cbAt)))) return m.Fail("constant buffer");
    m.error[0] = 0; m.ready = true;
    return true;
}

// One of this file's own passes (rt_nrd.hlsl), through the passes' root signature: t_a, t_b in; up to three out.
void Denoiser::Impl::Pass(ID3D12GraphicsCommandList4* list, rtp::Passes& passes, ID3D12PipelineState* pso, const char* label, const char* what, const View& v,
                          ID3D12Resource* a, ID3D12Resource* b, ID3D12Resource* const uav[3], UINT bits, UINT pb, bool game)
{
    ID3D12Resource* srv[6] = { game ? passes.Geo() : nullptr, nullptr, a, b, nullptr, nullptr };
    char name[64]; snprintf(name, sizeof name, "%s %s", label, what);
    passes.Custom(list, pso, name, v.rw, v.rh, srv, uav, v.ratio | bits, pb, game);
}

bool Denoiser::Begin(ID3D12GraphicsCommandList4* list, rtp::Passes& passes, const Camera& cam)
{
    Impl& m = *p_; m.began = false; m.dispatches = 0; if (!m.ready) return false;
    if (m.passRoot != passes.RootSignature()) {   // the four passes of rt_nrd.hlsl, on the passes' root signature
        const struct { const unsigned char* code; size_t size; ComPtr<ID3D12PipelineState>* to; } sh[5] = {
            { kRtNrdGuidesCs, sizeof kRtNrdGuidesCs, &m.psoGuides }, { kRtNrdSigmaInCs, sizeof kRtNrdSigmaInCs, &m.psoSigmaIn },
            { kRtNrdSigmaOutCs, sizeof kRtNrdSigmaOutCs, &m.psoSigmaOut }, { kRtNrdRadianceOutCs, sizeof kRtNrdRadianceOutCs, &m.psoRadianceOut },
            { kRtNrdRadianceInCs, sizeof kRtNrdRadianceInCs, &m.psoRadianceIn } };
        for (const auto& s : sh) {
            D3D12_COMPUTE_PIPELINE_STATE_DESC d = {}; d.pRootSignature = passes.RootSignature(); d.CS.pShaderBytecode = s.code; d.CS.BytecodeLength = s.size; s.to->Reset();
            if (FAILED(m.device->CreateComputePipelineState(&d, IID_PPV_ARGS(s.to->GetAddressOf())))) return m.Fail("a pipeline of rt_nrd.hlsl");
        }
        m.passRoot = passes.RootSignature();
    }
    Views vw; if (!Decompose(cam, vw)) return false;   // (not a perspective view: nothing is denoised this frame; the caller falls back)
    float ws = (float)vw.wScale; UINT wsBits; memcpy(&wsBits, &ws, 4);
    if (cam.renderW > m.width || cam.renderH > m.height) { snprintf(m.error, sizeof m.error, "the drawn rectangle %ux%u is larger than the %ux%u NRD was started for", cam.renderW, cam.renderH, m.width, m.height); return false; }   // (stays ready: the caller starts it again at the new size, or draws smaller again)
    m.renderW = cam.renderW ? cam.renderW : m.width; m.renderH = cam.renderH ? cam.renderH : m.height;
    for (int k = 0; k < 2; ++k) m.jitter[k] = cam.jitter[k] >= -0.5f && cam.jitter[k] <= 0.5f ? cam.jitter[k] : 0;   // (NRD refuses anything else)
    for (View& v : m.views) { v.rw = (m.renderW + v.ratio - 1) / v.ratio; v.rh = (m.renderH + v.ratio - 1) / v.ratio; }
    for (Guides& v : m.guides) {
        const UINT gw = (m.renderW + v.ratio - 1) / v.ratio, gh = (m.renderH + v.ratio - 1) / v.ratio;
        ID3D12Resource* uav[3] = { v.tex[0].r.Get(), v.tex[1].r.Get(), v.tex[2].r.Get() };
        for (Tex& t : v.tex) Impl::Use(list, t, kWrite);
        ID3D12Resource* srv[6] = { passes.Geo(), nullptr, cam.roughness, nullptr, nullptr, nullptr };
        passes.Custom(list, m.psoGuides.Get(), v.ratio == 1 ? "nrd guides" : "nrd guides (half)", gw, gh, srv, uav, v.ratio | (cam.roughness ? 256u : 0u) | ((cam.shadingNormal & v.ratio) ? 512u : 0u), wsBits, true);
        for (Tex& t : v.tex) Impl::Use(list, t, kRead);
    }
    {
        nrd::CommonSettings c = {};
        auto put = [](float* to, const double* rowMajor) { for (int r = 0; r < 4; ++r) for (int k = 0; k < 4; ++k) to[k * 4 + r] = (float)rowMajor[r * 4 + k]; };   // NRD: column-major storage, column vectors
        put(c.viewToClipMatrix, vw.viewToClip); put(c.viewToClipMatrixPrev, vw.viewToClipPrev); put(c.worldToViewMatrix, vw.worldToView); put(c.worldToViewMatrixPrev, vw.worldToViewPrev);
        c.motionVectorScale[0] = 1; c.motionVectorScale[1] = 1; c.motionVectorScale[2] = 0; c.isMotionVectorInWorldSpace = false;   // the game's: previous UV minus current UV
        c.viewZScale = 1; c.timeDeltaBetweenFrames = cam.frameMs > 0 ? cam.frameMs : 0;
        c.denoisingRange = denoisingRange; c.disocclusionThreshold = disocclusion;
        c.strandThickness = 80e-6f * unitsPerMetre;
        c.frameIndex = cam.frame; m.common = c; m.camReset = cam.reset;
    }
    m.began = true;
    return true;
}
// The camera to a signal's instance, once a frame, before its dispatches are asked for. Its history is dropped when
// the caller says so or when the signal did not run in the frame before (Camera::frame less one): it was switched off for a while.
void Denoiser::Impl::Common(View& v)
{
    nrd::CommonSettings c = common;
    const bool continuous = !camReset && v.ran && v.lastFrame + 1 == c.frameIndex;
    if (!continuous) { v.rwPrev = v.rw; v.rhPrev = v.rh; v.jitterPrev[0] = jitter[0] / v.ratio; v.jitterPrev[1] = jitter[1] / v.ratio; }
    // the textures are v.w x v.h; what was drawn is their top-left v.rw x v.rh (NRD's "rect": it reads, filters and
    // writes only that, and takes UVs and motion vectors as fractions of it)
    c.resourceSize[0] = c.resourceSizePrev[0] = (uint16_t)v.w; c.resourceSize[1] = c.resourceSizePrev[1] = (uint16_t)v.h;
    c.rectSize[0] = (uint16_t)v.rw; c.rectSize[1] = (uint16_t)v.rh; c.rectSizePrev[0] = (uint16_t)v.rwPrev; c.rectSizePrev[1] = (uint16_t)v.rhPrev;
    for (int k = 0; k < 2; ++k) { c.cameraJitter[k] = jitter[k] / v.ratio; c.cameraJitterPrev[k] = v.jitterPrev[k]; v.jitterPrev[k] = c.cameraJitter[k]; }   // in the signal's pixels
    v.rwPrev = v.rw; v.rhPrev = v.rh;
    c.accumulationMode = continuous ? nrd::AccumulationMode::CONTINUE : nrd::AccumulationMode::RESTART;
    nrd::SetCommonSettings(*v.inst, c);   // (INVALID_ARGUMENT only reports settings out of range; none of ours can be)
    v.lastFrame = c.frameIndex; v.ran = true;
}

// The dispatches NRD wants for one signal, run.
bool Denoiser::Impl::Run(ID3D12GraphicsCommandList4* list, rtp::Passes& passes, UINT signal, Tex* external[2], const char* label)
{
    Sig& s = sigs[signal]; View& v = views[s.view];
    const nrd::Identifier id = (nrd::Identifier)signal; const nrd::DispatchDesc* descs = nullptr; uint32_t count = 0;
    if (nrd::GetComputeDispatches(*v.inst, &id, 1, descs, count) != nrd::Result::SUCCESS || !count) return false;
    ID3D12DescriptorHeap* heaps[] = { heap.Get() }; list->SetDescriptorHeaps(1, heaps); list->SetComputeRootSignature(v.root.Get());
    D3D12_GPU_VIRTUAL_ADDRESS constants = 0; bool ok = true; char name[96];
    for (uint32_t i = 0; i < count && ok; ++i) {
        const nrd::DispatchDesc& d = descs[i]; if (d.pipelineIndex >= v.pso.size()) { ok = false; break; }
        const UINT set = setAt; setAt = (setAt + 1) % sets;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = heap->GetCPUDescriptorHandleForHeapStart(); cpu.ptr += (SIZE_T)set * setSize * inc;
        D3D12_GPU_DESCRIPTOR_HANDLE gpu = heap->GetGPUDescriptorHandleForHeapStart(); gpu.ptr += (UINT64)set * setSize * inc;
        UINT nSrv = 0, nUav = 0;
        for (uint32_t k = 0; k < d.resourcesNum && ok; ++k) {
            const nrd::ResourceDesc& r = d.resources[k]; Tex* t = nullptr;
            switch (r.type) {
            case nrd::ResourceType::IN_VIEWZ: t = &v.guide[0]; break;
            case nrd::ResourceType::IN_NORMAL_ROUGHNESS: t = &v.guide[1]; break;
            case nrd::ResourceType::IN_MV: t = &v.guide[2]; break;
            case nrd::ResourceType::IN_PENUMBRA: t = &s.in[0]; break;
            case nrd::ResourceType::IN_TRANSLUCENCY: t = &s.in[1]; break;
            case nrd::ResourceType::OUT_SHADOW_TRANSLUCENCY: t = &s.out[0]; break;
            case nrd::ResourceType::IN_DIFF_RADIANCE_HITDIST: t = external[0]; break;
            case nrd::ResourceType::IN_SPEC_RADIANCE_HITDIST: t = external[1]; break;
            case nrd::ResourceType::OUT_DIFF_RADIANCE_HITDIST: t = &s.out[0]; break;
            case nrd::ResourceType::OUT_SPEC_RADIANCE_HITDIST: t = &s.out[1]; break;
            case nrd::ResourceType::TRANSIENT_POOL: if (r.indexInPool < v.transient.size()) t = &v.transient[r.indexInPool]; break;
            case nrd::ResourceType::PERMANENT_POOL: if (r.indexInPool < v.permanent.size()) t = &v.permanent[r.indexInPool]; break;
            default: break;
            }
            if (!t || !t->r) { snprintf(error, sizeof error, "NRD dispatch '%s' wants resource %s, which this wrapper does not supply", d.name ? d.name : "?", nrd::GetResourceTypeString(r.type)); ok = false; break; }
            const DXGI_FORMAT f = t->r->GetDesc().Format; D3D12_CPU_DESCRIPTOR_HANDLE at = cpu;
            if (r.descriptorType == nrd::DescriptorType::TEXTURE) {
                if (nSrv >= v.maxSrv) { ok = false; break; }
                Use(list, *t, kRead);
                D3D12_SHADER_RESOURCE_VIEW_DESC sv = {}; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture2D.MipLevels = 1; sv.Format = f;
                at.ptr += (SIZE_T)nSrv++ * inc; device->CreateShaderResourceView(t->r.Get(), &sv, at);
            } else {
                if (nUav >= v.maxUav) { ok = false; break; }
                Use(list, *t, kWrite);
                D3D12_UNORDERED_ACCESS_VIEW_DESC uv = {}; uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D; uv.Format = f;
                at.ptr += (SIZE_T)(v.maxSrv + nUav++) * inc; device->CreateUnorderedAccessView(t->r.Get(), nullptr, &uv, at);
            }
        }
        if (!ok) break;
        for (; nSrv < v.maxSrv; ++nSrv) {   // the rest of the table: null views (the shader does not read them)
            D3D12_SHADER_RESOURCE_VIEW_DESC sv = {}; sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D; sv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING; sv.Texture2D.MipLevels = 1; sv.Format = DXGI_FORMAT_R8_UNORM;
            D3D12_CPU_DESCRIPTOR_HANDLE at = cpu; at.ptr += (SIZE_T)nSrv * inc; device->CreateShaderResourceView(nullptr, &sv, at);
        }
        for (; nUav < v.maxUav; ++nUav) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC uv = {}; uv.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D; uv.Format = DXGI_FORMAT_R8_UNORM;
            D3D12_CPU_DESCRIPTOR_HANDLE at = cpu; at.ptr += (SIZE_T)(v.maxSrv + nUav) * inc; device->CreateUnorderedAccessView(nullptr, nullptr, &uv, at);
        }
        if (d.constantBufferData && d.constantBufferDataSize) {
            if (!(d.constantBufferDataMatchesPreviousDispatch && constants) && d.constantBufferDataSize <= cbUsed) {
                cbSlot = (cbSlot + 1) % cbSlots; memcpy(cbAt + (size_t)cbSlot * cbUsed, d.constantBufferData, d.constantBufferDataSize);
                constants = cb->GetGPUVirtualAddress() + (UINT64)cbSlot * cbUsed;
            }
            list->SetComputeRootConstantBufferView(0, constants);
        }
        list->SetPipelineState(v.pso[d.pipelineIndex].Get());
        list->SetComputeRootDescriptorTable(1, gpu);
        list->Dispatch(d.gridWidth, d.gridHeight, 1);
        ++dispatches;
        if (passes.mark) { snprintf(name, sizeof name, "%s %s", label, d.name ? d.name : "dispatch"); passes.mark(list, name); }
    }
    for (int k = 0; k < 2; ++k) { if (s.out[k].r) Use(list, s.out[k], kRead); if (external[k] && external[k]->r) Use(list, *external[k], kRead); }
    passes.Restore(list);
    if (!ok) ready = false;   // (error holds why; nothing further is attempted until Init is called again)
    return ok;
}

bool Denoiser::Shadow(ID3D12GraphicsCommandList4* list, rtp::Passes& passes, UINT signal, const ShadowArgs& a, ID3D12Resource* dest)
{
    Impl& m = *p_; if (!m.ready || !m.began || signal >= m.sigs.size() || !a.trace || !dest) return false;
    Sig& s = m.sigs[signal]; View& v = m.views[s.view]; if (s.desc.kind > SIGMA_SHADOW_TRANSLUCENCY) return false;
    const bool glass = s.desc.kind == SIGMA_SHADOW_TRANSLUCENCY; const char* label = a.label ? a.label : "nrd shadow";
    { ID3D12Resource* uav[3] = { s.in[0].r.Get(), glass ? s.in[1].r.Get() : nullptr, nullptr };
      Impl::Use(list, s.in[0], kWrite); if (glass) Impl::Use(list, s.in[1], kWrite);
      m.Pass(list, passes, m.psoSigmaIn.Get(), label, "in", v, a.trace, nullptr, uav, glass ? 256u : 0u);
      Impl::Use(list, s.in[0], kRead); if (glass) Impl::Use(list, s.in[1], kRead); }
    m.Common(v); nrd::SigmaSettings st = {}; memcpy(st.lightDirection, a.toLight, sizeof st.lightDirection);
    st.maxStabilizedFrameNum = a.frames > nrd::SIGMA_MAX_HISTORY_FRAME_NUM ? nrd::SIGMA_MAX_HISTORY_FRAME_NUM : a.frames;
    if (nrd::SetDenoiserSettings(*v.inst, (nrd::Identifier)signal, &st) != nrd::Result::SUCCESS) return false;
    Tex* none[2] = { nullptr, nullptr };
    if (!m.Run(list, passes, signal, none, label)) return false;
    { ID3D12Resource* uav[3] = { dest, nullptr, nullptr };
      m.Pass(list, passes, m.psoSigmaOut.Get(), label, "out", v, s.out[0].r.Get(), v.guide[0].r.Get(), uav, glass ? 256u : 0u); }
    return true;
}

bool Denoiser::Radiance(ID3D12GraphicsCommandList4* list, rtp::Passes& passes, UINT signal, const RadianceArgs& a, ID3D12Resource* dest, ID3D12Resource* destSpecular)
{
    Impl& m = *p_; if (!m.ready || !m.began || signal >= m.sigs.size() || !a.diffuse || !dest) return false;
    Sig& s = m.sigs[signal]; View& v = m.views[s.view]; if (s.desc.kind != RELAX_DIFFUSE && s.desc.kind != RELAX_DIFFUSE_SPECULAR) return false;
    const bool spec = s.desc.kind == RELAX_DIFFUSE_SPECULAR; if (spec && (!a.specular || !destSpecular)) return false;
    m.Common(v); nrd::RelaxSettings st = {};
    const UINT frames = a.frames > nrd::RELAX_MAX_HISTORY_FRAME_NUM ? nrd::RELAX_MAX_HISTORY_FRAME_NUM : a.frames;
    st.diffuseMaxAccumulatedFrameNum = st.specularMaxAccumulatedFrameNum = frames;
    st.diffuseMaxFastAccumulatedFrameNum = st.specularMaxFastAccumulatedFrameNum = a.fastFrames < frames ? a.fastFrames : frames;
    if (st.historyFixFrameNum > st.diffuseMaxFastAccumulatedFrameNum) st.historyFixFrameNum = st.diffuseMaxFastAccumulatedFrameNum;
    st.atrousIterationNum = a.atrous < 2 ? 2 : a.atrous > 8 ? 8 : a.atrous;
    st.diffusePrepassBlurRadius = a.prepassBlur; st.specularPrepassBlurRadius = a.prepassBlur > 0 ? a.prepassBlur * (50.0f / 30.0f) : 0;
    st.enableAntiFirefly = a.antiFirefly;
    if (nrd::SetDenoiserSettings(*v.inst, (nrd::Identifier)signal, &st) != nrd::Result::SUCCESS) return false;
    Tex inD, inS; inD.r = a.diffuse; inS.r = a.specular; Tex* ext[2] = { &inD, spec ? &inS : nullptr };
    const char* label = a.label ? a.label : "nrd radiance";
    // NRD samples its inputs by UV over its own textures' size, so every texture it sees must have that size: a
    // caller's texture of another size (the passes' are as large as the game's targets, NRD's as the rendered
    // rectangle) is copied into one of NRD's size first.
    for (int k = 0; k < (spec ? 2 : 1); ++k) {
        const D3D12_RESOURCE_DESC d = ext[k]->r->GetDesc(); if (d.Width == v.w && d.Height == v.h) continue;
        if (!s.in[k].r && !m.Make(s.in[k], v.w, v.h, DXGI_FORMAT_R16G16B16A16_FLOAT)) return false;
        ID3D12Resource* uav[3] = { s.in[k].r.Get(), nullptr, nullptr };
        Impl::Use(list, s.in[k], kWrite); m.Pass(list, passes, m.psoRadianceIn.Get(), label, k ? "in (specular)" : "in", v, ext[k]->r.Get(), nullptr, uav, 0); Impl::Use(list, s.in[k], kRead);
        ext[k] = &s.in[k];
    }
    if (!m.Run(list, passes, signal, ext, label)) return false;
    { ID3D12Resource* uav[3] = { dest, nullptr, nullptr };
      m.Pass(list, passes, m.psoRadianceOut.Get(), label, "out", v, s.out[0].r.Get(), v.guide[0].r.Get(), uav, 0); }
    if (spec) { ID3D12Resource* uav[3] = { destSpecular, nullptr, nullptr };
      m.Pass(list, passes, m.psoRadianceOut.Get(), label, "out (specular)", v, s.out[1].r.Get(), v.guide[0].r.Get(), uav, 0); }
    return true;
}

}
#endif

// Offline test of rhi\mv\mv_debug.inl: the views and the fill on synthetic frames, on a Direct3D 11 device of its own
// (hardware, or WARP with -warp). No game, no layer. Build and run: rhi\mv\test\build.ps1 -Run
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <vector>
using Microsoft::WRL::ComPtr;

static void Log(const char* fmt, ...) { va_list a; va_start(a, fmt); printf("    log: "); vprintf(fmt, a); printf("\n"); va_end(a); }
static bool g_key = false;
static SHORT KeyDownState(int) { return g_key ? (SHORT)0x8000 : (SHORT)0; }
struct ContextState11 { explicit ContextState11(ID3D11DeviceContext*) {} ~ContextState11() {} };   // the test has no state to keep

#include "mv_debug.inl"

static ComPtr<ID3D11Device> dev; static ComPtr<ID3D11DeviceContext> ctx;
static int g_checks = 0, g_failed = 0;
static void Check(bool ok, const char* what, double value = 0) { ++g_checks; if (!ok) ++g_failed; printf("  %s  %s (%.6g)\n", ok ? "ok    " : "FAILED", what, value); }

const UINT N = 64;
static ComPtr<ID3D11Texture2D> Tex(DXGI_FORMAT f, UINT bind, const void* data, UINT pitch)
{
    D3D11_TEXTURE2D_DESC d = {}; d.Width = d.Height = N; d.MipLevels = d.ArraySize = 1; d.Format = f; d.SampleDesc.Count = 1; d.BindFlags = bind;
    D3D11_SUBRESOURCE_DATA s = { data, pitch, 0 }; ComPtr<ID3D11Texture2D> t;
    if (FAILED(dev->CreateTexture2D(&d, data ? &s : nullptr, &t))) { printf("CreateTexture2D failed (format %d)\n", (int)f); exit(2); }
    return t;
}
static std::vector<float> Read(ID3D11Texture2D* t, UINT channels)
{
    D3D11_TEXTURE2D_DESC d; t->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> s; dev->CreateTexture2D(&d, nullptr, &s); ctx->CopyResource(s.Get(), t);
    D3D11_MAPPED_SUBRESOURCE m; ctx->Map(s.Get(), 0, D3D11_MAP_READ, 0, &m);
    std::vector<float> out(N * N * channels);
    for (UINT y = 0; y < N; y++) memcpy(&out[y * N * channels], (const char*)m.pData + y * m.RowPitch, N * channels * 4);
    ctx->Unmap(s.Get(), 0); return out;
}
static void Pattern(float x, float y, float* rgba) { rgba[0] = sinf(x * 0.7f) * 0.5f + 0.5f; rgba[1] = cosf(y * 0.5f) * 0.5f + 0.5f; rgba[2] = fmodf(fabsf(x * 13 + y * 7), 32.0f) / 32.0f; rgba[3] = 1; }
static ComPtr<ID3D11Texture2D> Colour(float dx, float dy)
{
    std::vector<float> p(N * N * 4);
    for (UINT y = 0; y < N; y++) for (UINT x = 0; x < N; x++) Pattern((float)x - dx, (float)y - dy, &p[(y * N + x) * 4]);
    return Tex(DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_BIND_SHADER_RESOURCE, p.data(), N * 16);
}
template <class F> static ComPtr<ID3D11Texture2D> Motion(F f)
{
    std::vector<float> p(N * N * 2);
    for (UINT y = 0; y < N; y++) for (UINT x = 0; x < N; x++) f(x, y, &p[(y * N + x) * 2]);
    return Tex(DXGI_FORMAT_R32G32_FLOAT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, p.data(), N * 8);
}
template <class F> static ComPtr<ID3D11Texture2D> Depth(F f)
{
    std::vector<UINT> p(N * N);
    for (UINT y = 0; y < N; y++) for (UINT x = 0; x < N; x++) p[y * N + x] = (UINT)(f(x, y) * 16777215.0 + 0.5);
    return Tex(DXGI_FORMAT_R24G8_TYPELESS, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DEPTH_STENCIL, p.data(), N * 4);
}
static void Step() { g_key = true; MvDebugMode(); g_key = false; MvDebugMode(); }   // one press of the hot key
static std::vector<float> a;
static double Sum3(UINT x0, UINT y0, UINT x1, UINT y1)      // mean of r + g + b over a block of the output
{
    double s = 0; int n = 0;
    for (UINT y = y0; y < y1; y++) for (UINT x = x0; x < x1; x++) { const float* p = &a[(y * N + x) * 4]; s += p[0] + p[1] + p[2]; n++; }
    return s / n;
}
static float Px(UINT x, UINT y, int c) { return a[(y * N + x) * 4 + c]; }

int main(int argc, char** argv)
{
    bool warp = argc > 1 && strcmp(argv[1], "-warp") == 0;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_11_0;
    if (FAILED(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &level, 1, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) { printf("no device\n"); return 2; }
    printf("mv_test on %s\n", warp ? "WARP" : "the hardware adapter");
    const float mvx = -3.0f / N, mvy = 2.0f / N;          // last frame's position is 3 pixels left and 2 down: the picture moved right and up
    auto out = Tex(DXGI_FORMAT_R32G32B32A32_FLOAT, D3D11_BIND_RENDER_TARGET, nullptr, 0);
    auto frame0 = Colour(0, 0), frame1 = Colour(3, -2);
    auto right = Motion([&](UINT, UINT, float* m) { m[0] = mvx; m[1] = mvy; });
    auto zero = Motion([&](UINT, UINT, float* m) { m[0] = 0; m[1] = 0; });
    auto mixed = Motion([&](UINT x, UINT y, float* m) { m[0] = m[1] = 0; if (x >= 40 && y >= 40) { m[0] = 0.25f; m[1] = 0.25f; } if (x == 5 && y == 30) m[0] = NAN; });
    auto depth = Depth([](UINT x, UINT y) { return y < 8 ? 0.005 : (x >= 56 && y < 16 ? 1.0 : 0.5); });   // rows 0-7 first person, a far-plane corner, the rest world
    // the camera motion that equals the vector `right`: previous NDC = NDC + (2*mvx, -2*mvy)
    float camera[16] = { 1, 0, 0, 2 * mvx,  0, 1, 0, -2 * mvy,  0, 0, 1, 0,  0, 0, 0, 1 };
    float still[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };
    MvFrame f; f.depth = depth.Get(); f.output = out.Get();
    ID3D11Device* d = dev.Get(); ID3D11DeviceContext* c = ctx.Get();

    printf("[view 0: off]\n");
    f.motion = right.Get(); f.colour = frame0.Get();
    Check(MvDebugDraw(d, c, f) == 0, "nothing is drawn while the view is off");

    printf("[view 1: vectors]\n"); Step();
    Check(MvDebugMode() == 1, "the hot key steps to view 1", MvDebugMode());
    Check(MvDebugDraw(d, c, f) == 1, "drawn");
    a = Read(out.Get(), 4);
    Check(fabs(Px(0, 0, 0) - Px(63, 63, 0)) < 1e-5 && fabs(Px(0, 0, 1) - Px(30, 9, 1)) < 1e-5, "a uniform vector gives one colour everywhere", Px(0, 0, 0));
    Check(Sum3(0, 0, N, N) > 0.2 && fabs(Px(0, 0, 0) - Px(0, 0, 1)) + fabs(Px(0, 0, 1) - Px(0, 0, 2)) > 0.1, "that colour is a hue, not grey", Sum3(0, 0, N, N));
    printf("          (-3, +2) pixels is drawn as rgb %.3f %.3f %.3f\n", Px(0, 0, 0), Px(0, 0, 1), Px(0, 0, 2));
    f.motion = mixed.Get(); MvDebugDraw(d, c, f); a = Read(out.Get(), 4);
    Check(fabs(Px(20, 20, 0) - 0.08) < 1e-4 && fabs(Px(20, 20, 1) - 0.08) < 1e-4, "an exactly zero vector is dark grey", Px(20, 20, 0));
    Check(Px(5, 30, 0) == 1 && Px(5, 30, 1) == 0 && Px(5, 30, 2) == 1, "a not-a-number vector is magenta");
    Check(Sum3(50, 50, 51, 51) > 0.5, "a 16-pixel vector is bright", Sum3(50, 50, 51, 51));

    printf("[view 2: reprojection error]\n"); Step();
    f.motion = right.Get(); f.colour = frame0.Get(); MvDebugDraw(d, c, f);          // the previous frame
    f.colour = frame1.Get(); MvDebugDraw(d, c, f); a = Read(out.Get(), 4);
    Check(Sum3(4, 4, N - 4, N - 4) < 1e-3, "right vectors: the previous picture lands on this one (mean error of the interior)", Sum3(4, 4, N - 4, N - 4));
    Check(Px(1, 10, 2) == 0.25f && Px(1, 10, 0) == 0, "a previous position outside the picture is dark blue");
    f.colour = frame0.Get(); MvDebugDraw(d, c, f);
    f.motion = zero.Get(); f.colour = frame1.Get(); MvDebugDraw(d, c, f); a = Read(out.Get(), 4);
    Check(Sum3(4, 4, N - 4, N - 4) > 0.5, "zero vectors on a moving picture: the error shows", Sum3(4, 4, N - 4, N - 4));

    printf("[view 3: object motion]\n"); Step();
    f.motion = right.Get(); f.clipToPrevClip = nullptr; MvDebugDraw(d, c, f); a = Read(out.Get(), 4);
    Check(Sum3(0, 16, N, N) > 0.2, "without a camera matrix view 1 is shown", Sum3(0, 16, N, N));
    f.clipToPrevClip = camera; MvDebugDraw(d, c, f); a = Read(out.Get(), 4);
    Check(Sum3(0, 16, N, N) < 2e-3, "vectors equal to the camera's motion: black on the world", Sum3(0, 16, N, N));
    Check(fabs(Px(20, 2, 2) - 0.15) < 1e-4 && Px(20, 2, 0) == 0, "first-person pixels are dim blue");
    f.clipToPrevClip = still; MvDebugDraw(d, c, f); a = Read(out.Get(), 4);
    Check(Sum3(0, 16, N, N) > 0.2, "the same vectors under a still camera: the motion shows", Sum3(0, 16, N, N));
    f.motion = zero.Get(); f.clipToPrevClip = camera; MvDebugDraw(d, c, f); a = Read(out.Get(), 4);
    Check(Sum3(0, 16, N, N) > 0.2, "zero (stale) vectors under a moving camera: they show", Sum3(0, 16, N, N));

    printf("[view 4: coverage]\n"); Step();
    f.motion = mixed.Get(); MvDebugDraw(d, c, f); a = Read(out.Get(), 4);
    Check(Px(20, 20, 0) == 1 && Px(20, 20, 1) == 0, "zero on geometry: red");
    Check(Px(60, 10, 0) == 1 && Px(60, 10, 1) == 1, "zero at the far plane: yellow");
    Check(Px(20, 2, 2) == 1 && Px(20, 2, 0) == 0, "first person: blue");
    Check(Px(50, 50, 1) > 0.5 && Px(50, 50, 0) == 0, "written: green", Px(50, 50, 1));
    Step(); Check(MvDebugMode() == 0, "the hot key returns to off");

    printf("[fill]\n");
    f.motion = mixed.Get(); f.clipToPrevClip = nullptr;
    Check(MvFill(d, c, f) == 0, "without a camera matrix the fill does nothing");
    f.clipToPrevClip = camera;
    Check(MvFill(d, c, f) == 1, "ran");
    auto m = Read(mixed.Get(), 2);
    auto mv = [&](UINT x, UINT y, int ch) { return m[(y * N + x) * 2 + ch]; };
    Check(fabs(mv(20, 20, 0) - mvx) < 1e-5 && fabs(mv(20, 20, 1) - mvy) < 1e-5, "a zero vector on the world takes the camera's motion", mv(20, 20, 0));
    Check(fabs(mv(60, 10, 0) - mvx) < 1e-5, "also at the far plane", mv(60, 10, 0));
    Check(mv(20, 2, 0) == 0 && mv(20, 2, 1) == 0, "first person is left alone");
    Check(mv(50, 50, 0) == 0.25f && mv(50, 50, 1) == 0.25f, "a vector that was written is left alone");
    Check(mv(5, 30, 0) != mv(5, 30, 0), "a not-a-number vector is left alone (the views show it)");
    f.motion = zero.Get(); f.renderWidth = 32; f.renderHeight = 32; MvFill(d, c, f); m = Read(zero.Get(), 2);
    Check(mv(40, 40, 0) == 0 && mv(40, 20, 0) == 0 && mv(20, 40, 1) == 0, "outside the rendered rectangle nothing changes");
    Check(fabs(mv(20, 20, 0) - mvx) < 1e-5 && fabs(mv(20, 20, 1) - mvy) < 1e-5, "inside it the vector is a fraction of the rectangle", mv(20, 20, 0));

    printf("%s: %d checks, %d failed\n", g_failed ? "FAILED" : "PASSED", g_checks, g_failed);
    return g_failed ? 1 : 0;
}

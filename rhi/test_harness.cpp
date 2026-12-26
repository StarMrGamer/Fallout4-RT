// Drives f4rhi.dll the way the game does, without the game: same swap chain description as BSGraphics::CreateD3DAndSwapChain,
// a deferred context executed on the immediate one, Present, ResizeBuffers. Exit code 0 when every step worked and the
// colour drawn is the colour on screen.
//
// The screen checks read pixels at positions worked out from the client rectangle, so the process must be DPI aware:
// without it, on a display scaled above 100%, the position read is not the position meant (the centre of the picture
// was read at its edge, so every check that expects the test triangle in the middle failed while the picture was right).
// Windows hid this from the second run on: after a program has gone exclusive fullscreen once it gets a HIGHDPIAWARE
// compatibility entry for its path, so the same binary failed six ray tracing checks on its first run in a new folder
// and passed afterwards. main() now declares the awareness itself.
// The exclusive-fullscreen checks need the window in the foreground: DXGI leaves fullscreen when another program takes
// the focus. When that happens the checks are reported as "not run" with the name of the window that has the focus.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>
#include <stdlib.h>

typedef HRESULT __stdcall Create_t(IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT, const DXGI_SWAP_CHAIN_DESC*,
                                   IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
static int g_fail, g_notRun;
#define CHECK(what, ok) do { bool ok_ = (ok); printf("%-58s %s\n", what, ok_ ? "ok" : "FAILED"); if (!ok_) ++g_fail; } while (0)

static void Pump() { MSG m; while (PeekMessageA(&m, 0, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); } }

static COLORREF ScreenPixel(HWND w)
{
    RECT r; GetClientRect(w, &r); POINT p = { r.right / 2, r.bottom / 2 }; ClientToScreen(w, &p);
    HDC dc = GetDC(0); COLORREF c = GetPixel(dc, p.x, p.y); ReleaseDC(0, dc); return c;
}

static COLORREF ScreenPixelAt(HWND w, int divX, int divY)   // the pixel at 1/divX, 1/divY of the client area
{
    RECT r; GetClientRect(w, &r); POINT p = { r.right / divX, r.bottom / divY }; ClientToScreen(w, &p);
    HDC dc = GetDC(0); COLORREF c = GetPixel(dc, p.x, p.y); ReleaseDC(0, dc); return c;
}

static bool Frames(ID3D11Device* dev, ID3D11DeviceContext* imm, IDXGISwapChain* sc, const float* colour, int count, UINT sync)
{
    ID3D11Texture2D* bb = 0; ID3D11RenderTargetView* rtv = 0; ID3D11DeviceContext* def = 0; bool ok = true;
    if (FAILED(sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb))) return false;
    ok = SUCCEEDED(dev->CreateRenderTargetView(bb, 0, &rtv)) && SUCCEEDED(dev->CreateDeferredContext(0, &def));
    for (int i = 0; ok && i < count; ++i) {
        def->ClearRenderTargetView(rtv, colour);
        ID3D11CommandList* list = 0;
        ok = SUCCEEDED(def->FinishCommandList(FALSE, &list));
        if (ok) { imm->ExecuteCommandList(list, FALSE); list->Release(); }
        HRESULT hr = sc->Present(sync, 0);
        ok = ok && SUCCEEDED(hr);
        Pump();
    }
    if (def) def->Release(); if (rtv) rtv->Release(); bb->Release();
    imm->ClearState(); imm->Flush();
    return ok;
}

// True when `w` is the foreground window; otherwise prints which window is.
static bool InForeground(HWND w, const char* when)
{
    HWND f = GetForegroundWindow(); if (f == w) return true;
    char title[128] = "", cls[64] = ""; if (f) { GetWindowTextA(f, title, sizeof title); GetClassNameA(f, cls, sizeof cls); }
    printf("%s: the test window is not in the foreground; the foreground window is \"%s\" (class %s)\n", when, title, cls);
    return false;
}
#define CHECK_FS(what, ok, focused) do { bool ok_ = (ok); if (!ok_ && !(focused)) { printf("%-58s %s\n", what, "not run (focus lost)"); ++g_notRun; } \
                                         else { printf("%-58s %s\n", what, ok_ ? "ok" : "FAILED"); if (!ok_) ++g_fail; } } while (0)

int main()
{
    SetProcessDPIAware();   // see the note at the top
    WNDCLASSA wc = {}; wc.lpfnWndProc = DefWindowProcA; wc.hInstance = GetModuleHandleA(0); wc.lpszClassName = "f4rhi_test";
    RegisterClassA(&wc);
    RECT r = { 0, 0, 1280, 720 }; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND w = CreateWindowA("f4rhi_test", "f4rhi test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 60, 60, r.right - r.left, r.bottom - r.top, 0, 0, wc.hInstance, 0);
    SetWindowPos(w, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE); SetForegroundWindow(w); Pump();

    if (!GetEnvironmentVariableA("F4RHI_DEFAULTS", 0, 0)) SetEnvironmentVariableA("F4RHI_DEFAULTS", "0");   // the checks below are written for "nothing set = nothing on" (two devices), not for the play configuration the DLL has built in (options\options.h StartDefaults)
    HMODULE dll = LoadLibraryA("f4rhi.dll");
    CHECK("load f4rhi.dll", dll != 0);
    if (!dll) return 1;
    Create_t* create = (Create_t*)GetProcAddress(dll, "F4RHI_CreateDeviceAndSwapChain");
    int(__stdcall * mode)() = (int(__stdcall*)())GetProcAddress(dll, "F4RHI_Mode");
    int(__stdcall * selfTest)(ID3D11Texture2D*, const float*) = (int(__stdcall*)(ID3D11Texture2D*, const float*))GetProcAddress(dll, "F4RHI_BridgeSelfTest");
    CHECK("exports found", create && mode && selfTest);
    if (!create || !mode || !selfTest) return 1;

    IDXGIFactory* factory = 0; IDXGIAdapter* adapter = 0;
    CreateDXGIFactory(__uuidof(IDXGIFactory), (void**)&factory); factory->EnumAdapters(0, &adapter);

    DXGI_SWAP_CHAIN_DESC d = {};   // as the game fills it
    d.BufferCount = 2; d.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.BufferDesc.Width = 1280; d.BufferDesc.Height = 720;
    d.BufferDesc.RefreshRate.Numerator = 60; d.BufferDesc.RefreshRate.Denominator = 1; d.BufferUsage = 0x430; d.OutputWindow = w;
    d.SampleDesc.Count = 1; d.Windowed = 1; d.SwapEffect = DXGI_SWAP_EFFECT_DISCARD; d.Flags = 2;
    IDXGISwapChain* sc = 0; ID3D11Device* dev = 0; ID3D11DeviceContext* imm = 0; D3D_FEATURE_LEVEL level = (D3D_FEATURE_LEVEL)0x9100;
    HRESULT hr = create(adapter, (D3D_DRIVER_TYPE)0, 0, 0, 0, 0, 7, &d, &sc, &dev, &level, &imm);
    CHECK("create device and swap chain", SUCCEEDED(hr) && sc && dev && imm);
    if (FAILED(hr)) return 1;
    char asked[16] = ""; GetEnvironmentVariableA("F4RHI_MODE", asked, sizeof asked);
    int want = !asked[0] ? 2 : !_stricmp(asked, "on12") ? 1 : 0;
    static const char* names[] = { "Direct3D 11 only", "D3D11On12", "two devices" };
    printf("mode: %s, feature level 0x%x\n", names[mode()], (unsigned)level);
    CHECK("mode is the one asked for", mode() == want);
    factory->MakeWindowAssociation(w, 3);
    if (mode() != 1) {
        int(__stdcall * dlss)() = (int(__stdcall*)())GetProcAddress(dll, "F4RHI_DlssAvailable");
        CHECK("DLSS reports itself available", dlss && dlss() == 1);
    }

    if (mode() == 2) {   // a frame goes Direct3D 11 -> Direct3D 12 -> Direct3D 11 through shared textures and the shared fence
        const float magenta[4] = { 1, 0, 1, 1 }; ID3D11Texture2D* bb = 0;
        sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb);
        CHECK("bridge self test: every call succeeded", selfTest(bb, magenta) == 1);
        bb->Release(); sc->Present(1, 0); Pump(); sc->Present(1, 0);
        Sleep(200); COLORREF m = ScreenPixel(w); printf("screen pixel: r %d g %d b %d\n", GetRValue(m), GetGValue(m), GetBValue(m));
        CHECK("screen shows the colour that crossed both devices", GetRValue(m) > 240 && GetGValue(m) < 16 && GetBValue(m) > 240);
        bool again = true; for (int i = 0; i < 200 && again; ++i) { sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb); again = selfTest(bb, magenta) == 1; bb->Release(); }
        CHECK("200 more round trips", again);

        // ray tracing on the Direct3D 12 device: a triangle in an acceleration structure, one inline ray per pixel
        int(__stdcall * rayTest)(ID3D11Texture2D*) = (int(__stdcall*)(ID3D11Texture2D*))GetProcAddress(dll, "F4RHI_RayTest");
        bool traced = rayTest != 0;
        for (int i = 0; i < 60 && traced; ++i) { sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb); traced = rayTest(bb) == 1; bb->Release(); sc->Present(1, 0); Pump(); }
        CHECK("ray test drawn for 60 frames", traced);
        Sleep(200); COLORREF hit = ScreenPixel(w), miss = ScreenPixelAt(w, 10, 10);
        printf("ray test pixels: centre r %d g %d b %d (expected 0 128 255), corner r %d g %d b %d (expected 64 0 0)\n",
               GetRValue(hit), GetGValue(hit), GetBValue(hit), GetRValue(miss), GetGValue(miss), GetBValue(miss));
        CHECK("rays hit the triangle at distance 1", GetRValue(hit) < 8 && abs(GetGValue(hit) - 128) < 8 && GetBValue(hit) > 247);
        CHECK("rays miss outside the triangle", abs(GetRValue(miss) - 64) < 8 && GetGValue(miss) < 8 && GetBValue(miss) < 8);

        // the depth view, on a depth buffer made the way the game makes its own
        int(__stdcall * depthView)(ID3D11Texture2D*, ID3D11Texture2D*) = (int(__stdcall*)(ID3D11Texture2D*, ID3D11Texture2D*))GetProcAddress(dll, "F4RHI_DepthView");
        D3D11_TEXTURE2D_DESC dd = {}; dd.Width = 1280; dd.Height = 720; dd.MipLevels = 1; dd.ArraySize = 1; dd.Format = DXGI_FORMAT_R24G8_TYPELESS; dd.SampleDesc.Count = 1;
        dd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
        ID3D11Texture2D* depth = 0; ID3D11DepthStencilView* dsv = 0; D3D11_DEPTH_STENCIL_VIEW_DESC vd = {}; vd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; vd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        bool made = SUCCEEDED(dev->CreateTexture2D(&dd, 0, &depth)) && SUCCEEDED(dev->CreateDepthStencilView(depth, &vd, &dsv));
        CHECK("depth buffer like the game's", made && depthView);
        if (made && depthView) {
            imm->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.999f, 0);
            bool drew = true;
            for (int i = 0; i < 120 && drew; ++i) { sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb); drew = depthView(depth, bb) == 1; bb->Release(); sc->Present(1, 0); Pump(); }
            CHECK("depth view drawn for 120 frames", drew);
            Sleep(200); COLORREF g = ScreenPixel(w); printf("screen pixel: r %d g %d b %d (expected about 188 grey)\n", GetRValue(g), GetGValue(g), GetBValue(g));
            CHECK("screen shows the grey for depth 0.999", abs(GetRValue(g) - 188) < 8 && GetRValue(g) == GetGValue(g) && GetGValue(g) == GetBValue(g));
            // the ray-traced alignment view: a triangle at z = 0.5 under an identity camera, against depth 0.5 (agrees) and 0.25 (traced surface behind)
            int(__stdcall * rayView)(ID3D11Texture2D*, ID3D11Texture2D*, const float*, const float*) =
                (int(__stdcall*)(ID3D11Texture2D*, ID3D11Texture2D*, const float*, const float*))GetProcAddress(dll, "F4RHI_RayView");
            const float ident[16] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 }, forward[3] = { 0, 0, 1 };
            for (int pass = 0; pass < 2 && rayView; ++pass) {
                imm->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, pass ? 0.25f : 0.5f, 0);
                bool ok = true;
                for (int k = 0; k < 60 && ok; ++k) { sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb); ok = rayView(depth, bb, ident, forward) == 1; bb->Release(); sc->Present(1, 0); Pump(); }
                Sleep(200); COLORREF c = ScreenPixel(w), e = ScreenPixelAt(w, 10, 10);
                printf("ray view, depth %s: centre r %d g %d b %d, corner r %d g %d b %d\n", pass ? "0.25" : "0.5", GetRValue(c), GetGValue(c), GetBValue(c), GetRValue(e), GetGValue(e), GetBValue(e));
                if (!pass) CHECK("ray view: traced triangle agrees with the depth buffer (green)", ok && GetRValue(c) < 8 && GetGValue(c) > 130 && GetBValue(c) < 8);
                else CHECK("ray view: traced triangle behind the depth buffer (yellow)", ok && GetRValue(c) > 130 && GetGValue(c) > 130 && GetBValue(c) < 8);
                CHECK("ray view: no hit beside the triangle (blue)", GetRValue(e) < 8 && GetGValue(e) < 8 && abs(GetBValue(e) - 153) < 8);
            }
            CHECK("ray view export found", rayView != 0);
            // sun shadows: the surface at depth 0.75 lies behind the triangle; with the sun toward the camera the middle is shadowed, the corner lit
            int(__stdcall * sunView)(ID3D11Texture2D*, ID3D11Texture2D*, const float*, const float*, const float*) =
                (int(__stdcall*)(ID3D11Texture2D*, ID3D11Texture2D*, const float*, const float*, const float*))GetProcAddress(dll, "F4RHI_SunView");
            if (sunView) {
                const float toSun[3] = { 0, 0, -1 };
                imm->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.75f, 0);
                bool ok = true;
                for (int k = 0; k < 60 && ok; ++k) { sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb); ok = sunView(depth, bb, ident, forward, toSun) == 1; bb->Release(); sc->Present(1, 0); Pump(); }
                Sleep(200); COLORREF c = ScreenPixel(w), e = ScreenPixelAt(w, 10, 10);
                printf("sun view: centre r %d g %d b %d (expected about 77 grey), corner r %d g %d b %d (expected about 255 255 230)\n", GetRValue(c), GetGValue(c), GetBValue(c), GetRValue(e), GetGValue(e), GetBValue(e));
                CHECK("sun view: behind the triangle is in shadow", ok && abs(GetRValue(c) - 77) < 10 && abs(GetBValue(c) - 77) < 10);
                CHECK("sun view: beside the triangle is lit", GetRValue(e) > 245 && GetGValue(e) > 245 && abs(GetBValue(e) - 230) < 10);
            }
            CHECK("sun view export found", sunView != 0);
            // the same shadows as a mask multiplied into a light target: a target filled with 0.8 keeps 0.8 where lit and goes to 0 where shadowed
            int(__stdcall * sunMask)(ID3D11Texture2D*, ID3D11RenderTargetView*, const float*, const float*, const float*) =
                (int(__stdcall*)(ID3D11Texture2D*, ID3D11RenderTargetView*, const float*, const float*, const float*))GetProcAddress(dll, "F4RHI_SunMaskTest");
            if (sunMask) {
                const float toSun[3] = { 0, 0, -1 }, fill[4] = { 0.8f, 0.8f, 0.8f, 1 };
                D3D11_TEXTURE2D_DESC ld = dd; ld.Format = DXGI_FORMAT_R8G8B8A8_UNORM; ld.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                ID3D11Texture2D* light = 0; ID3D11RenderTargetView* lightView = 0;
                bool ok = SUCCEEDED(dev->CreateTexture2D(&ld, 0, &light)) && SUCCEEDED(dev->CreateRenderTargetView(light, 0, &lightView));
                for (int k = 0; k < 60 && ok; ++k) {
                    imm->ClearRenderTargetView(lightView, fill); ok = sunMask(depth, lightView, ident, forward, toSun) == 1;
                    sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb); imm->CopyResource(bb, light); bb->Release(); sc->Present(1, 0); Pump();
                }
                Sleep(200); COLORREF c = ScreenPixel(w), e = ScreenPixelAt(w, 10, 10);
                printf("sun mask: centre r %d g %d b %d (expected 0), corner r %d g %d b %d (expected about 204)\n", GetRValue(c), GetGValue(c), GetBValue(c), GetRValue(e), GetGValue(e), GetBValue(e));
                CHECK("sun mask: shadowed light removed", ok && GetRValue(c) < 6 && GetGValue(c) < 6 && GetBValue(c) < 6);
                CHECK("sun mask: lit light kept", abs(GetRValue(e) - 204) < 6 && abs(GetGValue(e) - 204) < 6);
                if (lightView) lightView->Release(); if (light) light->Release();
            }
            CHECK("sun mask export found", sunMask != 0);
            // cut-outs: a square in front of the surface whose texture is clear over its left 3/8 and solid over the rest
            int(__stdcall * cutView)(ID3D11Texture2D*, ID3D11Texture2D*, const float*, const float*, const float*, ID3D11ShaderResourceView*) =
                (int(__stdcall*)(ID3D11Texture2D*, ID3D11Texture2D*, const float*, const float*, const float*, ID3D11ShaderResourceView*))GetProcAddress(dll, "F4RHI_CutoutView");
            if (cutView) {
                const float toSun[3] = { 0, 0, -1 };
                unsigned texels[8]; for (int i = 0; i < 8; ++i) texels[i] = i < 3 ? 0x00ffffffu : 0xffffffffu;
                D3D11_TEXTURE2D_DESC td = {}; td.Width = 8; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                D3D11_SUBRESOURCE_DATA init = { texels, 32, 0 }; ID3D11Texture2D* tex = 0; ID3D11ShaderResourceView* texView = 0;
                bool ok = SUCCEEDED(dev->CreateTexture2D(&td, &init, &tex)) && SUCCEEDED(dev->CreateShaderResourceView(tex, 0, &texView));
                imm->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.75f, 0);
                for (int k = 0; k < 60 && ok; ++k) { sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb); ok = cutView(depth, bb, ident, forward, toSun, texView) == 1; bb->Release(); sc->Present(1, 0); Pump(); }
                Sleep(200); COLORREF c = ScreenPixel(w), e = ScreenPixelAt(w, 4, 2);
                printf("cut-out view: centre r %d g %d b %d (expected about 77 grey), left quarter r %d g %d b %d (expected about 255 255 230)\n", GetRValue(c), GetGValue(c), GetBValue(c), GetRValue(e), GetGValue(e), GetBValue(e));
                CHECK("cut-outs: the solid part of the texture casts a shadow", ok && abs(GetRValue(c) - 77) < 10 && abs(GetBValue(c) - 77) < 10);
                CHECK("cut-outs: the clear part lets the light through", GetRValue(e) > 245 && GetGValue(e) > 245 && abs(GetBValue(e) - 230) < 10);
                if (texView) texView->Release(); if (tex) tex->Release();
            }
            CHECK("cut-out view export found", cutView != 0);
            imm->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.999f, 0);

            // normals and motion vectors, in the formats the game uses, each filled with one value
            int(__stdcall * gbufferView)(int, ID3D11Texture2D*, ID3D11Texture2D*, ID3D11Texture2D*, ID3D11Texture2D*) =
                (int(__stdcall*)(int, ID3D11Texture2D*, ID3D11Texture2D*, ID3D11Texture2D*, ID3D11Texture2D*))GetProcAddress(dll, "F4RHI_GBufferView");
            D3D11_TEXTURE2D_DESC cd = dd; cd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
            ID3D11Texture2D* tex[2] = {}; ID3D11RenderTargetView* view[2] = {};
            const DXGI_FORMAT fmt[2] = { DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_FLOAT };
            const float fill[2][4] = { { 0.25f, 0.75f, 0, 0 }, { 0.01f, -0.01f, 0, 0 } };
            const int want[2][3] = { { 64, 191, 0 }, { 179, 77, 128 } };
            bool made = gbufferView != 0;
            for (int i = 0; i < 2 && made; ++i) { cd.Format = fmt[i]; made = SUCCEEDED(dev->CreateTexture2D(&cd, 0, &tex[i])) && SUCCEEDED(dev->CreateRenderTargetView(tex[i], 0, &view[i])); if (made) imm->ClearRenderTargetView(view[i], fill[i]); }
            CHECK("normals and motion targets like the game's", made);
            for (int i = 0; i < 2 && made; ++i) {
                bool ok = true;
                for (int k = 0; k < 60 && ok; ++k) { sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb); ok = gbufferView(2 + i, depth, tex[0], tex[1], bb) == 1; bb->Release(); sc->Present(1, 0); Pump(); }
                Sleep(200); COLORREF c = ScreenPixel(w);
                printf("%s view pixel: r %d g %d b %d (expected about %d %d %d)\n", i ? "motion" : "normals", GetRValue(c), GetGValue(c), GetBValue(c), want[i][0], want[i][1], want[i][2]);
                CHECK(i ? "motion view shows the filled value" : "normals view shows the filled value",
                      ok && abs(GetRValue(c) - want[i][0]) < 8 && abs(GetGValue(c) - want[i][1]) < 8 && abs(GetBValue(c) - want[i][2]) < 8);
            }
            for (int i = 0; i < 2; ++i) { if (view[i]) view[i]->Release(); if (tex[i]) tex[i]->Release(); }
            // DLSS at the size of the picture (DLAA): grey with no motion must come out grey; then the game's own formats
            struct DlssArgs { ID3D11Texture2D* color; ID3D11Texture2D* depth; ID3D11Texture2D* motion; ID3D11Texture2D* output; float jx, jy, sx, sy; int reset, flags; unsigned rw, rh; };
            int(__cdecl * dlss)(const DlssArgs*) = (int(__cdecl*)(const DlssArgs*))GetProcAddress(dll, "F4RHI_Dlss");
            if (dlss) {
                const DXGI_FORMAT cf[2] = { DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R11G11B10_FLOAT };
                D3D11_TEXTURE2D_DESC td = dd; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
                const float grey[4] = { 0.5f, 0.5f, 0.5f, 1 }, zero[4] = { 0, 0, 0, 0 }, redFill[4] = { 1, 0, 0, 1 };
                ID3D11Texture2D* mv = 0; ID3D11RenderTargetView* mvView = 0; td.Format = DXGI_FORMAT_R16G16_FLOAT;
                bool have = SUCCEEDED(dev->CreateTexture2D(&td, 0, &mv)) && SUCCEEDED(dev->CreateRenderTargetView(mv, 0, &mvView));
                if (have) imm->ClearRenderTargetView(mvView, zero);
                for (int pass = 0; pass < 2 && have; ++pass) {
                    ID3D11Texture2D* col = 0, * out = 0; ID3D11RenderTargetView* colView = 0, * outView = 0; td.Format = cf[pass];
                    bool ok = SUCCEEDED(dev->CreateTexture2D(&td, 0, &col)) && SUCCEEDED(dev->CreateRenderTargetView(col, 0, &colView)) &&
                              SUCCEEDED(dev->CreateTexture2D(&td, 0, &out)) && SUCCEEDED(dev->CreateRenderTargetView(out, 0, &outView));
                    if (ok) { imm->ClearRenderTargetView(colView, grey); imm->ClearRenderTargetView(outView, redFill); }
                    for (int k = 0; k < 30 && ok; ++k) {
                        DlssArgs a = { col, depth, mv, out, 0, 0, 1, 1, k == 0, pass ? 1 | 8 : 0, 0, 0 }; ok = dlss(&a) == 1;
                        sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&bb); if (!pass) imm->CopyResource(bb, out); bb->Release(); sc->Present(1, 0); Pump();
                    }
                    if (!pass) { Sleep(200); COLORREF c = ScreenPixel(w); printf("DLSS output pixel: r %d g %d b %d (expected about 128 grey)\n", GetRValue(c), GetGValue(c), GetBValue(c));
                        CHECK("DLSS: grey in, grey out", ok && abs(GetRValue(c) - 128) < 12 && abs(GetGValue(c) - 128) < 12 && abs(GetBValue(c) - 128) < 12); }
                    else CHECK("DLSS: accepts the game's HDR colour format and depth-stencil", ok);
                    if (colView) colView->Release(); if (outView) outView->Release(); if (col) col->Release(); if (out) out->Release();
                }
                if (mvView) mvView->Release(); if (mv) mv->Release();
            }
            CHECK("DLSS export found", dlss != 0);
            dsv->Release(); depth->Release();
        }
    }

    DXGI_SWAP_CHAIN_DESC got = {};
    CHECK("GetDesc reports what the game asked for", SUCCEEDED(sc->GetDesc(&got)) && got.BufferDesc.Width == 1280 && got.BufferUsage == 0x430);

    const float red[4] = { 1, 0, 0, 1 }, green[4] = { 0, 1, 0, 1 };
    CHECK("120 frames, vsync, deferred context", Frames(dev, imm, sc, red, 120, 1));
    Sleep(200); COLORREF c = ScreenPixel(w); printf("screen pixel: r %d g %d b %d\n", GetRValue(c), GetGValue(c), GetBValue(c));
    CHECK("screen shows red", GetRValue(c) > 240 && GetGValue(c) < 16 && GetBValue(c) < 16);

    SetWindowPos(w, 0, 0, 0, 1616, 939, SWP_NOMOVE | SWP_NOZORDER); Pump();
    hr = sc->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 2);
    CHECK("ResizeBuffers after a window resize", SUCCEEDED(hr));
    sc->GetDesc(&got); printf("size now %ux%u\n", got.BufferDesc.Width, got.BufferDesc.Height);
    CHECK("1500 frames, no vsync", Frames(dev, imm, sc, green, 1500, 0));
    Sleep(200); c = ScreenPixel(w); printf("screen pixel: r %d g %d b %d\n", GetRValue(c), GetGValue(c), GetBValue(c));
    CHECK("screen shows green", GetGValue(c) > 240 && GetRValue(c) < 16 && GetBValue(c) < 16);

    BOOL fs = TRUE;
    CHECK("GetFullscreenState", SUCCEEDED(sc->GetFullscreenState(&fs, 0)) && !fs);

    // what the game does at start-up when bFull Screen=1: fullscreen right after creation, then present with no resize
    const float blue[4] = { 0, 0, 1, 1 };
    bool focused = InForeground(w, "before fullscreen");
    hr = sc->SetFullscreenState(TRUE, 0);
    if (FAILED(hr)) printf("SetFullscreenState(TRUE) -> 0x%08lx\n", (unsigned long)hr);
    CHECK_FS("SetFullscreenState(TRUE)", SUCCEEDED(hr), focused);
    Pump();
    CHECK("120 frames after going fullscreen, no ResizeBuffers", Frames(dev, imm, sc, blue, 120, 1));
    Sleep(300); c = ScreenPixel(w); printf("screen pixel: r %d g %d b %d\n", GetRValue(c), GetGValue(c), GetBValue(c));
    focused = InForeground(w, "after 120 fullscreen frames") && focused;
    CHECK_FS("screen shows blue", GetBValue(c) > 240 && GetRValue(c) < 16 && GetGValue(c) < 16, focused);
    hr = sc->GetFullscreenState(&fs, 0);
    if (FAILED(hr) || !fs) printf("GetFullscreenState -> 0x%08lx, fullscreen %d\n", (unsigned long)hr, (int)fs);
    CHECK_FS("GetFullscreenState reports fullscreen", SUCCEEDED(hr) && fs, focused);
    CHECK("SetFullscreenState(FALSE)", SUCCEEDED(sc->SetFullscreenState(FALSE, 0)));
    CHECK("60 frames after leaving fullscreen", Frames(dev, imm, sc, blue, 60, 1));
    ULONG left = sc->Release(); imm->Release(); dev->Release(); adapter->Release(); factory->Release();
    CHECK("swap chain fully released", left == 0);
    DestroyWindow(w);
    if (g_notRun) printf("%d fullscreen check(s) not run: another window had the focus\n", g_notRun);
    printf(g_fail ? "%d check(s) FAILED\n" : "all checks passed\n", g_fail);
    return g_fail ? 1 : 0;
}

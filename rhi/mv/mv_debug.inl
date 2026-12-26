// Motion-vector debug views and the camera-motion fill (docs/port/CHANGES.md 3.10; dev notes motion_vectors.md, sections 6 and 5.3).
//
// Included into rhi\f4rhi.cpp after ContextState11 (it uses Log, ComPtr, ContextState11, KeyDownState and D3DCompile
// from there) and by rhi\mv\test\mv_test.cpp, which supplies stand-ins. Everything goes through the Direct3D 11
// interface the game uses (in native mode that is the layer), on the thread and at the place of F4RHI_DlssGame, where
// the game's colour, depth (depth target 1) and motion (render target 32) of the frame are in hand.
//
//   int  MvDebugMode();                 0 off, 1..4; Scroll Lock steps through, F4RHI_MVDEBUG=<n> sets the start
//   int  MvDebugDraw(const MvFrame&);   draws the view of MvDebugMode() into f.output; 1 when it drew
//   int  MvFill(const MvFrame&);        rewrites motion where it is exactly zero (and not first person) with the
//                                       camera's motion from depth; needs f.clipToPrevClip; 1 when it ran
//
// Views (all over the rendered rectangle, stretched to the output):
//   1 vectors     hue = direction on screen (red: the surface was to the right last frame, i.e. it moves left; green
//                 down-left ...), brightness = log of the length in input pixels (full at 64 px). Exactly zero: dark
//                 grey. Not a number / infinite: magenta. This is what DLSS is given.
//   2 reprojection error   |previous frame's colour fetched at uv + vector  -  this frame's colour| times 4. Black
//                 where the vector explains the picture. Previous position outside the picture: dark blue.
//                 Both frames carry the game's sub-pixel jitter, so thin edges glow faintly even when all is right.
//   3 object motion   the vector minus the camera's motion computed from depth: black on everything that stands still
//                 in the world whatever the camera does; coloured as in view 1 on what really moves, and on every
//                 vector that is stale or wrong. First-person pixels (depth below depthMin) dim blue: their depth is
//                 not the world camera's. Needs f.clipToPrevClip, else view 1 is shown.
//   4 coverage    exactly-zero vector on geometry: red; exactly zero at the far plane: yellow; first person: blue;
//                 anything else: green scaled by length. With the motion target cleared each frame (game flag
//                 F4RHI_MV_CLEAR) red and yellow are the pixels nothing wrote.

struct MvFrame {
    ID3D11Texture2D* colour = nullptr;     // this frame's colour, before the anti-aliasing pass (may be null for views 1, 3, 4)
    ID3D11Texture2D* depth = nullptr;      // R24G8_TYPELESS or R32_TYPELESS
    ID3D11Texture2D* motion = nullptr;     // R16G16_FLOAT: previous UV minus current UV, fractions of the rendered rectangle
    ID3D11Texture2D* output = nullptr;     // render target the view is drawn into, whole
    UINT renderWidth = 0, renderHeight = 0;   // the rendered rectangle (top left) inside colour/depth/motion; 0: all of it
    float depthMin = 0.01f;                // first-person geometry is drawn into depth 0..depthMin, the world into depthMin..1
    const float* clipToPrevClip = nullptr; // 16 floats, row-major, for column vectors: (x, y, z, 1) in this frame's unjittered
                                           // clip space (x right, y up, z = world depth 0..1) -> the same point's clip position
                                           // a frame ago. Null: no camera motion known.
};

static const char kMvDebugShader[] = R"f4rhi(
cbuffer Args : register(b0) { float4 rect; float4 params; row_major float4x4 clipToPrev; };
// rect: xy = rendered rectangle / texture size, zw = rendered size in pixels. params: x view, y depthMin, z 1 when the
// matrix is valid, w gain of view 2.
Texture2D<float2> tMotion : register(t0);
Texture2D<float> tDepth : register(t1);
Texture2D<float4> tColour : register(t2);
Texture2D<float4> tHistory : register(t3);
SamplerState sPoint : register(s0);
SamplerState sLinear : register(s1);
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
V vs(uint id : SV_VertexID) { V o; o.uv = float2((id << 1) & 2, id & 2); o.pos = float4(o.uv * float2(2, -2) + float2(-1, 1), 0, 1); return o; }
float3 Wheel(float2 v)
{
    float a = atan2(v.y, v.x) / 6.2831853 + 0.5;     // 0..1 round the circle; 0.5 = +x
    float3 k = abs(frac(a + float3(0.5, 0.8333333, 0.1666667)) * 6 - 3);
    return saturate(k - 1);
}
float3 Coded(float2 pixels)
{
    float len = length(pixels);
    return Wheel(pixels) * saturate(log2(1 + len) / log2(65.0));
}
float2 Camera(float2 uv, float depth)
{
    float4 clip = float4(uv.x * 2 - 1, 1 - uv.y * 2, saturate((depth - params.y) / (1 - params.y)), 1);
    float4 was = mul(clipToPrev, clip);
    float2 ndc = was.xy / was.w;
    return float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) - uv;
}
float4 view(V i) : SV_Target
{
    float2 uv = i.uv, at = uv * rect.xy;
    float2 mv = tMotion.SampleLevel(sPoint, at, 0);
    float depth = tDepth.SampleLevel(sPoint, at, 0);
    bool bad = any((asuint(mv) & 0x7f800000) == 0x7f800000);     // by the bits: the compiler folds isnan() away
    bool zero = mv.x == 0 && mv.y == 0;
    bool first = depth < params.y;
    int mode = (int)params.x;
    if (bad) return float4(1, 0, 1, 1);
    if (mode == 3 && params.z == 0) mode = 1;
    if (mode == 2) {
        float2 was = uv + mv;
        if (any(was < 0) || any(was > 1)) return float4(0, 0, 0.25, 1);
        float3 e = abs(tHistory.SampleLevel(sLinear, was * rect.xy, 0).rgb - tColour.SampleLevel(sPoint, at, 0).rgb);
        return float4(e * params.w, 1);
    }
    if (mode == 3) {
        if (first) return float4(0, 0, 0.15, 1);
        return float4(Coded((mv - Camera(uv, depth)) * rect.zw), 1);
    }
    if (mode == 4) {
        if (first) return float4(0, 0, zero ? 1 : 0.4, 1);
        if (zero) return depth >= 1 ? float4(1, 1, 0, 1) : float4(1, 0, 0, 1);
        return float4(0, 0.15 + 0.85 * saturate(log2(1 + length(mv * rect.zw)) / log2(65.0)), 0, 1);
    }
    if (zero) return float4(0.08, 0.08, 0.08, 1);
    return float4(Coded(mv * rect.zw), 1);
}
// The fill: over the whole motion texture. Inside the rendered rectangle a vector that is exactly zero on a pixel that
// is not first person becomes the camera's motion; everything else passes through.
float2 fill(V i) : SV_Target
{
    float2 mv = tMotion.SampleLevel(sPoint, i.uv, 0);
    float2 uv = i.uv / rect.xy;
    if (any(uv > 1) || mv.x != 0 || mv.y != 0) return mv;
    float depth = tDepth.SampleLevel(sPoint, i.uv, 0);
    if (depth < params.y) return mv;
    return Camera(uv, depth);
}
)f4rhi";

static struct MvDebugState {
    bool tried = false, ready = false;
    ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> viewPs, fillPs; ComPtr<ID3D11Buffer> args;
    ComPtr<ID3D11SamplerState> point, linear; ComPtr<ID3D11RasterizerState> raster; ComPtr<ID3D11DepthStencilState> noDepth; ComPtr<ID3D11BlendState> noBlend;
    ComPtr<ID3D11Texture2D> history, scratch; bool historyValid = false;
    long drawn = 0, filled = 0;
} mvdbg;

static bool MvDebugReady(ID3D11Device* device)
{
    if (mvdbg.tried) return mvdbg.ready;
    mvdbg.tried = true;
    ComPtr<ID3DBlob> v, p, f, err; HRESULT hr;
    if (FAILED(hr = D3DCompile(kMvDebugShader, sizeof kMvDebugShader - 1, "mvdebug", nullptr, nullptr, "vs", "vs_5_0", 0, 0, &v, &err)) ||
        FAILED(hr = D3DCompile(kMvDebugShader, sizeof kMvDebugShader - 1, "mvdebug", nullptr, nullptr, "view", "ps_5_0", 0, 0, &p, &err)) ||
        FAILED(hr = D3DCompile(kMvDebugShader, sizeof kMvDebugShader - 1, "mvdebug", nullptr, nullptr, "fill", "ps_5_0", 0, 0, &f, &err))) {
        Log("motion debug: shader -> 0x%08lx %s", hr, err ? (const char*)err->GetBufferPointer() : ""); return false; }
    D3D11_BUFFER_DESC b = {}; b.ByteWidth = 96; b.Usage = D3D11_USAGE_DYNAMIC; b.BindFlags = D3D11_BIND_CONSTANT_BUFFER; b.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    D3D11_SAMPLER_DESC s = {}; s.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT; s.AddressU = s.AddressV = s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; s.MaxLOD = D3D11_FLOAT32_MAX; s.ComparisonFunc = D3D11_COMPARISON_NEVER;
    D3D11_SAMPLER_DESC l = s; l.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    D3D11_RASTERIZER_DESC r = {}; r.FillMode = D3D11_FILL_SOLID; r.CullMode = D3D11_CULL_NONE; r.DepthClipEnable = TRUE;
    D3D11_DEPTH_STENCIL_DESC d = {}; d.DepthEnable = FALSE; d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; d.DepthFunc = D3D11_COMPARISON_ALWAYS;
    D3D11_BLEND_DESC bl = {}; bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (FAILED(hr = device->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &mvdbg.vs)) ||
        FAILED(hr = device->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &mvdbg.viewPs)) ||
        FAILED(hr = device->CreatePixelShader(f->GetBufferPointer(), f->GetBufferSize(), nullptr, &mvdbg.fillPs)) ||
        FAILED(hr = device->CreateBuffer(&b, nullptr, &mvdbg.args)) || FAILED(hr = device->CreateSamplerState(&s, &mvdbg.point)) || FAILED(hr = device->CreateSamplerState(&l, &mvdbg.linear)) ||
        FAILED(hr = device->CreateRasterizerState(&r, &mvdbg.raster)) || FAILED(hr = device->CreateDepthStencilState(&d, &mvdbg.noDepth)) || FAILED(hr = device->CreateBlendState(&bl, &mvdbg.noBlend))) {
        Log("motion debug: objects -> 0x%08lx", hr); return false; }
    return mvdbg.ready = true;
}

static int MvDebugMode()
{
    static int mode = -1; static bool was = false;
    if (mode < 0) { char t[8]; mode = GetEnvironmentVariableA("F4RHI_MVDEBUG", t, sizeof t) ? atoi(t) % 5 : 0; if (mode < 0) mode = 0; }
    bool down = (KeyDownState(VK_SCROLL) & 0x8000) != 0;   // every numpad key is taken (f4rhi.cpp, lighting\ggx_hook.cpp)
    if (down && !was) { mode = (mode + 1) % 5; static const char* names[] = { "off", "1 vectors", "2 reprojection error", "3 object motion (vector minus camera)", "4 coverage" }; Log("motion debug view: %s", names[mode]); }
    was = down;
    return mode;
}

static DXGI_FORMAT MvDepthViewFormat(DXGI_FORMAT f)
{
    switch (f) { case DXGI_FORMAT_R24G8_TYPELESS: case DXGI_FORMAT_D24_UNORM_S8_UINT: return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
                 case DXGI_FORMAT_R32_TYPELESS: case DXGI_FORMAT_D32_FLOAT: return DXGI_FORMAT_R32_FLOAT; case DXGI_FORMAT_R16_TYPELESS: return DXGI_FORMAT_R16_UNORM; default: return f; }
}

// Binds what both passes share and draws one triangle with `ps` into `rtv` (viewport w x h).
static bool MvDebugPass(ID3D11Device* device, ID3D11DeviceContext* c, const MvFrame& f, int mode, ID3D11PixelShader* ps, ID3D11RenderTargetView* rtv, UINT w, UINT h, ID3D11Texture2D* history)
{
    D3D11_TEXTURE2D_DESC md; f.motion->GetDesc(&md); D3D11_TEXTURE2D_DESC dd; f.depth->GetDesc(&dd);
    const UINT rw = f.renderWidth ? f.renderWidth : md.Width, rh = f.renderHeight ? f.renderHeight : md.Height;
    ComPtr<ID3D11ShaderResourceView> motion, depth, colour, hist; HRESULT hr;
    D3D11_SHADER_RESOURCE_VIEW_DESC dv = {}; dv.Format = MvDepthViewFormat(dd.Format); dv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; dv.Texture2D.MipLevels = 1;
    if (FAILED(hr = device->CreateShaderResourceView(f.motion, nullptr, &motion)) || FAILED(hr = device->CreateShaderResourceView(f.depth, &dv, &depth))) {
        static int said = 0; if (said++ < 3) Log("motion debug: views -> 0x%08lx (depth format %d)", hr, (int)dd.Format); return false; }
    if (f.colour) device->CreateShaderResourceView(f.colour, nullptr, &colour);
    if (history) device->CreateShaderResourceView(history, nullptr, &hist);
    D3D11_MAPPED_SUBRESOURCE map;
    if (FAILED(c->Map(mvdbg.args.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) return false;
    float* a = static_cast<float*>(map.pData);
    a[0] = (float)rw / md.Width; a[1] = (float)rh / md.Height; a[2] = (float)rw; a[3] = (float)rh;
    a[4] = (float)mode; a[5] = f.depthMin; a[6] = f.clipToPrevClip ? 1.0f : 0.0f; a[7] = 4.0f;
    if (f.clipToPrevClip) memcpy(a + 8, f.clipToPrevClip, 64); else memset(a + 8, 0, 64);
    c->Unmap(mvdbg.args.Get(), 0);
    ID3D11ShaderResourceView* srv[4] = { motion.Get(), depth.Get(), colour.Get(), hist.Get() }; ID3D11SamplerState* smp[2] = { mvdbg.point.Get(), mvdbg.linear.Get() };
    ID3D11Buffer* cb = mvdbg.args.Get(); D3D11_VIEWPORT v = { 0, 0, (float)w, (float)h, 0, 1 }; D3D11_RECT sc = { 0, 0, (LONG)w, (LONG)h }; const float factor[4] = {};
    c->OMSetRenderTargets(1, &rtv, nullptr); c->OMSetBlendState(mvdbg.noBlend.Get(), factor, 0xffffffff); c->OMSetDepthStencilState(mvdbg.noDepth.Get(), 0);
    c->RSSetState(mvdbg.raster.Get()); c->RSSetViewports(1, &v); c->RSSetScissorRects(1, &sc);
    c->IASetInputLayout(nullptr); c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    c->VSSetShader(mvdbg.vs.Get(), nullptr, 0); c->PSSetShader(ps, nullptr, 0); c->GSSetShader(nullptr, nullptr, 0); c->HSSetShader(nullptr, nullptr, 0); c->DSSetShader(nullptr, nullptr, 0);
    c->PSSetShaderResources(0, 4, srv); c->PSSetSamplers(0, 2, smp); c->PSSetConstantBuffers(0, 1, &cb);
    c->Draw(3, 0);
    ID3D11ShaderResourceView* none[4] = {}; c->PSSetShaderResources(0, 4, none); ID3D11RenderTargetView* noRt = nullptr; c->OMSetRenderTargets(1, &noRt, nullptr);
    return true;
}

// Keeps `mine` a texture like `like` (same size and format), usable as a render target and a shader resource.
static bool MvDebugLike(ID3D11Device* device, ComPtr<ID3D11Texture2D>& mine, ID3D11Texture2D* like, bool* created = nullptr)
{
    D3D11_TEXTURE2D_DESC want; like->GetDesc(&want);
    if (mine) { D3D11_TEXTURE2D_DESC have; mine->GetDesc(&have); if (have.Width == want.Width && have.Height == want.Height && have.Format == want.Format) return true; }
    want.MipLevels = 1; want.ArraySize = 1; want.SampleDesc.Count = 1; want.SampleDesc.Quality = 0; want.Usage = D3D11_USAGE_DEFAULT;
    want.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET; want.CPUAccessFlags = 0; want.MiscFlags = 0;
    mine.Reset(); if (created) *created = true;
    return SUCCEEDED(device->CreateTexture2D(&want, nullptr, &mine));
}

static int MvDebugDraw(ID3D11Device* device, ID3D11DeviceContext* context, const MvFrame& f)
{
    const int mode = MvDebugMode();
    if (!mode || !f.motion || !f.depth || !f.output || !MvDebugReady(device)) return 0;
    if (mode == 2 && !f.colour) return 0;
    D3D11_TEXTURE2D_DESC od; f.output->GetDesc(&od);
    ComPtr<ID3D11RenderTargetView> rtv; if (FAILED(device->CreateRenderTargetView(f.output, nullptr, &rtv))) return 0;
    bool fresh = false;
    if (f.colour && !MvDebugLike(device, mvdbg.history, f.colour, &fresh)) return 0;
    if (fresh) mvdbg.historyValid = false;
    int drew = 0;
    {
        ContextState11 saved(context);
        // the first frame has no previous picture: its own stands in (the view then shows the vectors' length as error)
        if (f.colour && !mvdbg.historyValid) context->CopyResource(mvdbg.history.Get(), f.colour);
        drew = MvDebugPass(device, context, f, mode, mvdbg.viewPs.Get(), rtv.Get(), od.Width, od.Height, f.colour ? mvdbg.history.Get() : nullptr) ? 1 : 0;
        if (f.colour) { context->CopyResource(mvdbg.history.Get(), f.colour); mvdbg.historyValid = true; }
    }
    if (drew && ++mvdbg.drawn % 600 == 1) Log("motion debug view %d: %ld frames; rendered %ux%u into %ux%u; camera matrix %s", mode, mvdbg.drawn, f.renderWidth, f.renderHeight, od.Width, od.Height, f.clipToPrevClip ? "given" : "not given");
    return drew;
}

static int MvFill(ID3D11Device* device, ID3D11DeviceContext* context, const MvFrame& f)
{
    if (!f.motion || !f.depth || !f.clipToPrevClip || !MvDebugReady(device)) return 0;
    if (!MvDebugLike(device, mvdbg.scratch, f.motion)) return 0;
    D3D11_TEXTURE2D_DESC md; f.motion->GetDesc(&md);
    ComPtr<ID3D11RenderTargetView> rtv; if (FAILED(device->CreateRenderTargetView(mvdbg.scratch.Get(), nullptr, &rtv))) return 0;
    int ran = 0;
    {
        ContextState11 saved(context);
        ran = MvDebugPass(device, context, f, 0, mvdbg.fillPs.Get(), rtv.Get(), md.Width, md.Height, nullptr) ? 1 : 0;
        if (ran) context->CopyResource(f.motion, mvdbg.scratch.Get());
    }
    if (ran && ++mvdbg.filled % 600 == 1) Log("motion fill: %ld frames (zero vectors outside first person take the camera's motion)", mvdbg.filled);
    return ran;
}

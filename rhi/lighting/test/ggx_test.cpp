// Offline test of the GGX lighting replacement (rhi/lighting/*.hlsl). Direct3D 11 on the NVIDIA adapter; no game.
//
//   ggx_test.exe <rhi\lighting folder> <folder with the game's shader bytecode and manifest.tsv> <output folder>
//
// The bytecode folder is written by tools/extract_shaders.py and, like the output folder, lives under .local\.
//
// 1. compatibility: every replacement build declares the same signature as the original it stands in for, and only
//    bindings the original declares (constant buffers no larger, same sampler and resource kinds).
// 2. parity: the replacement built with DF_MODEL=0 (the game's own model) gives the same picture as the original
//    bytecode on a random G-buffer (and, for the shadow-mapped lights, random shadow maps). This proves the G-buffer decoding, the constants and the attenuation are read the
//    way the game's shaders read them; the GGX build differs from the parity build only inside the BRDF.
// 3. BRDF: white furnace (energy) and reciprocity, integrated numerically from the shader functions themselves.
// 4. pictures: a grid of spheres over gloss and specular strength, original bytecode beside the GGX build.
#define NOMINMAX
#include "harness.h"

// every build is compiled once (the builds with shadow filters take a while)
static bool BuildOnce(const Variant& v, int model, Bytes& out)
{
    static std::map<std::string, Bytes> made;
    std::string key = v.name + "|" + std::to_string(model);
    auto f = made.find(key);
    if (f == made.end()) { Bytes code; if (!Build(v, model, code)) return false; f = made.emplace(key, std::move(code)).first; }
    out = f->second; return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// 1. compatibility
// ---------------------------------------------------------------------------------------------------------------------
static void TestCompatibility()
{
    Say("\n== 1. signature and binding compatibility (GGX build and parity build against the original) ==");
    for (auto& v : g_variants)
    {
        Declared original = ReadDeclared(v.original);
        for (int model = 1; model >= 0; --model)
        {
            Bytes mine; if (!BuildOnce(v, model, mine)) { Check(false, "%s model %d: does not compile", v.name.c_str(), model); continue; }
            Declared d = ReadDeclared(mine);
            std::string why = original.ok && d.ok ? Compatible(original, d) : "declarations unreadable";
            Check(why.empty(), "%-22s %s id 0x%x model %d: original { %s} mine { %s} %s", v.name.c_str(), v.stage.c_str(), v.ids[0], model,
                  Describe(original).c_str(), Describe(d).c_str(), why.c_str());
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// 2. parity
// ---------------------------------------------------------------------------------------------------------------------
// Shadow maps: an array of three 256 x 256 layers of random depths, bound as t4 (point sampled) and t5 (comparison
// sampled), and the constants the shadow code of each kind of light reads. `set` picks one of two orders of the
// sun's cascade limits (the shaders without blending expect the ranges to overlap the other way round).
static ComPtr<ID3D11ShaderResourceView> MakeShadowMaps(uint32_t seed, bool allLit = false)
{
    const UINT n = 256, layers = 3;
    std::mt19937 rng(seed); std::uniform_real_distribution<float> u(0.0f, 1.0f);
    std::vector<float> depth((size_t)n * n * layers); for (float& d : depth) d = allLit ? 1e9f : u(rng);
    D3D11_TEXTURE2D_DESC d = {}; d.Width = d.Height = n; d.MipLevels = 1; d.ArraySize = layers; d.Format = DXGI_FORMAT_R32_FLOAT; d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init[layers]; for (UINT i = 0; i < layers; ++i) init[i] = { &depth[(size_t)i * n * n], n * 4, 0 };
    ComPtr<ID3D11Texture2D> tex; g_device->CreateTexture2D(&d, init, &tex);
    ComPtr<ID3D11ShaderResourceView> view; g_device->CreateShaderResourceView(tex.Get(), nullptr, &view); return view;
}
// share of the non-zero values of `lit` (the original run with nothing in the shadow maps) that the shadow maps change
static double ShadowedShare(const Picture& lit, const Picture& shadowed)
{
    size_t n = 0, changed = 0;
    for (int k = 0; k < 2; ++k)
    {
        const std::vector<float>& a = k ? lit.specular : lit.diffuse; const std::vector<float>& b = k ? shadowed.specular : shadowed.diffuse;
        for (size_t i = 0; i < a.size(); ++i) { if (i % 4 == 3 || !(fabs(a[i]) > 1e-6f)) continue; ++n; if (fabs(a[i] - b[i]) > 0.02f * fabs(a[i])) ++changed; }
    }
    return n ? (double)changed / n : 0;
}
static int DefineValue(const Variant& v, const char* name)
{
    for (auto& d : Split(v.defines, ';')) { size_t eq = d.find('='); if (d.substr(0, eq) == name) return eq == std::string::npos ? 1 : atoi(d.c_str() + eq + 1); }
    return 0;
}
static void ShadowRows(Scene& s, int kind, int set)
{
    const float texel = 1.0f / 256.0f;
    if (kind == 4)
    {
        s.Row(9, 0, 1.0f, 0, 0.9895f);                                   // slice of the single map; far limit
        if (set == 0) s.Row(10, 0.94f, 0.93f, 0.97f, 0.98f); else s.Row(10, 0.93f, 0.95f, 0.965f, 0.98f);
        s.Row(11, 0.0006f, 0.0001f, 0.00005f, 0.5f); s.Row(12, -0.0001f, 0.0008f, 0.00004f, 0.5f); s.Row(13, 0.0001f, -0.00005f, 0.0009f, 0.05f);
        s.Row(14, 0.0005f, -0.0002f, 0.0001f, 0.45f); s.Row(15, 0.0002f, 0.0007f, -0.00005f, 0.5f); s.Row(16, -0.0001f, 0.0001f, 0.00085f, 0.08f);
        s.Row(17, 0.0004f, 0.0003f, 0, 0.5f); s.Row(18, -0.0003f, 0.0006f, 0.0001f, 0.4f); s.Row(19, 0.00005f, 0.0001f, 0.0008f, 0.1f);
        s.Row(20, 0, 0, texel, texel);
        s.Row(21, 256, 256, 10, 160); s.Row(22, 256, 256, 5, 205); s.Row(23, 256, 256, 20, 140);
        s.Row(24, 6e5f, 0, 0, 0);
        return;
    }
    if (kind == 1) s.Row(13, 0.0002f, -0.0001f, 0.0011f, 0.05f);         // frustum depth 0.15 .. 0.75 over the scene
    else
    {   // paraboloid maps: a rigid transform into the light's frame, in world units
        const float R[3][3] = { { 0.8f, 0.0f, 0.6f }, { 0.36f, 0.8f, -0.48f }, { -0.48f, 0.6f, 0.64f } };
        const float* L = &s.cb2[4];
        for (int i = 0; i < 3; ++i) s.Row(11 + i, R[i][0], R[i][1], R[i][2], -(R[i][0] * L[0] + R[i][1] * L[1] + R[i][2] * L[2]));
        s.Row(14, 0, 0, 0, 1);
    }
    s.Row(15, 0.002f, 0, texel, texel);
    s.Row(19, 4e5f, 0, 0, 0);
}

static void TestParity()
{
    Say("\n== 2. parity: replacement built with the game's model (DF_MODEL=0) against the original bytecode ==");
    Say("   relative error per channel = |a - b| / (1e-4 + max(|a|, |b|)); a pixel channel passes within 1 %%");
    struct Config { const char* name; float ratio, maxGloss; double allowed; } configs[] = {
        { "gloss 0..0.6, full resolution", 1.0f, 0.6f, 0.0 }, { "gloss 0..1, dynamic resolution 0.75", 0.75f, 1.0f, 0.0 } };
    for (auto& config : configs)
    {
        Scene s; RandomScene(s, 384, 256, 1234, config.maxGloss); s.SetRatio(config.ratio);
        ComPtr<ID3D11ShaderResourceView> maps = MakeShadowMaps(77), empty = MakeShadowMaps(0, true);
        int set = (int)(&config - configs);
        {   // where the pixels fall against the sun's cascade limits (NDC z, as the shaders reconstruct it)
            Scene limits; ShadowRows(limits, 4, set); const float* c = &limits.cb2[40]; float farLimit = limits.cb2[39];
            size_t bins[5] = {}, beyond = 0, n = (size_t)s.w * s.h;
            for (size_t i = 0; i < n; ++i)
            {
                float d = s.depth[i * 4], z = d <= 0.01f ? d * 100.0f : d * 1.01f - 0.01f;
                float sorted[4] = { c[0], c[1], c[2], c[3] }; std::sort(sorted, sorted + 4);
                int bin = 0; while (bin < 4 && z >= sorted[bin]) ++bin; ++bins[bin]; if (z >= farLimit) ++beyond;
            }
            Say("   sun cascade limits (%.3f, %.3f, %.3f, %.3f), far limit %.4f: pixels below / between the sorted limits / above: %.1f %% / %.1f %% / %.1f %% / %.1f %% / %.1f %%; beyond the far limit %.1f %%",
                c[0], c[1], c[2], c[3], farLimit, 100.0 * bins[0] / n, 100.0 * bins[1] / n, 100.0 * bins[2] / n, 100.0 * bins[3] / n, 100.0 * bins[4] / n, 100.0 * beyond / n);
        }
        size_t shadowBuilds = 0; double leastShadowed = 1, worstShadow = 0;
        float saved[sizeof s.cb2 / sizeof(float)];
        Say("-- %s (allowed share of channels over 1 %%: %.2f %%)", config.name, config.allowed * 100);
        for (auto& v : g_variants)
        {
            if (v.stage != "ps") continue;
            LightRows(s, v.defines.find("DF_SUN") != std::string::npos);
            Bytes mine; if (!BuildOnce(v, 0, mine)) { Check(false, "%s: does not compile", v.name.c_str()); continue; }
            memcpy(saved, s.cb2, sizeof saved);
            int kind = DefineValue(v, "DF_SHADOW"); char note[96] = "";
            if (kind) ShadowRows(s, kind, set);
            s.shadow = maps;
            Picture a, b; bool ran = RunPs(v.original, s, a) && RunPs(mine, s, b);
            if (ran && kind)
            {   // the same original with nothing in the maps: how much of the picture do the shadows decide?
                s.shadow = empty; Picture lit; ran = RunPs(v.original, s, lit);
                double share = ShadowedShare(lit, a); leastShadowed = std::min(leastShadowed, share); ++shadowBuilds;
                snprintf(note, sizeof note, "; shadow maps change %.0f %% of the lit values", share * 100);
                Check(share > 0.10, "%-22s shadow maps change %.1f %% of the lit values of the original (must be over 10 %% for the comparison to mean anything)", v.name.c_str(), share * 100);
            }
            memcpy(s.cb2, saved, sizeof saved);
            if (!ran) { Check(false, "%s: did not run", v.name.c_str()); continue; }
            Difference d; Compare(a.diffuse, b.diffuse, d); Compare(a.specular, b.specular, d);
            double share = (double)d.over1 / d.count;
            if (kind) worstShadow = std::max(worstShadow, d.worst);
            Check(share <= config.allowed && d.nanMismatch == 0, "%-22s id 0x%-8x over 1 %%: %zu of %zu (%.3f %%), over 5 %%: %zu, NaN mismatches %zu, worst %.3g (%g vs %g)%s",
                  v.name.c_str(), v.ids[0], d.over1, d.count, share * 100, d.over5, d.nanMismatch, d.worst, d.worstA, d.worstB, note);
        }
        Say("   %zu builds with shadow maps: worst relative error %.3g; the shadow maps change at least %.0f %% of the lit values in every one", shadowBuilds, worstShadow, leastShadowed * 100);
    }
}

// The GGX builds with shadow maps against the GGX builds without: with nothing in the maps the sun's shadow factor is
// exactly 1, so the two must give the same picture; with the random maps every lit value must lie between 0 and the
// unshadowed one (the shadow code only ever scales the light).
static void TestShadowGgx()
{
    Say("-- GGX builds with shadow maps against the GGX builds without");
    Scene s; RandomScene(s, 384, 256, 4321, 1.0f); LightRows(s, true); ShadowRows(s, 4, 1);
    ComPtr<ID3D11ShaderResourceView> maps = MakeShadowMaps(78), empty = MakeShadowMaps(0, true);
    struct Pair { const char* shadowed; const char* plain; } pairs[] = { { "sh_202", "sun_spec" }, { "sh_80202", "sun_spec" }, { "sh_20202", "sun_spec_amb" },
        { "sh_24202", "sun_spec_amb_nr" }, { "sh_1100202", "sun_spec" }, { "sh_8200202", "sun_spec" }, { "sh_400202", "sun_spec" }, { "sh_9800202", "sun_spec" } };
    for (auto& p : pairs)
    {
        const Variant* a = Find(p.shadowed); const Variant* b = Find(p.plain); Bytes ca, cb;
        if (!a || !b || !BuildOnce(*a, 1, ca) || !BuildOnce(*b, 1, cb)) { Check(false, "%s / %s: builds missing", p.shadowed, p.plain); continue; }
        Picture lit, plain, shadowed;
        s.shadow = empty; bool ran = RunPs(ca, s, lit) && RunPs(cb, s, plain);
        s.shadow = maps; ran = ran && RunPs(ca, s, shadowed);
        if (!ran) { Check(false, "%s: did not run", p.shadowed); continue; }
        Difference d; Compare(lit.diffuse, plain.diffuse, d); Compare(lit.specular, plain.specular, d);
        // sun only (no ambient): every value scales by the same factor in 0 .. 1.04 (the 0x400000 filter sums 26 terms over 25)
        size_t outside = 0, darker = 0, n = 0; bool ambient = a->defines.find("DF_AMBIENT") != std::string::npos;
        for (int k = 0; k < 2; ++k)
        {
            const std::vector<float>& u = k ? plain.specular : plain.diffuse; const std::vector<float>& v = k ? shadowed.specular : shadowed.diffuse;
            for (size_t i = 0; i < u.size(); ++i)
            {
                if (i % 4 == 3 || !(u[i] > 1e-5f)) continue;
                ++n; if (v[i] < u[i] * 0.98f) ++darker;
                if (!ambient && (v[i] < -1e-6f || v[i] > u[i] * 1.0401f + 1e-6f)) ++outside;
            }
        }
        Check(d.over1 == 0 && d.nanMismatch == 0 && outside == 0 && darker > n / 10, "%-12s (GGX) with empty maps = %s (GGX): %zu of %zu values over 1 %%, worst %.3g; with the random maps %.0f %% of the lit values are darker, %zu outside 0 .. unshadowed",
              p.shadowed, p.plain, d.over1, d.count, d.worst, n ? 100.0 * darker / n : 0.0, outside);
    }
}

// tiled compute shaders ---------------------------------------------------------------------------------------------
struct TiledLight { uint32_t flags; float pos[3]; float radius; float colour[3]; float att[3]; float pad; };
static bool RunCs(const Bytes& code, Scene& s, const float* cb0, ID3D11ShaderResourceView* lights, ID3D11ShaderResourceView* tiles, Picture& out)
{
    ComPtr<ID3D11ComputeShader> cs;
    if (FAILED(g_device->CreateComputeShader(code.data(), code.size(), nullptr, &cs))) { Say("CreateComputeShader failed"); return false; }
    Tex a = MakeTex(s.w, s.h, nullptr, false, true), b = MakeTex(s.w, s.h, nullptr, false, true);
    ComPtr<ID3D11Buffer> c0 = MakeCb(cb0, 7 * 16), c12 = MakeCb(s.cb12, sizeof s.cb12);
    ID3D11Buffer* p0[1] = { c0.Get() }; ID3D11Buffer* p12[1] = { c12.Get() };
    g_context->CSSetConstantBuffers(0, 1, p0); g_context->CSSetConstantBuffers(12, 1, p12);
    ID3D11ShaderResourceView* srvs[8] = { s.tDepth.srv.Get(), s.tAlbedo.srv.Get(), s.tNormal.srv.Get(), nullptr, s.tMaterial.srv.Get(), nullptr, lights, tiles };
    g_context->CSSetShaderResources(0, 8, srvs);
    ID3D11UnorderedAccessView* uavs[2] = { a.uav.Get(), b.uav.Get() };
    g_context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
    g_context->CSSetShader(cs.Get(), nullptr, 0);
    g_context->Dispatch(s.w / 8, s.h / 8, 1);
    ID3D11UnorderedAccessView* none[2] = { nullptr, nullptr }; g_context->CSSetUnorderedAccessViews(0, 2, none, nullptr);
    out.diffuse = ReadBack(a); out.specular = ReadBack(b);
    return true;
}
struct TiledSetup { std::vector<TiledLight> lights; std::vector<uint32_t> tiles; float cb0[28] = {}; ComPtr<ID3D11ShaderResourceView> lightView, tileView; };
static void MakeTiled(Scene& s, TiledSetup& t, uint32_t seed, int maxPerTile)
{
    std::mt19937 rng(seed); std::uniform_real_distribution<float> u(0.0f, 1.0f);
    const uint32_t flagSets[] = { 1, 1 | 16, 1 | 2, 1 | 2 | 16, 1 | 4, 1 | 4 | 16, 1 | 8, 1 | 2 | 4 | 16 };
    t.lights.resize(160);
    for (auto& l : t.lights)
    {
        l.flags = flagSets[(int)(u(rng) * 8) & 7];
        l.pos[0] = (u(rng) * 2 - 1) * 400; l.pos[1] = (u(rng) * 2 - 1) * 300; l.pos[2] = 30 + u(rng) * 900; l.radius = 150 + u(rng) * 700;
        l.colour[0] = u(rng); l.colour[1] = u(rng); l.colour[2] = u(rng);
        l.att[0] = u(rng) * 0.1f; l.att[1] = 0.8f + 0.2f * u(rng); l.att[2] = 0.7f + 1.5f * u(rng); l.pad = 0;
    }
    UINT tx = s.w / 8, ty = s.h / 8;
    t.tiles.assign((size_t)tx * ty * 128, 0);
    for (UINT i = 0; i < tx * ty; ++i)
    {
        float pick = u(rng);
        uint32_t count = pick < 0.15f ? 0 : pick > 0.98f ? 200 : 1 + (uint32_t)(u(rng) * maxPerTile);     // 200: over the 127 the shader uses
        t.tiles[(size_t)i * 128] = count;
        for (uint32_t k = 0; k < 127; ++k) t.tiles[(size_t)i * 128 + 1 + k] = (uint32_t)(u(rng) * 159.99f);
    }
    t.cb0[8] = 160; t.cb0[9] = 1.0f; t.cb0[10] = (float)tx; t.cb0[11] = (float)ty;
    t.cb0[12] = 1.0f / s.w; t.cb0[13] = 1.0f / s.h;
    memcpy(&t.cb0[16], &s.cb2[6 * 4], 48);       // ambient cube rows
    t.lightView = MakeStructured(t.lights.data(), (UINT)t.lights.size(), 48);
    t.tileView = MakeStructured(t.tiles.data(), tx * ty, 512);
}
static void TestTiledParity()
{
    Say("-- tiled compute shaders, gloss 0..0.6, up to 12 lights a tile and some tiles over the limit of 127");
    Scene s; RandomScene(s, 384, 256, 99, 0.6f);
    TiledSetup t; MakeTiled(s, t, 7, 12);
    for (auto& v : g_variants)
    {
        if (v.stage != "cs") continue;
        Bytes mine; if (!Build(v, 0, mine)) { Check(false, "%s: does not compile", v.name.c_str()); continue; }
        Picture a, b; if (!RunCs(v.original, s, t.cb0, t.lightView.Get(), t.tileView.Get(), a) || !RunCs(mine, s, t.cb0, t.lightView.Get(), t.tileView.Get(), b)) { Check(false, "%s: did not run", v.name.c_str()); continue; }
        Difference d; Compare(a.diffuse, b.diffuse, d); Compare(a.specular, b.specular, d);
        double share = (double)d.over1 / d.count;
        Check(share <= 0.0005 && d.nanMismatch == 0, "%-22s id 0x%-8x over 1 %%: %zu of %zu (%.3f %%), over 5 %%: %zu, NaN mismatches %zu, worst %.3g (%g vs %g)",
              v.name.c_str(), v.ids[0], d.over1, d.count, share * 100, d.over5, d.nanMismatch, d.worst, d.worstA, d.worstB);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// 3. BRDF: white furnace and reciprocity
// ---------------------------------------------------------------------------------------------------------------------
static bool RunBrdf(ID3D11PixelShader* ps, UINT w, UINT h, float mode, float strength, std::vector<float>& out)
{
    Tex target = MakeTex(w, h, nullptr, true);
    float cb[8] = { (float)w, (float)h, 0, 0, mode, strength, 512, 512 };
    ComPtr<ID3D11Buffer> buffer = MakeCb(cb, sizeof cb); ID3D11Buffer* p[1] = { buffer.Get() };
    g_context->PSSetConstantBuffers(0, 1, p);
    ID3D11RenderTargetView* rtv[1] = { target.rtv.Get() }; g_context->OMSetRenderTargets(1, rtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)w, (float)h, 0, 1 }; g_context->RSSetViewports(1, &vp);
    g_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST); g_context->IASetInputLayout(nullptr);
    g_context->VSSetShader(g_vs.Get(), nullptr, 0); g_context->PSSetShader(ps, nullptr, 0);
    D3D11_RASTERIZER_DESC rd = {}; rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.ScissorEnable = TRUE; rd.DepthClipEnable = TRUE;
    ComPtr<ID3D11RasterizerState> scissor; g_device->CreateRasterizerState(&rd, &scissor); g_context->RSSetState(scissor.Get());
    // one row of pixels a draw, so that no single draw runs long
    for (UINT y = 0; y < h; ++y)
    {
        D3D11_RECT r = { 0, (LONG)y, (LONG)w, (LONG)y + 1 }; g_context->RSSetScissorRects(1, &r);
        g_context->Draw(3, 0);
        if (mode < 0.5f) g_context->Flush();
    }
    g_context->RSSetState(nullptr);
    ID3D11RenderTargetView* none[1] = { nullptr }; g_context->OMSetRenderTargets(1, none, nullptr);
    out = ReadBack(target);
    return true;
}
static void TestBrdfBuild(bool multiscatter);
static void TestBrdf() { TestBrdfBuild(false); TestBrdfBuild(true); }
static void TestBrdfBuild(bool multiscatter)
{
    Say("\n== 3%s. BRDF: white furnace and reciprocity (functions of ggx_brdf.hlsl, integrated by test/brdf_test.hlsl)%s ==", multiscatter ? "b" : "a", multiscatter ? ", built with GGX_MULTISCATTER" : "");
    const char* tag = multiscatter ? "multiscatter: " : "";
    Bytes code; if (!Compile(g_lighting + "\\test\\brdf_test.hlsl", multiscatter ? "GGX_MULTISCATTER" : "", "ps_5_0", code)) { Check(false, "brdf_test.hlsl does not compile"); return; }
    ComPtr<ID3D11PixelShader> ps; g_device->CreatePixelShader(code.data(), code.size(), nullptr, &ps);
    const UINT W = 24, H = 11;
    Say("white furnace, surface albedo 1: reflected share of the light = specular + diffuse. Columns: view cosine %.3f .. %.3f; rows: gloss 0 .. 1", 0.5 / W, (W - 0.5) / W);
    for (float strength : { 0.0f, 0.25f, 0.5f, 1.0f, 5.0f })
    {
        // strength 5 is outside the game's range: F0 = F90 = 1, a surface that absorbs nothing, where the specular
        // part alone must reflect everything once multiple scattering is counted
        double specLo = 9, specHi = -9;
        std::vector<float> r; RunBrdf(ps.Get(), W, H, 0, strength, r);
        double lo = 9, hi = -9, gameLo = 9, gameHi = -9;
        Say("specular strength %.2f (F0 %.3f):  gloss | GGX alpha | spec min..max | spec+diffuse min..max | the game's model min..max", strength, 0.2 * strength);
        for (UINT y = 0; y < H; ++y)
        {
            double rowLo = 9, rowHi = -9, sLo = 9, sHi = -9, gLo = 9, gHi = -9;
            for (UINT x = 0; x < W; ++x)
            {
                const float* p = &r[((size_t)y * W + x) * 4]; double total = (double)p[0] + p[1] + p[3];
                specLo = std::min(specLo, (double)p[0] + p[3]); specHi = std::max(specHi, (double)p[0] + p[3]);
                rowLo = std::min(rowLo, total); rowHi = std::max(rowHi, total); sLo = std::min(sLo, (double)p[0] + p[3]); sHi = std::max(sHi, (double)p[0] + p[3]);
                gLo = std::min(gLo, (double)p[2]); gHi = std::max(gHi, (double)p[2]);
            }
            double gloss = (double)y / (H - 1), alpha = std::max(sqrt(2.0 / (pow(2.0, 10 * gloss + 1) + 2)), 0.03);
            Say("    %.1f | %.4f | %.4f..%.4f | %.4f..%.4f | %.3f..%.3f", gloss, alpha, sLo, sHi, rowLo, rowHi, gLo, gHi);
            lo = std::min(lo, rowLo); hi = std::max(hi, rowHi); gameLo = std::min(gameLo, gLo); gameHi = std::max(gameHi, gHi);
            if (getenv("GGX_TEST_ROWS") && (y == H - 1 || y == H - 4)) { std::string line = "      spec/diffuse by view cosine:"; for (UINT x = 0; x < W; ++x) { char c[48]; snprintf(c, sizeof c, " %.3f/%.3f", r[((size_t)y * W + x) * 4], r[((size_t)y * W + x) * 4 + 1]); line += c; } Say("%s", line.c_str()); }
        }
        double slack = strength > 4.0f ? 0.03 : 0.01;      // beyond the game's range the 16 x 16 albedo table shows: 2.5 %
        Check(hi <= 1 + slack && lo >= 1 - slack, "%senergy, strength %.2f: specular + diffuse between %.4f and %.4f (must stay within %.2f .. %.2f; the game's model: %.3f .. %.3f)", tag, strength, lo, hi, 1 - slack, 1 + slack, gameLo, gameHi);
        if (strength > 4.0f && multiscatter) Check(specHi <= 1.03 && specLo >= 0.97, "multiscatter: F0 = F90 = 1, specular alone reflects %.4f .. %.4f of the light (must stay within 0.97 .. 1.03)", specLo, specHi);
        if (strength > 4.0f && !multiscatter) Say("    (single bounce only: F0 = F90 = 1, specular alone reflects %.4f .. %.4f; the rest is what GGX_MULTISCATTER adds back)", specLo, specHi);
    }
    for (float strength : { 0.3f, 1.0f })
    {
        std::vector<float> r; RunBrdf(ps.Get(), 256, 256, 1, strength, r);
        double worst = 0, gameWorst = 0, gameMean = 0; size_t n = 256 * 256;
        for (size_t i = 0; i < n; ++i)
        {
            const float* p = &r[i * 4];
            worst = std::max(worst, fabs((double)p[0] - p[1]) / (1e-6 + std::max(p[0], p[1])));
            double g = fabs((double)p[2] - p[3]) / (1e-6 + std::max(p[2], p[3])); gameWorst = std::max(gameWorst, g); gameMean += g / n;
        }
        Check(worst <= 1e-3, "%sreciprocity, strength %.1f: 65,536 random direction pairs and gloss values, worst relative difference f(l,v) vs f(v,l) %.2e (the game's model: worst %.2f, mean %.2f)", tag, strength, worst, gameWorst, gameMean);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// 4. pictures
// ---------------------------------------------------------------------------------------------------------------------
static const int kColumns = 6, kRows = 4, kCell = 128;
static const float kGloss[kColumns] = { 0.0f, 0.2f, 0.4f, 0.6f, 0.8f, 1.0f };
static const float kStrength[kRows] = { 0.1f, 0.25f, 0.5f, 1.0f };

// spheres on a grid: column = gloss, row = specular strength
static void SphereScene(Scene& s, const float* albedoRgb)
{
    UINT w = kColumns * kCell, h = kRows * kCell;
    s.Init(w, h, 0.35f);
    const float Z0 = 1000.0f;
    float cellWorld = 2.0f / s.world.sx * Z0 / kColumns, R = 0.43f * cellWorld;
    for (UINT y = 0; y < h; ++y) for (UINT x = 0; x < w; ++x)
    {
        int cx = x / kCell, cy = y / kCell;
        float c[3]; s.Ray(cx * kCell + kCell / 2, cy * kCell + kCell / 2, c); for (float& v : c) v *= Z0;
        // the grid is laid out on the plane z = Z0 through pixel centres half a pixel off; close enough
        float d[3]; s.Ray(x, y, d); float len = sqrtf(d[0] * d[0] + d[1] * d[1] + 1); for (float& v : d) v /= len;
        float b = d[0] * c[0] + d[1] * c[1] + d[2] * c[2], cc = c[0] * c[0] + c[1] * c[1] + c[2] * c[2] - R * R, disc = b * b - cc;
        if (disc <= 0) continue;
        float t = b - sqrtf(disc);
        float P[3] = { d[0] * t, d[1] * t, d[2] * t }, N[3] = { (P[0] - c[0]) / R, (P[1] - c[1]) / R, (P[2] - c[2]) / R };
        float alb[4] = { albedoRgb[0], albedoRgb[1], albedoRgb[2], 0.0f }, mat[4] = { kGloss[cx], kStrength[cy], 0.0f, 1.0f };
        s.SetPixel(x, y, P, N, alb, mat, false);
    }
    s.Upload();
    std::vector<float> white(16, 1.0f); s.tProjected = MakeTex(2, 2, white.data(), false);
    s.cb12[30 * 4 + 1] = 0.0f;
}
static uint8_t Display(float x)
{
    x = 1.0f - expf(-std::max(x, 0.0f) * 1.6f);                                          // soft shoulder, so highlights keep their shape
    x = x <= 0.0031308f ? 12.92f * x : 1.055f * powf(x, 1.0f / 2.4f) - 0.055f;
    return (uint8_t)(std::min(std::max(x, 0.0f), 1.0f) * 255.0f + 0.5f);
}
struct Pass { const char* variant; bool sun; float row1[4]; float colour[3]; };
static void RenderSpheres(const char* name, const char* title, Scene& s, const std::vector<Pass>& passes)
{
    UINT w = s.w, h = s.h; size_t n = (size_t)w * h;
    std::vector<float> image[2]; image[0].assign(n * 3, 0); image[1].assign(n * 3, 0);
    for (auto& pass : passes)
    {
        const Variant* v = Find(pass.variant); if (!v) { Check(false, "no variant %s", pass.variant); return; }
        memcpy(&s.cb2[4], pass.row1, 16); s.Row(2, pass.colour[0], pass.colour[1], pass.colour[2], 0);
        Bytes ggx; if (!Build(*v, 1, ggx)) return;
        Picture p[2]; if (!RunPs(v->original, s, p[0]) || !RunPs(ggx, s, p[1])) return;
        for (int k = 0; k < 2; ++k) for (size_t i = 0; i < n; ++i) for (int c = 0; c < 3; ++c)
        {   // the game's composite: albedo * 3 * diffuse light + specular light
            float value = s.albedo[i * 4 + c] * 3.0f * p[k].diffuse[i * 4 + c] + p[k].specular[i * 4 + c];
            if (s.covered[i] && value == value) image[k][i * 3 + c] += value;
        }
    }
    const UINT gap = 16; UINT W = w * 2 + gap;
    std::vector<uint8_t> rgb((size_t)W * h * 3, 40);
    for (UINT y = 0; y < h; ++y) for (UINT x = 0; x < w; ++x) for (int k = 0; k < 2; ++k)
    {
        size_t i = (size_t)y * w + x, o = ((size_t)y * W + x + (k ? w + gap : 0)) * 3;
        for (int c = 0; c < 3; ++c) rgb[o + c] = s.covered[i] ? Display(image[k][i * 3 + c]) : 18;
    }
    std::string path = g_out + "\\spheres_" + name + ".png";
    WritePng(path, W, h, rgb);
    Say("\n%s: %s", path.c_str(), title);
    Say("  left the game's shaders (original bytecode), right GGX. Columns: gloss 0, 0.2, 0.4, 0.6, 0.8, 1. Rows: specular strength 0.1, 0.25, 0.5, 1");
    Say("  mean luminance of each sphere, GGX / game (and the brightest pixel, GGX / game):");
    double sumGame = 0, sumGgx = 0;
    for (int cy = 0; cy < kRows; ++cy)
    {
        std::string line = "   ";
        for (int cx = 0; cx < kColumns; ++cx)
        {
            double sum[2] = { 0, 0 }, peak[2] = { 0, 0 }; size_t count = 0;
            for (UINT y = cy * kCell; y < (UINT)(cy + 1) * kCell; ++y) for (UINT x = cx * kCell; x < (UINT)(cx + 1) * kCell; ++x)
            {
                size_t i = (size_t)y * w + x; if (!s.covered[i]) continue; ++count;
                for (int k = 0; k < 2; ++k) { double l = 0.2126 * image[k][i * 3] + 0.7152 * image[k][i * 3 + 1] + 0.0722 * image[k][i * 3 + 2]; sum[k] += l; peak[k] = std::max(peak[k], l); }
            }
            char cell[96]; snprintf(cell, sizeof cell, " %.3f/%.3f (%.1f/%.1f)", sum[1] / count, sum[0] / count, peak[1], peak[0]); line += cell;
            sumGame += sum[0]; sumGgx += sum[1];
        }
        Say("%s", line.c_str());
    }
    Say("  whole picture: GGX / game mean luminance = %.3f", sumGgx / sumGame);
}
static void TestPictures()
{
    Say("\n== 4. pictures ==");
    const float albedo[3] = { 0.42f, 0.27f, 0.18f }, dark[3] = { 0.06f, 0.06f, 0.07f };
    auto norm = [](float x, float y, float z, float* o) { float l = sqrtf(x * x + y * y + z * z); o[0] = x / l; o[1] = y / l; o[2] = z / l; o[3] = 0; };
    Scene s; SphereScene(s, albedo);
    s.Row(3, 0.0f, 1.0f, 1.0f, 0); s.Row(20, 2.0f, 0.5f, 0.5f, 0);
    s.Row(6, 0.02f, 0.08f, -0.02f, 0.42f); s.Row(7, 0.02f, 0.09f, -0.02f, 0.45f); s.Row(8, 0.02f, 0.11f, -0.02f, 0.52f);    // gamma-space ambient, brighter from above
    Pass sun = { "sun_spec", true, {}, { 1.0f, 0.96f, 0.88f } }; norm(-0.45f, 0.55f, -0.70f, sun.row1);
    RenderSpheres("sun", "sun from the upper left, behind the viewer (ids 0x201)", s, { sun });
    Pass sunAmbient = sun; sunAmbient.variant = "sun_spec_amb";
    RenderSpheres("sun_ambient", "the same sun with the ambient cube in one pass (id 0x20201)", s, { sunAmbient });
    Pass ambient = { "ambient", false, {}, { 0, 0, 0 } };
    RenderSpheres("ambient", "ambient cube alone (id 0x20000)", s, { ambient });
    Pass grazing = sun; norm(0.55f, 0.30f, 0.78f, grazing.row1);
    RenderSpheres("sun_grazing", "sun low, in front of the viewer to the right (light skims the spheres) (id 0x201)", s, { grazing });
    Pass point = { "point_spec", false, { -150.0f, 120.0f, 620.0f, 1500.0f }, { 2.2f, 2.0f, 1.7f } };
    RenderSpheres("point", "one point light with specular in front of the grid, up and to the left (id 0x204)", s, { point });
    Pass spot = { "spot_spec", false, { 0.0f, 0.0f, 200.0f, 2500.0f }, { 3.0f, 3.0f, 3.0f } }; s.Row(5, 0, 0, 1, 0.975f);
    RenderSpheres("spot", "one spot light with specular at the viewer, aimed at the grid's centre (id 0x600)", s, { spot });
    Pass fill = { "point", false, { 250.0f, -100.0f, 500.0f, 1800.0f }, { 1.4f, 1.5f, 1.8f } };
    RenderSpheres("point_two", "the point light above plus a second one without the specular flag (ids 0x204, 0x4), and ambient (0x20000)", s, { point, fill, ambient });
    Scene d; SphereScene(d, dark); memcpy(d.cb2, s.cb2, sizeof d.cb2);
    RenderSpheres("dark_sun_ambient", "dark surface (albedo 0.06): sun and ambient (id 0x20201)", d, { sunAmbient });
}

// GGX build of the tiled shader against the GGX build of the pixel shader: one light, the same picture.
static void TestTiledAgainstPixel()
{
    Say("\n== 5. the GGX tiled build against the GGX point-light pixel shader (one light with specular in every tile) ==");
    const float albedo[3] = { 0.42f, 0.27f, 0.18f };
    Scene s; SphereScene(s, albedo);
    TiledSetup t; t.lights.resize(1);
    TiledLight& l = t.lights[0]; l.flags = 1 | 16; l.pos[0] = -150; l.pos[1] = 120; l.pos[2] = 620; l.radius = 1500; l.colour[0] = 2.2f; l.colour[1] = 2.0f; l.colour[2] = 1.7f; l.att[0] = 0; l.att[1] = 1; l.att[2] = 1; l.pad = 0;
    UINT tx = s.w / 8, ty = s.h / 8; t.tiles.assign((size_t)tx * ty * 128, 0); for (UINT i = 0; i < tx * ty; ++i) t.tiles[(size_t)i * 128] = 1;
    t.cb0[8] = 1; t.cb0[9] = 1; t.cb0[10] = (float)tx; t.cb0[11] = (float)ty; t.cb0[12] = 1.0f / s.w; t.cb0[13] = 1.0f / s.h;
    t.lightView = MakeStructured(t.lights.data(), 1, 48); t.tileView = MakeStructured(t.tiles.data(), tx * ty, 512);
    s.Row(1, l.pos[0], l.pos[1], l.pos[2], l.radius); s.Row(2, l.colour[0], l.colour[1], l.colour[2], 0); s.Row(3, 0, 1, 1, 0);
    const Variant* cs = Find("tiled"); const Variant* ps = Find("point_spec"); Bytes a, b;
    if (!cs || !ps || !Build(*cs, 1, a) || !Build(*ps, 1, b)) { Check(false, "builds missing"); return; }
    Picture pa, pb; if (!RunCs(a, s, t.cb0, t.lightView.Get(), t.tileView.Get(), pa) || !RunPs(b, s, pb)) { Check(false, "did not run"); return; }
    // the compute shader takes the pixel's corner for its position, the pixel shader its centre: compare loosely,
    // and only pixels on a sphere, where the light is not cut off
    double sumA = 0, sumB = 0; size_t n = (size_t)s.w * s.h;
    for (size_t i = 0; i < n; ++i) if (s.covered[i]) for (int c = 0; c < 3; ++c) { sumA += pa.diffuse[i * 4 + c] * 3 + pa.specular[i * 4 + c]; sumB += pb.diffuse[i * 4 + c] * 3 + pb.specular[i * 4 + c]; }
    Check(fabs(sumA / sumB - 1) < 0.01, "summed light over the sphere grid: tiled %.1f, pixel shader %.1f (ratio %.4f)", sumA, sumB, sumA / sumB);
}

int main(int argc, char** argv)
{
    if (argc < 4) { printf("usage: ggx_test <rhi\\lighting> <bytecode folder> <output folder>\n"); return 2; }
    char full[MAX_PATH];
    GetFullPathNameA(argv[1], MAX_PATH, full, nullptr); g_lighting = full;
    GetFullPathNameA(argv[2], MAX_PATH, full, nullptr); g_shaders = full;
    GetFullPathNameA(argv[3], MAX_PATH, full, nullptr); g_out = full;
    CreateDirectoryA(g_out.c_str(), nullptr);
    g_report = fopen((g_out + "\\report.txt").c_str(), "w");
    if (!CreateDevice()) { Say("no Direct3D 11 device"); return 1; }
    static const char vs[] = "float4 main(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.5, 1.0); }";
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(vs, sizeof vs - 1, "vs", nullptr, nullptr, "main", "vs_5_0", 0, 0, &code, &errors))) { Say("vertex shader failed"); return 1; }
    g_device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_vs);
    D3D11_SAMPLER_DESC sd = {}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
    g_device->CreateSamplerState(&sd, &g_point); sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; g_device->CreateSamplerState(&sd, &g_linear);
    sd.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT; sd.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL; g_device->CreateSamplerState(&sd, &g_compare);
    if (!LoadVariants()) return 1;
    Say("%zu replacement builds from variants.tsv", g_variants.size());
    TestCompatibility();
    TestParity();
    TestShadowGgx();
    TestTiledParity();
    TestBrdf();
    TestPictures();
    TestTiledAgainstPixel();
    HRESULT removed = g_device->GetDeviceRemovedReason();
    Check(removed == S_OK, "device still present at the end (0x%08x)", (unsigned)removed);
    Say("\n%s: %d failure(s)", g_failures ? "FAILED" : "ALL PASSED", g_failures);
    if (g_report) fclose(g_report);
    return g_failures ? 1 : 0;
}

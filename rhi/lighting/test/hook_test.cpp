// Offline test of rhi/lighting/ggx_hook.cpp on a Direct3D 11 device (NVIDIA adapter); no game.
//
//   hook_test.exe <rhi\lighting> <folder with the game's shader bytecode> <output folder> <mode 1|2> [packs]
//
// The hook is attached to the device the way f4rhi.cpp would attach it; then every light, tiled-light and composite
// shader of the game is created through the device, as the game does when it loads its shader package.
// mode 1 (F4RHI_GGX=1): the object the caller gets back is the replacement: a picture drawn with "the original" equals
//         the picture drawn with the replacement bytecode, value for value.
// mode 2 (F4RHI_GGX=2): the caller gets the original back; what is bound follows Ggx_Select: state 0 draws the game's
//         picture (equal to the parity build), state n draws set n - 1's picture, on the immediate context and on a
//         deferred one.
#define NOMINMAX
#include "harness.h"
#include "../ggx_hook.h"

static void LogLine(const char* line) { Say("    [hook] %s", line); }

static bool Same(const Picture& a, const Picture& b, double* worst = nullptr)
{
    Difference d; Compare(a.diffuse, b.diffuse, d); Compare(a.specular, b.specular, d);
    if (worst) *worst = d.worst;
    return d.worst == 0 && d.nanMismatch == 0;
}

int main(int argc, char** argv)
{
    if (argc < 5) { printf("usage: hook_test <rhi\\lighting> <bytecode folder> <output folder> <mode 1|2> [packs]\n"); return 2; }
    char full[MAX_PATH];
    GetFullPathNameA(argv[1], MAX_PATH, full, nullptr); g_lighting = full;
    GetFullPathNameA(argv[2], MAX_PATH, full, nullptr); g_shaders = full;
    GetFullPathNameA(argv[3], MAX_PATH, full, nullptr); g_out = full;
    int mode = atoi(argv[4]);
    CreateDirectoryA(g_out.c_str(), nullptr);
    g_report = fopen((g_out + (mode == 2 ? "\\hook_report_2.txt" : "\\hook_report_1.txt")).c_str(), "w");
    SetEnvironmentVariableA("F4RHI_GGX", argv[4]);
    SetEnvironmentVariableA("F4RHI_GGX_PACKS", argc > 5 ? argv[5] : nullptr);
    SetEnvironmentVariableA("F4RHI_GGX_SET", nullptr);
    if (!CreateDevice()) { Say("no Direct3D 11 device"); return 1; }
    static const char vs[] = "float4 main(uint id : SV_VertexID) : SV_Position { return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.5, 1.0); }";
    ComPtr<ID3DBlob> code, errors;
    if (FAILED(D3DCompile(vs, sizeof vs - 1, "vs", nullptr, nullptr, "main", "vs_5_0", 0, 0, &code, &errors))) { Say("vertex shader failed"); return 1; }
    g_device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &g_vs);
    D3D11_SAMPLER_DESC sd = {}; sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT; sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP; sd.MaxLOD = D3D11_FLOAT32_MAX;
    g_device->CreateSamplerState(&sd, &g_point); sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR; g_device->CreateSamplerState(&sd, &g_linear);
    if (!LoadVariants()) return 1;

    Say("== hook, F4RHI_GGX=%d ==", mode);
    int got = Ggx_Init(LogLine);
    Check(got == mode, "Ggx_Init reads the mode (%d) and finds %d set(s) of replacement shaders", mode, Ggx_Sets());
    if (!Ggx_Sets()) { Say("no sets: build with the table (make_table.ps1)"); return 1; }
    Ggx_Attach(g_device.Get(), g_context.Get());

    // every shader of the three families, created the way the game creates them
    std::vector<ComPtr<ID3D11DeviceChild>> kept; int files = 0, failed = 0;
    WIN32_FIND_DATAA fd; HANDLE find = FindFirstFileA((g_shaders + "\\*.dxbc").c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE)
    {
        do
        {
            std::string name = fd.cFileName; bool cs = name.find("_cs_") != std::string::npos, ps = name.find("_ps_") != std::string::npos;
            if (!cs && !ps) continue;
            Bytes b; if (!ReadFile(g_shaders + "\\" + name, b)) continue;
            ++files; HRESULT hr;
            if (cs) { ComPtr<ID3D11ComputeShader> s; hr = g_device->CreateComputeShader(b.data(), b.size(), nullptr, &s); kept.push_back(s); }
            else { ComPtr<ID3D11PixelShader> s; hr = g_device->CreatePixelShader(b.data(), b.size(), nullptr, &s); kept.push_back(s); }
            if (FAILED(hr)) ++failed;
        } while (FindNextFileA(find, &fd));
        FindClose(find);
    }
    unsigned seen = 0, expected = 0, created = 0, refused = 0; Ggx_Stats(&seen, &expected, &created, &refused);
    Check(files > 0 && failed == 0, "%d pixel and compute shaders of the game created through the hooked device, %d failed", files, failed);
    Check(expected >= g_variants.size(), "the sets name %u distinct originals (variants.tsv has %zu builds; the rest are composite builds)", expected, g_variants.size());
    Check(seen == expected, "%u of %u expected shaders were recognised by hash", seen, expected);
    Check(refused == 0 && created >= seen, "%u replacement shaders created, %u refused by the device", created, refused);

    // pictures: the light builds without shadow maps (the inputs RunPs binds are enough for them)
    int compared = 0, exact = 0, gameOk = 0, differs = 0, setOk = 0; double worstGame = 0;
    for (const Variant& v : g_variants)
    {
        if (v.stage != "ps" || v.defines.find("DF_SHADOW") != std::string::npos) continue;
        Scene s; RandomScene(s, 96, 64, 4242u + (uint32_t)compared, 1.0f); LightRows(s, v.defines.find("DF_SUN") != std::string::npos);
        const void* r = nullptr; size_t rn = 0; const char* name = nullptr;
        if (!Ggx_Lookup(0, v.original.data(), v.original.size(), 0, &r, &rn, &name)) { Check(false, "%s: no replacement in set 0", v.name.c_str()); continue; }
        Bytes replacement((const uint8_t*)r, (const uint8_t*)r + rn);
        Picture direct, hooked; RunPs(replacement, s, direct);
        ++compared;
        if (mode == 1)
        {
            RunPs(v.original, s, hooked);
            if (Same(direct, hooked)) ++exact; else Say("    %s: differs", v.name.c_str());
            continue;
        }
        Ggx_Select(1); RunPs(v.original, s, hooked);
        if (Same(direct, hooked)) ++exact; else Say("    %s: state 1 differs from the replacement", v.name.c_str());
        Ggx_Select(0); Picture game, parity; RunPs(v.original, s, game);
        Bytes pb; double w = 0;
        if (Build(v, 0, pb)) { RunPs(pb, s, parity); Difference d; Compare(game.diffuse, parity.diffuse, d); Compare(game.specular, parity.specular, d); w = d.worst; if (d.over1 == 0 && d.nanMismatch == 0) ++gameOk; worstGame = std::max(worstGame, w); }
        if (!Same(game, hooked)) ++differs; else Say("    %s: the game's picture and the replacement's are equal", v.name.c_str());
        if (Ggx_Sets() > 1)
        {
            Ggx_Select(2); Picture second, secondDirect; RunPs(v.original, s, second);
            if (Ggx_Lookup(0, v.original.data(), v.original.size(), 1, &r, &rn, &name)) { Bytes b2((const uint8_t*)r, (const uint8_t*)r + rn); RunPs(b2, s, secondDirect); if (Same(second, secondDirect)) ++setOk; }
        }
    }
    Check(compared > 0 && exact == compared, "%d light builds: drawing with the game's shader bound gives the replacement's picture exactly in %d", compared, exact);
    if (mode == 2)
    {
        Check(gameOk == compared, "state 0: the game's own picture (equal to the parity build, worst relative difference %.1e) in %d of %d", worstGame, gameOk, compared);
        Check(differs >= compared - 2, "state 0 and state 1 give different pictures in %d of %d (point_nr and spot_nr are n.l in both models: no specular, roughness ignored)", differs, compared);
        if (Ggx_Sets() > 1) Check(setOk == compared, "state 2: the second set's picture exactly in %d of %d", setOk, compared);
        // what is bound, immediate and deferred context
        const Variant* v = Find("sun_spec"); ComPtr<ID3D11PixelShader> ps; g_device->CreatePixelShader(v->original.data(), v->original.size(), nullptr, &ps);
        ComPtr<ID3D11DeviceContext> deferred; g_device->CreateDeferredContext(0, &deferred);
        for (ID3D11DeviceContext* c : { g_context.Get(), deferred.Get() })
        {
            if (!c) { Check(false, "no deferred context"); continue; }
            Ggx_Select(1); c->PSSetShader(ps.Get(), nullptr, 0); ComPtr<ID3D11PixelShader> bound1; c->PSGetShader(&bound1, nullptr, nullptr);
            Ggx_Select(0); c->PSSetShader(ps.Get(), nullptr, 0); ComPtr<ID3D11PixelShader> bound0; c->PSGetShader(&bound0, nullptr, nullptr);
            Ggx_Select(1); ID3D11DeviceChild* want = Ggx_Resolve(ps.Get());
            Check(bound0.Get() == ps.Get() && bound1.Get() != ps.Get() && bound1.Get() == want,
                  "%s context: state 0 binds the game's shader, state 1 binds the replacement", c == g_context.Get() ? "immediate" : "deferred");
            Ggx_Select(0); c->PSSetShader(nullptr, nullptr, 0);
        }
        // the tiled compute shader
        const Variant* t = Find("tiled"); ComPtr<ID3D11ComputeShader> cs; g_device->CreateComputeShader(t->original.data(), t->original.size(), nullptr, &cs);
        Ggx_Select(1); g_context->CSSetShader(cs.Get(), nullptr, 0); ComPtr<ID3D11ComputeShader> csBound; g_context->CSGetShader(&csBound, nullptr, nullptr);
        Check(csBound.Get() != cs.Get() && csBound.Get() == Ggx_Resolve(cs.Get()), "compute: state 1 binds the replacement of the tiled-light shader");
        Ggx_Select(0); g_context->CSSetShader(nullptr, nullptr, 0);
    }
    for (int i = 0; i < 130; ++i) Ggx_Frame();      // the log line of frame 120
    HRESULT removed = g_device->GetDeviceRemovedReason();
    Check(removed == S_OK, "device still present at the end (0x%08x)", (unsigned)removed);
    Say("\n%s: %d failure(s)", g_failures ? "FAILED" : "ALL PASSED", g_failures);
    if (g_report) fclose(g_report);
    return g_failures ? 1 : 0;
}

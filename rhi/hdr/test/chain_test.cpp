// chain_test.cpp: the HDR output hook (rhi\hdr\hdr_hook.h) and the GGX hook (rhi\lighting\ggx_hook.cpp) on the same
// entry of one device's function table (ID3D11Device::CreatePixelShader, entry 15), in both orders of installation.
//
//   rhi\out\hdr\chain_test.exe <1|2> <folder for the pack file>     1: HDR first, then GGX. 2: GGX first, then HDR.
//
// No graphics card and no game data: the "device" is a function table of this file's own, the "shaders" are byte
// strings, and the GGX pack is written here with one row for one of them. What reaches the device's own function is
// recorded and compared. One order a process: the GGX hook remembers the first original of a table entry for good.
// Built and run (both orders) by rhi\hdr\test\build.ps1.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <string>
#include <vector>
#include "../hdr_hook.h"
#include "../../lighting/ggx_hook.h"

static int g_pass = 0, g_fail = 0;
static void Check(bool ok, const char* f, ...) { char b[1024]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); printf("%s  %s\n", ok ? "PASS" : "FAIL", b); (ok ? g_pass : g_fail)++; }
static void SayLine(const char* line) { printf("      %s\n", line); }
static void SayFmt(const char* f, ...) { char b[1024]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); printf("      %s\n", b); }

// ---- the stand-in device ----------------------------------------------------------------------------------------------
static std::vector<std::string> g_reached;   // what the device's own CreatePixelShader was given, call by call
static long g_computeReached = 0;
static HRESULT STDMETHODCALLTYPE BaseCreatePixel(ID3D11Device*, const void* code, SIZE_T size, ID3D11ClassLinkage*, ID3D11PixelShader** out)
{
    g_reached.emplace_back(static_cast<const char*>(code), size); if (out) *out = reinterpret_cast<ID3D11PixelShader*>(static_cast<size_t>(0x1000 + g_reached.size())); return S_OK;
}
static HRESULT STDMETHODCALLTYPE BaseCreateCompute(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11ComputeShader** out)
{
    ++g_computeReached; if (out) *out = reinterpret_cast<ID3D11ComputeShader*>(static_cast<size_t>(0x2000)); return S_OK;
}
static void STDMETHODCALLTYPE BaseOther() {}
static void* g_table[64];
struct FakeDevice { void** table; };

static std::string Bytes(const char* tag, size_t n) { std::string s(n, '\0'); for (size_t i = 0; i < n; ++i) s[i] = (char)(tag[i % strlen(tag)] + (i / strlen(tag)) * 7); return s; }
static unsigned long long Fnv(const std::string& s) { return HdrFnv(s.data(), s.size()); }
static std::string Create(ID3D11Device* d, const std::string& code, size_t* calls)
{
    typedef HRESULT (STDMETHODCALLTYPE* Fn)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11PixelShader**);
    const size_t before = g_reached.size(); ID3D11PixelShader* out = nullptr;
    HRESULT hr = reinterpret_cast<Fn>((*reinterpret_cast<void***>(d))[15])(d, code.data(), code.size(), nullptr, &out);
    *calls = g_reached.size() - before; if (FAILED(hr) || !out || !*calls) return std::string();
    return g_reached.back();
}

int main(int argc, char** argv)
{
    if (argc < 3 || (argv[1][0] != '1' && argv[1][0] != '2')) { printf("usage: chain_test <1|2> <folder for the pack file>\n"); return 2; }
    const bool hdrFirst = argv[1][0] == '1';
    printf("== the HDR hook and the GGX hook on one CreatePixelShader entry: %s\n", hdrFirst ? "HDR installed first, GGX second" : "GGX installed first, HDR second");
    for (void*& e : g_table) e = (void*)BaseOther; g_table[15] = (void*)BaseCreatePixel; g_table[18] = (void*)BaseCreateCompute;
    FakeDevice fake = { g_table }; ID3D11Device* device = reinterpret_cast<ID3D11Device*>(&fake);

    // the "game's" shaders and their replacements (byte strings; the hooks never look inside)
    const std::string gameGgx = Bytes("light", 400), ggxNew = Bytes("GGX-replacement", 96), unknown = Bytes("other", 300), both = Bytes("both", 512), ggxBoth = Bytes("GGX-for-both", 64);
    const std::string gameHdr[3] = { Bytes("tonemap", 1772), Bytes("tonemapfade", 1848), both };
    const std::string hdrNew[3] = { Bytes("HDR-tonemap", 200), Bytes("HDR-fade", 220), Bytes("HDR-for-both", 240) };

    // a GGX pack with two rows: gameGgx, and `both` (a shader both tables know: no real shader is, see hdr_hook.h)
    std::string pack = std::string(argv[2]) + "\\chain_test.pack";
    {
#pragma pack(push, 1)
        struct Row { unsigned long long originalHash; unsigned originalSize, compute, offset, size; char name[40]; } rows[2] = {};
#pragma pack(pop)
        const unsigned count = 2, base = 12 + sizeof rows;
        rows[0].originalHash = Fnv(gameGgx); rows[0].originalSize = (unsigned)gameGgx.size(); rows[0].offset = base; rows[0].size = (unsigned)ggxNew.size(); strcpy_s(rows[0].name, "light");
        rows[1].originalHash = Fnv(both); rows[1].originalSize = (unsigned)both.size(); rows[1].offset = base + (unsigned)ggxNew.size(); rows[1].size = (unsigned)ggxBoth.size(); strcpy_s(rows[1].name, "both");
        FILE* f = nullptr; if (fopen_s(&f, pack.c_str(), "wb") || !f) { printf("FAIL  cannot write %s\n", pack.c_str()); return 1; }
        fwrite("GGXPACK1", 1, 8, f); fwrite(&count, 4, 1, f); fwrite(rows, sizeof rows, 1, f); fwrite(ggxNew.data(), 1, ggxNew.size(), f); fwrite(ggxBoth.data(), 1, ggxBoth.size(), f); fclose(f);
    }
    SetEnvironmentVariableA("F4RHI_GGX", "1"); SetEnvironmentVariableA("F4RHI_GGX_PACKS", pack.c_str()); SetEnvironmentVariableA("F4RHI_GGX_SET", nullptr);

    static HdrHookRow rows[3]; for (int i = 0; i < 3; ++i) { rows[i] = { Fnv(gameHdr[i]), gameHdr[i].size(), i == 0 ? "tonemap" : i == 1 ? "tonemap with fade" : "both" };
        D3DCreateBlob(hdrNew[i].size(), &g_hdrHook.blob[i]); if (g_hdrHook.blob[i]) memcpy(g_hdrHook.blob[i]->GetBufferPointer(), hdrNew[i].data(), hdrNew[i].size()); }
    g_hdrHook.rows = rows; g_hdrHook.say = SayFmt;

    auto ggx = [&] { const int mode = Ggx_Init(SayLine); Ggx_Attach(device, nullptr); return mode; };
    int mode = 0; bool hdrIn = false;
    if (hdrFirst) { hdrIn = HdrHookInstall(device); mode = ggx(); } else { mode = ggx(); hdrIn = HdrHookInstall(device); }
    Check(mode == 1 && Ggx_Sets() >= 1, "the GGX hook is on in mode 1 with %d set(s)", Ggx_Sets());
    Check(hdrIn && g_hdrHook.realCreate != nullptr, "the HDR hook is installed");
    Check(g_table[15] != (void*)BaseCreatePixel && g_table[15] != g_hdrHook.realCreate, "entry 15 holds the hook installed last (%s)", g_table[15] == (void*)HdrOutCreatePixel ? "HDR's" : "GGX's");
    Check((g_table[15] == (void*)HdrOutCreatePixel) == !hdrFirst, "which is %s", hdrFirst ? "GGX's: it patched after HDR" : "HDR's: it patched after GGX");
    Check(hdrFirst ? g_hdrHook.realCreate == (void*)BaseCreatePixel : g_hdrHook.realCreate != (void*)BaseCreatePixel, "the HDR hook's \"real\" function is %s", hdrFirst ? "the device's own" : "the GGX hook");

    size_t n = 0; std::string got;
    got = Create(device, gameGgx, &n); Check(n == 1 && ggxNew == got, "a shader the GGX table knows reaches the device once, as the GGX replacement (%zu call(s))", n);
    for (int i = 0; i < 2; ++i) { got = Create(device, gameHdr[i], &n); Check(n == 1 && hdrNew[i] == got, "the game's %s shader reaches the device once, as the HDR replacement (%zu call(s))", rows[i].name, n); }
    got = Create(device, unknown, &n); Check(n == 1 && unknown == got, "a shader neither knows reaches the device once, unchanged (%zu call(s))", n);
    got = Create(device, both, &n);
    Check(n == 1 && (hdrFirst ? ggxBoth == got : hdrNew[2] == got), "a shader both tables know (none of the game's is) is replaced once, by the hook installed last: %s", n != 1 ? "?" : ggxBoth == got ? "GGX" : hdrNew[2] == got ? "HDR" : "neither");
    unsigned seen = 0, expected = 0, created = 0, refused = 0; Ggx_Stats(&seen, &expected, &created, &refused);
    Check(created == (hdrFirst ? 2u : 1u) && refused == 0, "the GGX hook counts %u replacement(s) created, %u refused", created, refused);
    Check(g_hdrHook.replaced[0] == 1 && g_hdrHook.replaced[1] == 1 && g_hdrHook.replaced[2] == (hdrFirst ? 0 : 1) && g_hdrHook.refused == 0, "the HDR hook counts %ld, %ld and %ld replaced, %ld refused",
          g_hdrHook.replaced[0].load(), g_hdrHook.replaced[1].load(), g_hdrHook.replaced[2].load(), g_hdrHook.refused.load());

    // a second device of the same class: both install calls come again and must change nothing (a second patch by the
    // inner hook would make the two call each other without end)
    void* const entry = g_table[15]; void* const real = g_hdrHook.realCreate;
    const bool again = HdrHookInstall(device); Ggx_Attach(device, nullptr); HdrHookInstall(device);
    Check(again && g_table[15] == entry && g_hdrHook.realCreate == real, "installing both again (a second device of the class) changes neither the entry nor what the HDR hook calls");
    got = Create(device, gameHdr[0], &n); Check(n == 1 && hdrNew[0] == got, "and the tone map is still replaced, in one call");
    got = Create(device, gameGgx, &n); Check(n == 1 && ggxNew == got, "and the light shader is still replaced, in one call");

    // the compute entry is the GGX hook's alone
    { typedef HRESULT (STDMETHODCALLTYPE* Fn)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11ComputeShader**); ID3D11ComputeShader* cs = nullptr;
      reinterpret_cast<Fn>(g_table[18])(device, unknown.data(), unknown.size(), nullptr, &cs); Check(g_computeReached == 1 && cs, "CreateComputeShader (entry 18, GGX's alone) still reaches the device"); }

    DeleteFileA(pack.c_str());
    printf("%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}

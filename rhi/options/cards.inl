// Which denoiser this PC's card can run: Ray Reconstruction (NVIDIA RTX) or Ray Regeneration (Radeon RX 9000). The options show only the rows
// the card can use (cards.h). No list of cards: each maker's own library is asked, once, when the device is made. Part of f4rhi.cpp, after rt_rayregen_game.inl.
//
//   NVIDIA  NGX: does this card run it; is the driver new enough; is nvngx_dlssd.dll there. NGX takes 2 s to start, so where the game does not
//           start it (FSR, XeSS or no upscaler) the card is asked for ray tracing tier 1.1 instead, which RTX cards have and GTX cards do not
//   AMD     the FidelityFX loader: which versions of Ray Regeneration it offers for this card. An empty list: not this card. An error: a file is missing
//   others  neither
#include "cards.h"
namespace cards {
static unsigned maker = 0; static char name[128] = ""; static f4cards::Answer rr = f4cards::kUnknown, rg = f4cards::kUnknown;
static char whyRr[160] = "", whyRg[160] = "";   // kMissing: what stands in the way, for the options window
static bool Shows(const char* option) { return f4cards::Shown(option, maker, rr, rg); }

static ComPtr<IDXGIAdapter1> Adapter()   // the one the device was made on
{
    ComPtr<IDXGIFactory4> f; ComPtr<IDXGIAdapter1> a; if (g.device12 && SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) f->EnumAdapterByLuid(g.device12->GetAdapterLuid(), IID_PPV_ARGS(&a)); return a;
}
static f4cards::Answer AskNvidia(IDXGIAdapter1* adapter)
{
#ifdef F4RR_OFF
    (void)adapter; strcpy_s(whyRr, "Not running: this build was made without Ray Reconstruction."); return f4cards::kMissing;
#else
    if (!g_ngxStarted) { D3D12_FEATURE_DATA_D3D12_OPTIONS5 o = {}; return SUCCEEDED(g.device12->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o, sizeof o)) && o.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1 ? f4cards::kYes : f4cards::kNo; }
    wchar_t dir[MAX_PATH]; DWORD n = GetModuleFileNameW(nullptr, dir, MAX_PATH); while (n && dir[n - 1] != L'\\') --n; dir[n] = 0;
    NVSDK_NGX_FeatureDiscoveryInfo q = {}; q.SDKVersion = NVSDK_NGX_Version_API; q.FeatureID = NVSDK_NGX_Feature_RayReconstruction; q.ApplicationDataPath = dir;
    q.Identifier.IdentifierType = NVSDK_NGX_Application_Identifier_Type_Project_Id; q.Identifier.v.ProjectDesc = { kNgxProject, NVSDK_NGX_ENGINE_TYPE_CUSTOM, "0.1" };
    NVSDK_NGX_FeatureRequirement need = {}; const NVSDK_NGX_Result r = NVSDK_NGX_D3D12_GetFeatureRequirements(adapter, &q, &need); const int bits = (int)need.FeatureSupported;
    if (r == NVSDK_NGX_Result_FAIL_FeatureNotSupported || (NVSDK_NGX_SUCCEED(r) && bits & NVSDK_NGX_FeatureSupportResult_AdapterUnsupported)) return f4cards::kNo;
    if (NVSDK_NGX_SUCCEED(r) && bits & NVSDK_NGX_FeatureSupportResult_OSVersionBelowMinimumSupported) { sprintf_s(whyRr, "Not running: this Windows is too old for it (it needs %.40s).", need.MinOSVersion); return f4cards::kMissing; }
    int available = 0, driver = 0; unsigned major = 0, minor = 0;
    if (g_ngx) { g_ngx->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_Available, &available); g_ngx->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_NeedsUpdatedDriver, &driver);
                 g_ngx->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMajor, &major); g_ngx->Get(NVSDK_NGX_Parameter_SuperSamplingDenoising_MinDriverVersionMinor, &minor); }
    if (available) return f4cards::kYes;
    if (driver || (NVSDK_NGX_SUCCEED(r) && bits & NVSDK_NGX_FeatureSupportResult_DriverVersionUnsupported)) { if (major) sprintf_s(whyRr, "Not running: the graphics driver is too old for it (it needs %u.%02u).", major, minor); else strcpy_s(whyRr, "Not running: the graphics driver is too old for it."); }
    else strcpy_s(whyRr, "Not running: nvngx_dlssd.dll is not beside the game.");
    return f4cards::kMissing;
#endif
}
static f4cards::Answer AskAmd()
{
    char why[128] = ""; const int n = rtp::RayRegen::Offered(g.device12.Get(), why, sizeof why); if (n >= 0) return n ? f4cards::kYes : f4cards::kNo;
    sprintf_s(whyRg, "Not running: %s", why); return f4cards::kMissing;
}
// as: null or "": this PC's card. For the tests, "amd", "nvidia", "intel" or "other": as if that maker had made it (the libraries are the real ones),
// and with "yes", "no" or "missing" after it as if its library had given that answer.
static void Ask(const char* as)
{
    using namespace f4cards; const double t = NowMs(); const ComPtr<IDXGIAdapter1> a = Adapter(); DXGI_ADAPTER_DESC1 d = {}; if (a) a->GetDesc1(&d);
    maker = d.VendorId; WideCharToMultiByte(CP_ACP, 0, d.Description, -1, name, sizeof name, nullptr, nullptr); rr = rg = kUnknown; whyRr[0] = whyRg[0] = 0;
    char who[16] = "", said[16] = ""; if (as && as[0]) { sscanf_s(as, "%15s %15s", who, (unsigned)sizeof who, said, (unsigned)sizeof said); maker = !_stricmp(who, "amd") ? kAmd : !_stricmp(who, "nvidia") ? kNvidia : !_stricmp(who, "intel") ? kIntel : 1; }
    if (maker == kNvidia || maker == kAmd) {
        Answer& mine = maker == kNvidia ? rr : rg;
        if (said[0]) { mine = !_stricmp(said, "yes") ? kYes : !_stricmp(said, "no") ? kNo : kMissing; if (mine == kMissing) strcpy_s(maker == kNvidia ? whyRr : whyRg, "Not running: a file is missing (a test)."); }
        else if (g.device12) mine = maker == kNvidia ? AskNvidia(a.Get()) : AskAmd();
    }
    for (const Fewer& f : kFewer) { const bool here = !f.maker || maker == f.maker; if (f4opt::Narrow(f.option, here ? f.values : nullptr, f.names, f.text, f.gone, f.instead)) Log("options: %s=%s is not offered%s: %s counts", f.option, f.gone, f.maker ? " on this maker's cards" : " any more", f.instead); }
    if (!maker) return;
    auto text = [](unsigned whose, Answer x) { return maker != whose ? "not for this maker's cards, not in the options" : x == kYes ? "runs on this card" : x == kNo ? "does not run on this card, not in the options" : x == kMissing ? "" : "not asked"; };
    Log("denoisers for this card (%s%s%s%s%s): Ray Reconstruction: %s%s; Ray Regeneration: %s%s; asked in %.1f ms", name, who[0] ? ", as if made by " : "", who, said[0] ? ", as if the answer were " : "", said, text(kNvidia, rr), whyRr, text(kAmd, rg), whyRg, NowMs() - t);
}
}

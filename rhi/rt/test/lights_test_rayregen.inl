// The lamps through AMD's Ray Regeneration (rt_rayregen.h): lights_test.exe -rayregen, from the stand-in's folder (test\build_rayregen.ps1; ffx_mock.h).
#include "../rt_rayregen.h"
#include "ffx_mock.h"
static rtp::RayRegen ray; static bool rayGgx = false; static UINT rayTook = 0;
static int RayComplaints() { char t[4000]; const int n = FfxMockComplaints(t, sizeof t); if (n > 0) printf("        %d complaints:\n%s", n, t); return n; }
static void RayOn(bool on)
{
    passes.settings.outside = on ? rtp::HAND_LIGHTS : 0u; passes.outside = nullptr; if (!on) return;
    passes.outside = [](ID3D12GraphicsCommandList4* l, const rtp::HandOver& h) { rtp::RayRegenTargets t; t.albedo = gAlbedo.Get(); t.material = gMaterial.Get(); t.ggx = rayGgx; const bool ok = ray.Take(l, passes, h, t); rayTook += ok; return ok; };
}
static double Bright(const Pic& p) { double s = 0; for (int y = 0; y < p.d.h; ++y) for (int x = 0; x < p.d.w; ++x) s += Shown(p.d, p.s, x, y); return s; }
static int RayRegenLampTests(const Camera& cam, const std::string& out)
{
    if (!ray.Init(dev.Get(), [](const char* s) { printf("      %s\n", s); })) { printf("no Ray Regeneration here: %s\n", ray.Error()); return 3; }
    statewatch::Bad() = 0;   // (Garbage() reads and writes one texture in one dispatch: its business)
    const bool mock = GetProcAddress(GetModuleHandleA("amd_fidelityfx_loader_dx12.dll"), "ffxMockReport") != nullptr; const UINT lampBits = 2 | 4;
    auto brightness = [](const Img& a, const Img& b) { return MeanLum(a) / MeanLum(b); };
    for (int size = 0; size < 2; ++size) {
        LOpt o; if (size) o.lightSize = 6; printf("\n20 lamps, %s, %ux%u of %ux%u\n", size ? "soft (radius 6)" : "points", W, H, TW, TH); SetLamps(RoomLamps(20, false)); RayOn(false);
        Pic ref = size ? Reference(cam, o, 16, 2) : Reference(cam, o, 1); albedoImg = RB(gAlbedo.Get());
        rayGgx = size == 1; RayOn(true); passes.ResetHistory();
        LFrame(cam, cam, o); Pic one = Result(); Expect(passes.OutsideRan() == rtp::HAND_LIGHTS, "the denoiser took the lamps%s%s", ray.Ready() ? "" : ": ", ray.Ready() ? "" : ray.Error());
        for (int i = 0; i < 63; ++i) LFrame(cam, cam, o); Pic p = Result(); const Diff d1 = Compare(one, ref), d = Compare(p, ref);
        SaveShown(out + (size ? "rayregen_soft.png" : "rayregen_20.png"), p, 1);
        printf("        from the reference: first frame %.2f %%, after 64 %.2f %%, worst block %.1f %%\n", 100 * d1.rel, 100 * d.rel, 100 * d.worstBlock);
        Expect(d.rel < 0.06, "the lamps are where the reference has them: %.2f %% off", 100 * d.rel);
        // each frame of rays is right on average: what is handed over, seen through a denoiser that gives it back
        // (highlights: a one-ray estimate is cut at 4 times a lamp's light, rt_lights.hlsl's resolve, which takes some 3 % of them; the frames handed to Ray Reconstruction have the same)
        double raw = 1; { LOpt r = o; r.raw = true; RayOn(false); passes.ResetHistory(); Pic s2; for (int i = 0; i < 64; ++i) { LFrame(cam, cam, r); Pic q = Result(); Accumulate(s2.d, q.d); Accumulate(s2.s, q.s); } Scale(s2.d, 1 / 64.0f); Scale(s2.s, 1 / 64.0f); raw = brightness(s2.s, ref.s);
          printf("        (the raw frames as Ray Reconstruction gets them: diffuse %.4f, highlights %.4f)\n", brightness(s2.d, ref.d), raw); RayOn(true); }
        Expect(std::fabs(Bright(p) / Bright(ref) - 1) < 0.01 && std::fabs(brightness(p.d, ref.d) - 1) < 0.01 && std::fabs(brightness(p.s, ref.s) / raw - 1) < 0.005, "divided by the surface's colour for AMD and multiplied again the light keeps its brightness: all %.4f, diffuse %.4f, highlights %.4f of the reference's", Bright(p) / Bright(ref), brightness(p.d, ref.d), brightness(p.s, ref.s));
        passes.outside = [](ID3D12GraphicsCommandList4*, const rtp::HandOver&) { return true; }; passes.ResetHistory(); Pic sum; for (int i = 0; i < 64; ++i) { LFrame(cam, cam, o); Pic q = Result(); Accumulate(sum.d, q.d); Accumulate(sum.s, q.s); } Scale(sum.d, 1 / 64.0f); Scale(sum.s, 1 / 64.0f); const Diff dm = Compare(sum, ref);
        Expect(dm.rel < 0.05 && std::fabs(Bright(sum) / Bright(ref) - 1) < 0.005, "the mean of 64 frames of raw rays is %.2f %% from the reference, its brightness %.4f", 100 * dm.rel, Bright(sum) / Bright(ref)); printf("        (diffuse %.4f, highlights %.4f)\n", brightness(sum.d, ref.d), brightness(sum.s, ref.s));
        RayOn(true);
        if (mock) {
            FfxMockReport r; const bool have = FfxMockAsk(lampBits, r); printf("        %u calls, %u resets, %.0f pixels, %.0f of sky; %.1f frames in the mean\n", r.calls, r.resets, r.pixels, r.outside, r.signalFrames[0]);
            Expect(RayComplaints() == 0 && have && r.width == W && r.height == H && !r.guides && !r.albedos && !r.signalBad[0] && !r.signalBad[1], "no call broke one of AMD's rules, no number outside its range (%.0f, %.0f, %.0f, %.0f)", r.guides, r.albedos, r.signalBad[0], r.signalBad[1]);
        }
    }
    printf("\n200 lamps, the camera moving, the projection shifted each frame\n"); SetLamps(RoomLamps(200, true));
    {
        static const float hal[8][2] = { { 0.5f, 1 / 3.0f }, { 0.25f, 2 / 3.0f }, { 0.75f, 1 / 9.0f }, { 0.125f, 4 / 9.0f }, { 0.625f, 7 / 9.0f }, { 0.375f, 2 / 9.0f }, { 0.875f, 5 / 9.0f }, { 0.0625f, 8 / 9.0f } };
        LOpt o; rayGgx = true; RayOn(true); passes.ResetHistory(); Camera prev = cam, c = cam; bool all = true;
        for (int i = 1; i <= 24; ++i) { c = cam; c.eye = cam.eye + V3{ 4.0f * i, -2.0f * i, 0 }; c.target = cam.target + V3{ 4.0f * i, -2.0f * i, 0 }; c.Update(); for (int k = 0; k < 2; ++k) { o.prevJitter[k] = o.jitter[k]; o.jitter[k] = hal[i % 8][k] - 0.5f; } LFrame(c, prev, o); prev = c; all &= passes.OutsideRan() == rtp::HAND_LIGHTS; }
        RayOn(false); const Pic p = Result(); Pic rf = Reference(c, o, 1); albedoImg = RB(gAlbedo.Get()); const Diff d = Compare(p, rf); SaveShown(out + "rayregen_moving.png", p, 1);
        Expect(all && std::fabs(Bright(p) / Bright(rf) - 1) < 0.02, "the last frame is as bright as the reference there (%.4f), %.1f %% off", Bright(p) / Bright(rf), 100 * d.rel);
        if (mock) {
            FfxMockReport r; const bool have = FfxMockAsk(lampBits, r); printf("        depth steps off %.3f %%; motion vectors %.2f pixels long, off by %.4f (most %.2f); normals as the depth's %.1f %%; %.1f frames in the mean\n", 100 * r.depthFar, r.motion, r.motionMean, r.motionMost, 100 * r.normals, r.signalFrames[0]);
            Expect(RayComplaints() == 0 && have && !r.guides && !r.albedos && !r.signalBad[0] && !r.signalBad[1], "no complaints, no number outside its range");
            Expect(r.motion > 1 && r.motionMean < 0.05 && r.motionFar < 0.01 && r.depthFar < 0.002 && r.signalFrames[0] > 14, "motion vectors as AMD reckons them (%.3f %% off by more than a quarter pixel)", 100 * r.motionFar);
        }
    }
    printf("\nswitching\n");
    {
        SetLamps(RoomLamps(20, false)); LOpt o; auto same = [&](const Pic& a, const Pic& b) { double m = 0; for (size_t i = 0; i < a.d.p.size(); ++i) m = std::max({ m, (double)std::fabs(a.d.p[i] - b.d.p[i]), (double)std::fabs(a.s.p[i] - b.s.p[i]) }); return m; };
        RayOn(false); passes.ResetHistory(); frameIndex = 7000; for (int i = 0; i < 6; ++i) LFrame(cam, cam, o); const Pic a = Result();
        RayOn(true); for (int i = 0; i < 3; ++i) LFrame(cam, cam, o); passes.settings.outside = 0; passes.ResetHistory(); frameIndex = 7000; for (int i = 0; i < 6; ++i) LFrame(cam, cam, o);
        Expect(same(a, Result()) == 0, "switched off again, the lamps' own filter gives the same picture to the last bit"); if (mock) Expect(RayComplaints() == 0, "no complaints");
    }
    Expect(statewatch::Seen() > 1000 && !statewatch::Bad(), "every texture was in the state it was used in (%u uses looked at, %d wrong)", statewatch::Seen(), statewatch::Bad());
    printf("\n%s (%d failed)\n", failures ? "FAILED" : "ALL PASSED", failures); return failures ? 1 : 0;
}

// The passes' signals through AMD's Ray Regeneration (rt_rayregen.h): rt_test.exe -rayregen. Where AMD's library does not run, from the folder
// of the stand-in (test\build_rayregen.ps1; ffx_mock.h): then the hand-over is checked against AMD's rules, and the picture that comes out is
// the stand-in's simple filter's, compared with the 256-ray references for its brightness more than for its sharpness.
#include "../rt_rayregen.h"
#include "ffx_mock.h"
static rtp::RayRegen ray; static ID3D12Resource* rayIn[2] = {};   // the last raw sun and indirect light
static void RayOn(UINT bits)
{
    passes.settings.outside = bits; passes.outside = nullptr; if (!bits) return;
    passes.outside = [](ID3D12GraphicsCommandList4* l, const rtp::HandOver& h) { rayIn[h.what == rtp::HAND_GI] = h.in; return ray.Take(l, passes, h, rtp::RayRegenTargets()); };
}
static Img RayShadowRef(const Camera& c, Opt q) { RayOn(0); q.denoise = false; q.shadowSpp = 64; q.gi = false; Img r; for (int i = 0; i < 4; ++i) { Frame(c, c, q); Accumulate(r, ReadBack(passes.ShadowResult())); } Scale(r, 0.25f); return r; }
static Img RayGiRef(const Camera& c, Opt q) { RayOn(0); q.denoise = false; q.giSpp = 32; Img r; for (int i = 0; i < 8; ++i) { Frame(c, c, q); Accumulate(r, ReadBack(passes.GiHalf())); } Scale(r, 0.125f); return r; }
static int RayComplaints() { char t[4000]; const int n = FfxMockComplaints(t, sizeof t); if (n > 0) printf("        %d complaints:\n%s", n, t); return n; }
static void RayReport(const char* name, unsigned signals, bool moving, double frames)
{
    FfxMockReport r; if (!FfxMockAsk(signals, r)) { Expect(false, "%s: the stand-in had no such context", name); return; }
    printf("        %s: %ux%u, %u calls, %u resets; %.0f pixels, %.0f of sky; motion vectors %.2f pixels long, off by %.4f (most %.2f); normals as the depth's %.1f %%; %.1f %% of the rays met nothing; %.1f frames in the mean\n", name, r.width, r.height, r.calls, r.resets,
           r.pixels, r.outside, r.motion, r.motionMean, r.motionMost, 100 * r.normals, 100 * r.signalFree[0], r.signalFrames[0]);
    Expect(r.guides == 0 && r.albedos == 0 && r.signalBad[0] == 0 && r.pixels > 1000, "%s: every depth, motion vector, normal, roughness, material, albedo and sample is inside its range", name);
    Expect(r.compared > 0.5 * r.pixels && r.motionMean < 0.03 && r.motionFar < 0.002 && r.depthFar < 0.002 && (!moving || r.motion > 1), "%s: motion vectors and depth steps are the ones of AMD's own reckoning from depth, matrices, projection shift and the camera's step (off by %.4f pixels; %.3f %% by more than a quarter; depth %.3f %%)", name, r.motionMean, 100 * r.motionFar, 100 * r.depthFar);
    Expect(r.normals > 0.97, "%s: the normals are world space's, as AMD unpacks them", name);
    Expect(r.signalFrames[0] > frames, "%s: the running mean follows the picture (%.1f frames)", name, r.signalFrames[0]);
}
static double MaxDiff(const Img& a, const Img& b) { double m = 0; for (size_t i = 0; i < a.p.size(); ++i) m = std::max(m, (double)std::fabs(a.p[i] - b.p[i])); return m; }
// How alike the noise of neighbours and of successive frames is: the correlation of (sample - reference) where the reference is neither dark nor lit.
static void Alike(const Img& a, const Img& b, const Img& ref, int channel, double lo, double hi, double& beside, double& after, double& chance)
{
    double n = 0, xx = 0, xy = 0, xt = 0; for (int y = 0; y < a.h; ++y) for (int x = 0; x + 1 < a.w; ++x) { const float r0 = ref.at(x, y)[channel], r1 = ref.at(x + 1, y)[channel]; if (r0 < lo || r0 > hi || r1 < lo || r1 > hi) continue;
        const double e = a.at(x, y)[channel] - r0, f = a.at(x + 1, y)[channel] - r1, t = b.at(x, y)[channel] - r0; ++n; xx += e * e; xy += e * f; xt += e * t; }
    beside = xx > 0 ? xy / xx : 1; after = xx > 0 ? xt / xx : 1; chance = n > 0 ? 3 / std::sqrt(n) : 1; printf("        (%.0f pixels between dark and lit)\n", n);
}
static int RayRegenTests(const Camera& cam, const std::string& out)
{
    if (!ray.Init(dev.Get(), [](const char* s) { printf("      %s\n", s); })) { printf("no Ray Regeneration here: %s\n", ray.Error()); return 3; }
    const bool mock = GetProcAddress(GetModuleHandleA("amd_fidelityfx_loader_dx12.dll"), "ffxMockReport") != nullptr;
    if (!mock) printf("AMD's own library: its results are compared, its inputs are not looked at\n");
    gExtraFlags |= rtp::FLAG_GEO_NORMAL;   // as the game runs the passes
    gCropRead = true; const UINT both = rtp::HAND_SUN | rtp::HAND_GI;

    printf("\nthe hand-over, a moving camera, the projection shifted each frame:\n");
    Camera a = cam, b = cam; auto step = [&]() { b = a; a.eye = a.eye + V3{ 6, 3, 1 }; a.target = a.target + V3{ 6, 3, 1.5f }; a.Update(); };
    Opt o; RayOn(both); passes.ResetHistory(); gAutoJitter = true;
    for (int i = 0; i < 20; ++i) { step(); Frame(a, b, o); if (passes.OutsideRan() != both) { Expect(false, "frame %d: the denoiser took 0x%x, not both: %s", i, passes.OutsideRan(), ray.Error()); break; } }
    if (mock) { Expect(RayComplaints() == 0, "no call broke one of AMD's rules"); RayReport("sun", 8, true, 10); RayReport("indirect light", 16, true, 10); }
    gAutoJitter = false;

    printf("\nthe rays (still camera, 64 frames of one ray a pixel against the 256-ray references):\n");
    Img shadowRef = RayShadowRef(cam, o), giRef = RayGiRef(cam, o), depth = ReadBack(gDepth.Get()); RayOn(both);
    {
        passes.ResetHistory(); Img sun, gi, s0, s1; for (int i = 0; i < 64; ++i) { Frame(cam, cam, o); s1 = s0; s0 = ReadBack(rayIn[0]); Accumulate(sun, s0); Accumulate(gi, ReadBack(rayIn[1])); }
        Scale(sun, 1 / 64.0f); Scale(gi, 1 / 64.0f); const Img sunOut = ReadBack(passes.ShadowResult()), giOut = ReadBack(passes.GiHalf());
        const Err e = ShadowError(sun, shadowRef, depth); const double g = RelError(gi, giRef);
        Expect(std::fabs(MeanLum(sun) / MeanLum(shadowRef) - 1) < 0.003 && e.mae < 0.01, "the raw shadow rays are right on average: brightness %.4f of the reference's, mean difference %.4f", MeanLum(sun) / MeanLum(shadowRef), e.mae);
        Expect(std::fabs(MeanLum(gi) / MeanLum(giRef) - 1) < 0.01, "the raw indirect rays are right on average: brightness %.4f of the reference's (each pixel %.1f %% off after 64 rays)", MeanLum(gi) / MeanLum(giRef), 100 * g);
        double beside, after, chance; Alike(s0, s1, shadowRef, 1, 0.2, 0.8, beside, after, chance); Expect(std::fabs(beside) < 0.02 + chance && std::fabs(after) < 0.02 + chance, "their noise is white: %.3f alike beside each other, %.3f from frame to frame (0: not at all)", beside, after);
        auto behind = [](V3 p, const Pane& pane, float top, float margin) { V3 nn = Cross(pane.u, { 0, 0, 1 }); float s = Dot(pane.o - p, nn) / Dot(kToSun, nn); if (s <= 0) return false;
            V3 hit = p + kToSun * s; float u = Dot(hit - pane.o, pane.u); return u > margin && u < pane.lu - margin && hit.z > margin && hit.z < top - margin; };
        double t0[3], t1[3]; auto glass = [&](V3 p) { return behind(p, kGlass, kGlass.lz, 16) && p.x > -290; }; FloorMean(sunOut, depth, cam, glass, t0); FloorMean(shadowRef, depth, cam, glass, t1);
        Expect(std::max({ std::fabs(t0[0] - t1[0]), std::fabs(t0[1] - t1[1]), std::fabs(t0[2] - t1[2]) }) < 0.03, "behind the coloured glass the denoised light has its colour: %.3f %.3f %.3f, the reference %.3f %.3f %.3f", t0[0], t0[1], t0[2], t1[0], t1[1], t1[2]);
        const Err d = ShadowError(sunOut, shadowRef, depth); SavePng(out + "rayregen_shadow.png", sunOut, 2); SavePng(out + "rayregen_gi.png", giOut, 1, 2); SavePng(out + "rayregen_final.png", ReadBack(gFinal.Get()), 2, 0.4f);
        Expect(std::fabs(MeanLum(sunOut) / MeanLum(shadowRef) - 1) < 0.01 && d.mae < 0.02, "the denoised shadows are as bright as the reference (%.4f), mean difference %.4f, in penumbras %.4f", MeanLum(sunOut) / MeanLum(shadowRef), d.mae, d.maePen);
        Expect(std::fabs(MeanLum(giOut) / MeanLum(giRef) - 1) < 0.02, "the denoised indirect light is as bright as the reference (%.4f), each pixel %.1f %% off", MeanLum(giOut) / MeanLum(giRef), 100 * RelError(giOut, giRef));
        if (mock) { Expect(RayComplaints() == 0, "no complaints"); RayReport("sun", 8, false, 28); RayReport("indirect light", 16, false, 28); }
    }
    if (mock) {
        printf("\noutlines against the sky (the stand-in hands them back as raw single rays, as an RX 9070 XT did with a sky given as depth 0):\n");
        auto rim = [&](const Img& a, const Img& ref, int ratio, double& off, double& bright) {   // the pixels beside sky: how far off, and how bright, against the reference
            double e = 0, m = 0, r = 0; int n = 0; for (int y = 1; y + 1 < a.h; ++y) for (int x = 1; x + 1 < a.w; ++x) { auto sky = [&](int i, int j) { return depth.at(std::min(i * ratio, depth.w - 1), std::min(j * ratio, depth.h - 1))[0] >= 0.99999f; };
                if (sky(x, y) || !(sky(x - 1, y) || sky(x + 1, y) || sky(x, y - 1) || sky(x, y + 1))) continue; const float *p = a.at(x, y), *q = ref.at(x, y); const double l = p[0] + p[1] + p[2], k = q[0] + q[1] + q[2]; e += std::fabs(l - k); m += l; r += k; ++n; }
            off = r > 0 ? e / r : 0; bright = r > 0 ? m / r : 0; return n; };
        double e[4][2], m[4][2]; int n = 0; const bool level = passes.settings.level, scatter = passes.settings.scatter; for (int mode = 0; mode < 4; ++mode) { SetEnvironmentVariableA("FFX_MOCK_EDGE", mode == 0 ? "0" : mode == 1 ? "1" : "2"); passes.settings.level = level && mode < 3; passes.settings.scatter = scatter && mode < 3; RayOn(both); passes.ResetHistory(); for (int i = 0; i < 32; ++i) Frame(cam, cam, o); const Img s = ReadBack(passes.ShadowResult()), g = ReadBack(passes.GiHalf()); n = rim(s, shadowRef, 1, e[mode][0], m[mode][0]); rim(g, giRef, 2, e[mode][1], m[mode][1]); }
        SetEnvironmentVariableA("FFX_MOCK_EDGE", nullptr); passes.settings.level = level; passes.settings.scatter = scatter;
        for (int mode = 0; mode < 4; ++mode) printf("        %s: the sun %.4f off (brightness %.4f), indirect light %.4f off (%.4f); %d pixels\n", mode == 0 ? "filtered " : mode == 1 ? "raw if the sky were in front" : mode == 2 ? "raw always" : "raw always, without our own filter beside it", e[mode][0], m[mode][0], e[mode][1], m[mode][1], n);
        Expect(n > 200 && e[1][0] <= e[0][0] + 0.002 && e[1][1] <= e[0][1] + 0.002, "the sky lies behind everything it is handed over with");
        Expect(e[2][0] < e[0][0] + 0.02 && e[2][1] < e[0][1] + 0.02 && e[3][1] > 5 * e[2][1], "and where the denoiser gives outlines back raw all the same, the picture has them as clean as without");
    }
    printf("\nswitching:\n");
    {
        RayOn(0); passes.ResetHistory(); frameIndex = 5000; for (int i = 0; i < 8; ++i) Frame(cam, cam, o); const Img s = ReadBack(passes.ShadowResult()), g = ReadBack(passes.GiHalf());
        passes.outside = [](ID3D12GraphicsCommandList4*, const rtp::HandOver&) { return false; }; passes.settings.outside = 0; passes.ResetHistory(); frameIndex = 5000; for (int i = 0; i < 8; ++i) Frame(cam, cam, o);
        Expect(MaxDiff(s, ReadBack(passes.ShadowResult())) == 0 && MaxDiff(g, ReadBack(passes.GiHalf())) == 0 && !passes.OutsideRan(), "with no signal handed over the passes' own filters give the same picture to the last bit");
        passes.settings.outside = both; passes.ResetHistory(); for (int i = 0; i < 32; ++i) Frame(cam, cam, o); const Img f = ReadBack(passes.ShadowResult()), fg = ReadBack(passes.GiHalf());
        Expect(ShadowError(f, shadowRef, depth).mae < 0.012 && std::fabs(MeanLum(fg) / MeanLum(g) - 1) < 0.03, "when it refuses, the own filters take the same rays: shadows %.4f off, indirect light %.4f as bright as from their usual rays (%.4f of the reference: they cut single bright samples)", ShadowError(f, shadowRef, depth).mae, MeanLum(fg) / MeanLum(g), MeanLum(g) / MeanLum(giRef));
        FfxMockReport r0, r1; RayOn(both); Frame(cam, cam, o); FfxMockAsk(8, r0); for (int i = 0; i < 4; ++i) Frame(cam, cam, o); FfxMockAsk(8, r1);
        if (mock) Expect(r0.signalFrames[0] < 1.5 && r1.signalFrames[0] > 4 && r1.resets == r0.resets && RayComplaints() == 0, "after a gap it starts anew (%.1f frames in the mean, then %.1f)", r0.signalFrames[0], r1.signalFrames[0]);
        const UINT w = RW, h = RH; RW = w * 2 / 3 | 1; RH = h * 2 / 3 | 1; const bool before = ray.FitsRendered(w, h), now = ray.FitsRendered(RW, RH); Camera c = cam; c.Update(); for (int i = 0; i < 6; ++i) Frame(c, c, o);
        FfxMockAsk(8, r0); FfxMockAsk(16, r1); Expect(before && !now && ray.FitsRendered(RW, RH) && passes.OutsideRan() == both && (!mock || (r0.width == RW && r1.width == (RW + 1) / 2 && r1.height == (RH + 1) / 2 && RayComplaints() == 0)), "another rendered size (%ux%u, odd): made again", RW, RH);
        if (mock) { RayReport("sun", 8, false, 4); RayReport("indirect light", 16, false, 4); }
        RW = w; RH = h; RayOn(0);
    }
    Expect(statewatch::Seen() > 1000 && !statewatch::Bad(), "every texture was in the state it was used in (%u uses looked at, %d wrong)", statewatch::Seen(), statewatch::Bad());
    printf("\n%s (%d failed)\n", failures ? "FAILED" : "ALL PASSED", failures); return failures ? 1 : 0;
}

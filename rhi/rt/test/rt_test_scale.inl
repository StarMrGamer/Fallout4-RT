// Render scale and jitter (rt_test -scale; docs\port\rt_scale.md). Included by rt_test.cpp before main.
//
// The game renders into the top-left part of full-size targets when DLSS upscales (2560 x 1440, logged as 2561 x 1440,
// of 3840 x 2160 in quality mode) and shifts its projection by a sub-pixel amount every frame (Halton 2,3 over 8
// frames) whenever its temporal pass or DLSS is on. These cases run the passes that way:
//   1. the same frames rendered into a corner of larger targets full of another picture give the picture a run at
//      that size alone gives (nothing outside the corner is read), and leave everything outside the corner alone;
//   2. a change of the rectangle in the middle of a run starts the history afresh;
//   3. what is left of the noise against a converged reference, per jitter step, still and under camera motion, at
//      3840 x 2160 and at 2560 x 1440 inside 3840 x 2160, with flat and with bump-mapped normals, for the denoiser as
//      it was and with each of the changes;
//   4. the CPU time of recording the passes.

static void HaltonJitter(int k, float* j)   // the game's: Halton(2,3) over 8 frames, half a pixel either way
{
    auto h = [](int i, int b) { double f = 1, r = 0; while (i > 0) { f /= b; r += f * (i % b); i /= b; } return r; };
    j[0] = (float)(h((k & 7) + 1, 2) - 0.5); j[1] = (float)(h((k & 7) + 1, 3) - 0.5);
}
// the camera of frame k: still, or on an arc around the scene (a third of a degree a frame: about 5 pixels at 3840 wide)
static Camera PathCamera(int k, bool jitter, bool move)
{
    Camera c; const float a = move ? (k - 40) * 0.33f * kPi / 180 : 0.0f;
    c.eye = { 700 * std::sin(a), -700 * std::cos(a), 380 }; c.target = { 0, 0, 110 };
    if (jitter) HaltonJitter(k, c.jit);
    c.Update(); return c;
}
static void SetSize(UINT w, UINT h, UINT rw, UINT rh) { W = w; H = h; RW = rw; RH = rh; MakeTargets(); frameIndex = 0; }
static Img Crop(const Img& a, int w, int h)
{
    Img o; o.w = w; o.h = h; o.p.resize((size_t)w * h * 4);
    for (int y = 0; y < h; ++y) memcpy(o.at(0, y), a.at(0, y), (size_t)w * 16);
    return o;
}
static double MaxDiff(const Img& a, const Img& b, int w, int h, double* mean = nullptr)
{
    double worst = 0, sum = 0;
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) for (int k = 0; k < 3; ++k) { const double d = std::fabs((double)a.at(x, y)[k] - b.at(x, y)[k]); worst = std::max(worst, d); sum += d; }
    if (mean) *mean = sum / ((double)w * h * 3);
    return worst;
}
// does everything outside the top-left w x h of two pictures agree exactly?
static long OutsideChanged(const Img& a, const Img& b, int w, int h)
{
    long n = 0;
    for (int y = 0; y < a.h; ++y) for (int x = (y < h ? w : 0); x < a.w; ++x) if (memcmp(a.at(x, y), b.at(x, y), 16)) ++n;
    return n;
}

struct SeqOut { Img shadow, gi, giHalf; };
static SeqOut RunSequence(int frames, int firstK = 0)
{
    Opt o; o.flags |= rtp::FLAG_FEEDBACK; Camera prev = PathCamera(firstK, true, true);
    for (int k = firstK; k < firstK + frames; ++k) { Camera c = PathCamera(k, true, true); Frame(c, prev, o); prev = c; }
    SeqOut s; s.shadow = ReadBack(passes.ShadowResult()); s.gi = ReadBack(passes.GiResult()); s.giHalf = ReadBack(passes.GiHalf());
    return s;
}
static void ScaleCase(UINT rw, UINT rh, UINT tw, UINT th)
{
    const int frames = 12;
    SetSize(rw, rh, rw, rh); SeqOut native = RunSequence(frames);
    // the larger targets, first filled edge to edge with another picture (the scene from the other side, bump-mapped), twice so that both of every pair of textures hold it
    SetSize(tw, th, tw, th);
    { Opt o; o.flags |= rtp::FLAG_FEEDBACK; Camera g; g.eye = { 500, 600, 300 }; g.target = { 0, 0, 60 }; g.Update(); gBump = 0.5f; for (int i = 0; i < 4; ++i) Frame(g, g, o); gBump = 0; }
    Img shadowWas = ReadBack(passes.ShadowResult()), giWas = ReadBack(passes.GiResult());
    RW = rw; RH = rh; frameIndex = 0;   // no ResetHistory: the change of rectangle has to do it
    SeqOut scaled = RunSequence(frames);
    double m1, m2, m3; const double d1 = MaxDiff(native.shadow, scaled.shadow, rw, rh, &m1), d2 = MaxDiff(native.gi, scaled.gi, rw, rh, &m2), d3 = MaxDiff(native.giHalf, scaled.giHalf, (rw + 1) / 2, (rh + 1) / 2, &m3);
    Expect(d1 < 0.002 && d2 < 0.002 && d3 < 0.002, "%ux%u inside %ux%u targets full of another picture gives the picture of a %ux%u run after %d moving, jittered frames: largest difference shadows %.5f, indirect light %.5f, half-resolution indirect light %.5f (< 0.002; means %.6f %.6f %.6f)",
           rw, rh, tw, th, rw, rh, frames, d1, d2, d3, m1, m2, m3);
    const long o1 = OutsideChanged(shadowWas, scaled.shadow, rw, rh), o2 = OutsideChanged(giWas, scaled.gi, rw, rh);
    Expect(o1 == 0 && o2 == 0, "nothing outside the %ux%u rectangle is written: pixels changed out there, shadows %ld, indirect light %ld", rw, rh, o1, o2);
}
static void ScaleChangeCase()
{
    // 12 frames at the full size, then the rectangle shrinks: the next frame must be a first frame
    SetSize(3840, 2160, 3840, 2160); RunSequence(12);
    RW = 2561; RH = 1440; SeqOut after = RunSequence(1, 12);
    Img hist = ReadBack(passes.GiHistory()); float most = 0; for (int y = 0; y < (int)(RH + 1) / 2; ++y) for (int x = 0; x < (int)(RW + 1) / 2; ++x) most = std::max(most, hist.at(x, y)[3]);
    passes.ResetHistory(); frameIndex = 12; SeqOut fresh = RunSequence(1, 12);
    const double d1 = MaxDiff(after.shadow, fresh.shadow, RW, RH), d2 = MaxDiff(after.gi, fresh.gi, RW, RH);
    Expect(most <= 1.0f && d1 < 0.002 && d2 < 0.002, "a change of the rendered rectangle in the middle of a run starts the history afresh: longest history after it %.0f frame (1), difference from a run begun there: shadows %.5f, indirect light %.5f", most, d1, d2);
}

// ---- noise ------------------------------------------------------------------------------------------------------------
struct NoiseRef { std::vector<Img> shadow, gi, depth; bool move = false, jitter = true; };   // of the last 8 frames of a 64-frame run
enum { kNoiseFrames = 64, kNoiseLast = 8 };
static NoiseRef MakeNoiseRef(bool move, bool jitter)
{
    NoiseRef r; r.move = move; r.jitter = jitter; const UINT flagsWas = gExtraFlags; gExtraFlags = 0;   // (the reference does not depend on the denoiser's switches)
    for (int k = kNoiseFrames - kNoiseLast; k < kNoiseFrames; ++k) {
        Camera c = PathCamera(k, jitter, move); Img sh, gi;
        { Opt o; o.denoise = false; o.shadowSpp = 64; o.gi = false; for (int i = 0; i < 2; ++i) { Frame(c, c, o); Accumulate(sh, Crop(ReadBack(passes.ShadowResult()), RW, RH)); } Scale(sh, 0.5f); }
        { Opt o; o.denoise = false; o.giSpp = 32; for (int i = 0; i < 4; ++i) { Frame(c, c, o); Accumulate(gi, Crop(ReadBack(passes.GiHalf()), (RW + 1) / 2, (RH + 1) / 2)); } Scale(gi, 0.25f); }
        r.shadow.push_back(std::move(sh)); r.gi.push_back(std::move(gi)); r.depth.push_back(Crop(ReadBack(gDepth.Get()), RW, RH));
    }
    gExtraFlags = flagsWas; return r;
}
struct Noise { double shAll = 0, shPen = 0, shEdge = 0, giAll = 0, giEdge = 0, giBlock = 0, shFlick = 0, giFlick = 0; };
// The indirect light compared block by block: the means over 8 x 8 pixels, so that detail finer than that (the light
// following a bump map pixel by pixel) does not count and what is left is blotches and bias.
static double BlockError(const Img& a, const Img& ref)
{
    double s = 0, r = 0;
    for (int y = 0; y + 8 <= a.h; y += 8) for (int x = 0; x + 8 <= a.w; x += 8) { double ma = 0, mr = 0; for (int j = 0; j < 8; ++j) for (int i = 0; i < 8; ++i) { ma += Lum(a.at(x + i, y + j)); mr += Lum(ref.at(x + i, y + j)); } s += std::fabs(ma - mr); r += mr; }
    return r > 0 ? s / r : 0;
}
// a pixel on a silhouette: its depth differs from a neighbour's by more than a continuous surface's would (5e-5 of the
// depth range is about 5 units at the scene's distance)
static bool EdgeAt(const Img& depth, int x, int y, int step)
{
    const float d = depth.at(x, y)[0]; if (d >= 0.99999f) return false;
    static const int o[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    for (auto& q : o) { const int nx = x + q[0] * step, ny = y + q[1] * step; if (nx < 0 || ny < 0 || nx >= depth.w || ny >= depth.h) continue; if (std::fabs(depth.at(nx, ny)[0] - d) > 5e-5f * step) return true; }
    return false;
}
static Noise MeasureNoise(const NoiseRef& ref, UINT flags, bool skipFlat = false)
{
    Noise n; const UINT flagsWas = gExtraFlags; gExtraFlags = flags; passes.settings.atrousSkipFlat = skipFlat;
    passes.ResetHistory(); frameIndex = 0;
    Opt o; Camera prev = PathCamera(0, ref.jitter, ref.move); Img shWas, giWas; long flickN = 0;
    for (int k = 0; k < kNoiseFrames; ++k) {
        Camera c = PathCamera(k, ref.jitter, ref.move); Frame(c, prev, o); prev = c;
        const int i = k - (kNoiseFrames - kNoiseLast); if (i < 0) continue;
        Img sh = Crop(ReadBack(passes.ShadowResult()), RW, RH), gi = Crop(ReadBack(passes.GiHalf()), (RW + 1) / 2, (RH + 1) / 2);
        const Img& d = ref.depth[i];
        Err e = ShadowError(sh, ref.shadow[i], d); n.shAll += e.mae; n.shPen += e.maePen;
        double se = 0; long sn = 0;
        for (int y = 0; y < sh.h; ++y) for (int x = 0; x < sh.w; ++x) if (EdgeAt(d, x, y, 1)) { const float* p = sh.at(x, y); const float* q = ref.shadow[i].at(x, y); se += std::fabs((p[0] + p[1] + p[2]) - (q[0] + q[1] + q[2])) / 3; ++sn; }
        n.shEdge += sn ? se / sn : 0;
        double ga = 0, gr = 0, ge = 0, ger = 0;
        for (int y = 0; y < gi.h; ++y) for (int x = 0; x < gi.w; ++x) { const float l = Lum(ref.gi[i].at(x, y)), dl = std::fabs(Lum(gi.at(x, y)) - l); ga += dl; gr += l;
            if (x * 2 < d.w && y * 2 < d.h && EdgeAt(d, x * 2, y * 2, 2)) { ge += dl; ger += l; } }
        n.giAll += ga / gr; n.giEdge += ger > 0 ? ge / ger : 0; n.giBlock += BlockError(gi, ref.gi[i]);
        if (!shWas.p.empty()) { Err f = ShadowError(sh, shWas, d); n.shFlick += f.mae; n.giFlick += RelError(gi, giWas); ++flickN; }
        shWas = std::move(sh); giWas = std::move(gi);
    }
    const double s = 1.0 / kNoiseLast; n.shAll *= s; n.shPen *= s; n.shEdge *= s; n.giAll *= s; n.giEdge *= s; n.giBlock *= s;
    if (flickN) { n.shFlick /= flickN; n.giFlick /= flickN; }
    gExtraFlags = flagsWas; passes.settings.atrousSkipFlat = false; return n;
}
static void PrintNoise(const char* what, const Noise& n)
{
    printf("        %-46s shadows: all %.4f penumbra %.4f silhouettes %.4f change %.5f | indirect: all %.4f blocks %.4f silhouettes %.4f change %.4f\n", what, n.shAll, n.shPen, n.shEdge, n.shFlick, n.giAll, n.giBlock, n.giEdge, n.giFlick);
}
static void NoiseCases(UINT rw, UINT rh)
{
    SetSize(3840, 2160, 3840, 2160);
    if (rw != 3840) { Opt o; Camera g; g.eye = { 500, 600, 300 }; g.target = { 0, 0, 60 }; g.Update(); gBump = 0.5f; for (int i = 0; i < 4; ++i) Frame(g, g, o); gBump = 0; RW = rw; RH = rh; }
    const UINT R = rtp::FLAG_NO_RESCUE, G = rtp::FLAG_GEO_NORMAL, X = rtp::FLAG_JITTER_EXACT;
    for (int bump = 0; bump < 2; ++bump) for (int move = 0; move < 2; ++move) {
        gBump = bump ? 0.35f : 0.0f;
        printf("\n    %ux%u inside 3840x2160, %s normals, %s camera (mean of the last 8 of 64 frames; shadows: mean absolute difference from 128 rays; indirect: relative to 128 rays, half resolution, pixel by pixel and by 8x8 blocks; change: from one frame to the next):\n",
               rw, rh, bump ? "bump-mapped" : "flat", move ? "moving" : "still");
        Noise plain, was, rescue, geo, exact, skip;
        { NoiseRef ref = MakeNoiseRef(move != 0, false); const float spots = passes.settings.giSpots; passes.settings.giSpots = 0; plain = MeasureNoise(ref, R); passes.settings.giSpots = spots; PrintNoise("no jitter, denoiser as it was", plain); }
        NoiseRef ref = MakeNoiseRef(move != 0, true);
        was = MeasureNoise(ref, R); PrintNoise("jitter, denoiser as it was", was);
        Noise first = was; if (bump) { const float spots = passes.settings.giSpots; passes.settings.giSpots = 0; first = MeasureNoise(ref, R); passes.settings.giSpots = spots; PrintNoise("the same, white spots not shared out", first); }   // (that pass calms the old denoiser more than the new one)
        rescue = MeasureNoise(ref, 0); PrintNoise("jitter, + history looked for in the 3x3", rescue);
        geo = MeasureNoise(ref, G); PrintNoise("jitter, + normals from depth for the tests", geo);
        exact = MeasureNoise(ref, G | X); PrintNoise("jitter, + history fetched where it was drawn", exact);
        skip = MeasureNoise(ref, G, true); PrintNoise("jitter, as two lines up, flat pixels skipped", skip);
        // Which matrix rebuilds the world point of a pixel: the one the depth buffer was drawn with (jitter in: the point is the
        // one that was drawn, and the result belongs to the same sub-pixel place as the colour DLSS is given), or the one
        // without (the point is taken as if at the pixel centre: up to half a pixel off the surface that gave the depth).
        gCentreTrace = true; const Noise centre = MeasureNoise(ref, G); gCentreTrace = false; PrintNoise("jitter, world point through the matrix without it", centre);
        Expect(geo.shAll <= centre.shAll + 1e-4 && geo.shEdge <= centre.shEdge + 1e-4, "rebuilding the world point with the jittered matrix (the one the depth was drawn with) is no further from the reference than rebuilding it as if at the pixel centre (%s, %s): shadows all %.4f against %.4f, silhouettes %.4f against %.4f, penumbra %.4f against %.4f; indirect blocks %.4f against %.4f",
               bump ? "bump-mapped" : "flat", move ? "moving" : "still", geo.shAll, centre.shAll, geo.shEdge, centre.shEdge, geo.shPen, centre.shPen, geo.giBlock, centre.giBlock);
        const double slack = move ? 1.10 : 1.0;   // (under motion the search also finds neighbours on uncovered ground; 10 % is allowed there)
        Expect(rescue.shEdge <= was.shEdge * slack + 1e-4 && rescue.giEdge <= was.giEdge * slack + 1e-4, "with the 3x3 search the silhouettes are no noisier than without (%s, %s): shadows %.4f against %.4f, indirect light %.4f against %.4f",
               bump ? "bump-mapped" : "flat", move ? "moving" : "still", rescue.shEdge, was.shEdge, rescue.giEdge, was.giEdge);
        if (bump) Expect(geo.giFlick < 0.5 * first.giFlick && geo.giFlick < was.giFlick && geo.shFlick < was.shFlick && geo.giBlock <= was.giBlock * 1.1 + 1e-3 && geo.shPen <= was.shPen * 1.05 + 1e-4,
                         "on bump-mapped surfaces the tests made with the normal from depth leave a steadier picture than the denoiser as it was (%s): change from frame to frame, indirect light %.4f against %.4f (under half), shadows %.5f against %.5f; no further from the reference by blocks (%.4f against %.4f) or in penumbras (%.4f against %.4f)",
                         move ? "moving" : "still", geo.giFlick, first.giFlick, geo.shFlick, was.shFlick, geo.giBlock, was.giBlock, geo.shPen, was.shPen);
        if (bump && !move) Expect(first.giFlick > 3 * plain.giFlick, "(what was wrong) jitter on bump-mapped surfaces made the denoiser as it was flicker: indirect light changes %.4f a frame with jitter against %.4f without", first.giFlick, plain.giFlick);
        Expect(std::fabs(skip.shAll - geo.shAll) < 0.0005 && std::fabs(skip.shPen - geo.shPen) < 0.003, "skipping the filter on flat pixels does not change the shadows (%s, %s): all %.4f against %.4f, penumbra %.4f against %.4f",
               bump ? "bump-mapped" : "flat", move ? "moving" : "still", skip.shAll, geo.shAll, skip.shPen, geo.shPen);
    }
    gBump = 0;
}

static int ScaleTests(const std::string& out)
{
    (void)out;
    printf("render scale and jitter\n\n");
    ScaleCase(2560, 1440, 3840, 2160);
    ScaleCase(2561, 1440, 3840, 2160);   // what the game's log gives for quality mode at 3840 wide: floor(3840 x 0.667)
    ScaleChangeCase();
    gCpuMs = 0; gCpuFrames = 0;
    printf("\nwhat is left of the noise:\n");
    NoiseCases(3840, 2160);
    NoiseCases(2560, 1440);
    const double cpu = gCpuFrames ? gCpuMs / gCpuFrames : 0;
    printf("\n");
    Expect(cpu < 0.5, "recording the passes (Begin, Shadow, Gi) takes %.3f ms of CPU a frame (< 0.5; %ld frames)", cpu, gCpuFrames);
    printf("\n%s (%d failed)\n", failures ? "FAILED" : "ALL PASSED", failures);
    return failures ? 1 : 0;
}

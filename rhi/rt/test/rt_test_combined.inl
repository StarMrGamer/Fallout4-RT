// The passes' own denoiser against NVIDIA's NRD on the merged code (rt_test -combined; docs\port\integration_w3.md).
// Included by rt_test.cpp before main, after rt_test_scale.inl and the -nrd comparison, whose machinery it uses.
//
// The game's conditions, both of them at once (the two branches measured one each): 3840 x 2160 targets, rendered at
// full size and at 2560 x 1440 in their top-left corner; the projection jittered (Halton 2,3 over 8 frames) with the
// world point rebuilt through the jittered matrix (rtp::Constants::jitter); a bump-mapped G-buffer normal; the
// references converged per jitter step (MakeNoiseRef). For each: what is left of the noise, still and moving, through
// the own denoiser and through NRD with each choice of what NRD is told (its cameraJitter: minus the passes' jitter,
// nothing, plus; its normal guide: the surface's own normal from depth, or the bump-mapped one, or split: from depth for SIGMA, bump-mapped for ReLAX), then GPU time per
// pass and the textures' sizes. The first NRD line is the default of rtp::Settings; the checks at the end guard it.
#ifndef F4RHI_NRD
static int CombinedTable(const std::string&) { printf("FAILED: this rt_test.exe was built without NRD (rhi\\rt\\test\\build.ps1 -Nrd)\n"); return 2; }
#else
struct CombinedTimes { double prep = 0, guides = 0, shTrace = 0, shDenoise = 0, giTrace = 0, giDenoise = 0, giUp = 0, all = 0; };
static void CombinedTime(bool useNrd, int scene, CombinedTimes& tMed, CombinedTimes& lo)
{
    Opt r; r.nrd = useNrd; Camera c = PathCamera(40, false, false);
    if (!scene) { r.flags |= rtp::FLAG_FEEDBACK; SetLights({ PointLight({ -150, 200, 300 }, 450, 4.0f, 3.2f, 2.0f) }, { 0, 0, 0 }); }
    else { r.scene = 1; r.flags = rtp::FLAG_SUN | rtp::FLAG_FEEDBACK | rtp::FLAG_LIT | rtp::FLAG_BACKSUN; r.lights = 64; SetLights(ManyLights(64), { kIx, 0, 150 }); c = InteriorCamera(); }
    passes.ResetHistory(); gAutoJitter = true; Time(c, r, 30); gAutoJitter = false;
    tMed = CombinedTimes(); lo = CombinedTimes();
    for (int pass = 0; pass < 2; ++pass) for (const std::string& n : passOrder) { CombinedTimes& t = pass ? lo : tMed; const double ms = pass ? passLow[n] : passMs[n]; t.all += ms;
        if (n == "prep") t.prep += ms; else if (!n.compare(0, 10, "nrd guides")) t.guides += ms; else if (n == "shadow trace") t.shTrace += ms; else if (n == "gi trace") t.giTrace += ms; else if (n == "gi upsample") t.giUp += ms;
        else if (!n.compare(0, 6, "shadow")) t.shDenoise += ms; else if (!n.compare(0, 2, "gi")) t.giDenoise += ms; }
    SetLights({ PointLight({ -150, 200, 300 }, 450, 4.0f, 3.2f, 2.0f) }, { 0, 0, 0 });
}
static void PrintCombinedTimes(const char* what, const CombinedTimes& t, const CombinedTimes& l)
{
    printf("        %-22s prep %.3f (%.3f) | guides %.3f (%.3f) | shadow trace %.3f (%.3f) denoise %.3f (%.3f) | gi trace %.3f (%.3f) denoise %.3f (%.3f) upsample %.3f (%.3f) | all %.3f (%.3f)\n",
           what, t.prep, l.prep, t.guides, l.guides, t.shTrace, l.shTrace, t.shDenoise, l.shDenoise, t.giTrace, l.giTrace, t.giDenoise, l.giDenoise, t.giUp, l.giUp, t.all, l.all);
}
static int CombinedTable(const std::string& out)
{
    (void)out;
    const rtnrd::Signal sig[2] = { { rtnrd::SIGMA_SHADOW_TRANSLUCENCY, 1 }, { rtnrd::RELAX_DIFFUSE, 2 } };
    const UINT G = rtp::FLAG_GEO_NORMAL; const rtp::Settings defaults;
    const bool timeOnly = getenv("RT_COMBINED_TIME") != nullptr;   // (environment: the GPU times alone, for a second run when the first was disturbed)
    printf("own denoiser against NRD %s%s, 3840x2160 targets, jittered projection, bump-mapped normals (0.35)\n", rtnrd::Denoiser::Version(), kMock ? " ** THE STAND-IN, NOT NVIDIA's LIBRARY **" : "");
    const UINT sizes[2][2] = { { 3840, 2160 }, { 2560, 1440 } };
    for (int s = 0; s < 2; ++s) {
        const UINT rw = sizes[s][0], rh = sizes[s][1];
        SetSize(3840, 2160, 3840, 2160);
        if (rw != 3840) { Opt o; o.denoise = false; Camera g; g.eye = { 500, 600, 300 }; g.target = { 0, 0, 60 }; g.Update(); gBump = 0.5f; for (int i = 0; i < 4; ++i) Frame(g, g, o); gBump = 0; RW = rw; RH = rh; }   // the targets full of another picture first
        // textures: the passes alone (no denoiser has run yet), NRD at the targets' size and at the rendered size
        const double mb = 1.0 / 1048576.0; const double base = passes.TextureBytes() * mb;
        if (!nrdDen.Init(dev.Get(), W, H, sig, 2)) { printf("FAILED: rtnrd::Denoiser::Init: %s\n", nrdDen.Error()); return 2; }
        const double nrdFull = nrdDen.TextureBytes() * mb;
        if (!nrdDen.Init(dev.Get(), RW, RH, sig, 2)) { printf("FAILED: rtnrd::Denoiser::Init: %s\n", nrdDen.Error()); return 2; }
        passes.nrd = &nrdDen; passes.nrdShadowSignal = 0; passes.nrdGiSignal = 1; passes.settings = defaults;
        gBump = 0.35f; gExtraFlags = G;
        { Opt o; o.nrd = true; Camera c = PathCamera(0, true, false); for (int i = 0; i < 3; ++i) Frame(c, c, o); }
        const double withNrd = passes.TextureBytes() * mb, nrdOwn = nrdDen.TextureBytes() * mb; const bool ranNrd = passes.NrdRan() == 3;
        { Opt o; Camera c = PathCamera(0, true, false); for (int i = 0; i < 3; ++i) Frame(c, c, o); }
        const double withOwn = passes.TextureBytes() * mb;
        printf("\n%ux%u inside 3840x2160\n    textures (MiB): the passes' traces, geometry and results %.0f; + the own denoiser's history %.0f (both signals; made only when it runs); NRD sized for the targets %.0f, for the rendered rectangle %.0f (as run here)\n"
               "        own denoiser: %.0f; NRD: %.0f (before this merge, NRD at the targets' size beside the own denoiser's history: %.0f)\n", rw, rh, base, withOwn - base, nrdFull, nrdOwn, withOwn, withNrd + nrdOwn, withOwn + nrdFull);
        Expect(ranNrd && withNrd - base < 1.0, "while NRD denoises both signals the own denoiser's history is not made (%.0f MiB more than the bare passes)", withNrd - base);
        for (int move = 0; move < 2 && !timeOnly; ++move) {
            printf("    %s camera (mean of the last 8 of 64 frames; shadows: mean absolute difference from 128 rays; indirect: relative to 128 rays, half resolution, pixel by pixel and by 8x8 blocks; change: from one frame to the next):\n", move ? "moving" : "still");
            gOptNrd = false; NoiseRef ref = MakeNoiseRef(move != 0, true);
            { double sc = 0, gc = 0; for (size_t i = 1; i < ref.shadow.size(); ++i) { sc += ShadowError(ref.shadow[i], ref.shadow[i - 1], ref.depth[i]).mae; gc += RelError(ref.gi[i], ref.gi[i - 1]); }
              printf("        (the reference itself changes from one frame to the next, with the jitter%s: shadows %.5f, indirect %.4f)\n", move ? " and the camera" : "", sc / (ref.shadow.size() - 1), gc / (ref.gi.size() - 1)); }
            const Noise own = MeasureNoise(ref, G); PrintNoise("own denoiser (normals from depth)", own);
            gOptNrd = true;
            passes.settings.nrdJitter = -1; passes.settings.nrdShadingNormal = 2; const Noise nDef = MeasureNoise(ref, G); const bool ran = passes.NrdRan() == 3; PrintNoise("NRD as set: jitter -1, normals split", nDef);
            passes.settings.nrdShadingNormal = 0; const Noise nMinus = MeasureNoise(ref, G); PrintNoise("NRD, jitter -1, normal from depth", nMinus);
            passes.settings.nrdJitter = 0; const Noise nZero = MeasureNoise(ref, G); PrintNoise("NRD, jitter not told, normal from depth", nZero);
            passes.settings.nrdJitter = 1; const Noise nPlus = MeasureNoise(ref, G); PrintNoise("NRD, jitter +1, normal from depth", nPlus);
            passes.settings.nrdJitter = -1; passes.settings.nrdShadingNormal = 3; const Noise nBump = MeasureNoise(ref, G); PrintNoise("NRD, jitter -1, bump-mapped normal", nBump);
            passes.settings.nrdJitter = 0; const Noise nBumpZero = MeasureNoise(ref, G); PrintNoise("NRD, jitter not told, bump-mapped normal", nBumpZero);
            passes.settings = defaults; gOptNrd = false;
            Expect(ran, "NRD ran for both signals (%s)", nrdDen.Error());
            // the default must be no worse than the alternatives where it matters (5 % and a little allowed: the runs differ by their noise)
            auto worse = [](double a, double b) { return a > b * 1.05 + 2e-4; };
            const Noise& d = nDef;   // (measured with the values rtp::Settings starts with; if those change, change the line above with them)
            const Noise* alt[5] = { &nMinus, &nZero, &nPlus, &nBump, &nBumpZero }; bool ok = true;
            for (const Noise* a : alt) if (worse(d.shPen, a->shPen) && worse(d.giBlock, a->giBlock)) ok = false;
            Expect(ok && defaults.nrdJitter == -1 && defaults.nrdShadingNormal == 2, "what rtp::Settings starts with (jitter %+.0f, bump-mapped normal in guides %u) is not beaten on both shadows and indirect light by another choice (%s): penumbra %.4f, indirect blocks %.4f", defaults.nrdJitter, defaults.nrdShadingNormal, move ? "moving" : "still", d.shPen, d.giBlock);
        }
        printf("    GPU time per pass, ms (median of 120 frames after 10 and, in brackets, the tenth of the frames least disturbed by other programs on the GPU; jittered, bump-mapped; the denoising of a signal is everything between its trace and its result):\n");
        gExtraFlags = G; gBump = 0.35f;
        for (int scene = 0; scene < 2; ++scene) {
            printf("      %s\n", scene ? "the interior, 64 lamps, last frame's lit picture at hits" : "the open box (sun, sky, last frame's indirect light at hits)");
            CombinedTimes a, b; CombinedTime(false, scene, a, b); PrintCombinedTimes("own denoiser", a, b); CombinedTime(true, scene, a, b); PrintCombinedTimes("NRD (SIGMA + ReLAX)", a, b);
        }
        gBump = 0; gExtraFlags = 0; passes.nrd = nullptr;
    }
    printf("\n%s (%d failed)\n", failures ? "FAILED" : "ALL PASSED", failures);
    return failures ? 1 : 0;
}
#endif

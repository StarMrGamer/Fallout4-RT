// rr_test.exe -spec: how should a reflection term that is traced on a coarse grid be handed to DLSS Ray Reconstruction?
// (F4RHI_RTREFLECT=lite traces one ray for 4 x 4 rendered pixels; docs\port\rt_reflections.md section 8.1.)
// Included by rr_test.cpp.
//
// No reflection pass runs here. The scene is rr_test's, traced and composed as for "RR" (raw shadow and indirect
// light, one ray a pixel each), and a stand-in reflection term is added to the composed colour on the upward-facing
// surfaces, which the material target marks glossy (gloss 0.8, strength 1) so that the guide pass gives them a
// specular albedo and a low roughness. The term's settled value is a soft pattern fixed in the world. It is handed over
//     settled        as it is: what a pass that accumulates and filters its own rays hands over
//     1 x 1          times a random factor of mean 1 (uniform 0..2), new every frame, independent in every pixel: one
//                    ray a pixel, the kind of noise the model is made for (the control)
//     2 x 2, 4 x 4   the same factor shared by a block of pixels: one ray stretched over the block
//     4 x 4 interp.  the factor on a 4 x 4 grid, interpolated between grid points: one ray for 16 pixels, upsampled
// All have the same mean, so the settled run's output is what each of the others should give. Measured on the
// output (3840 x 2160, display space, grey levels of 255) over the pixels the term changes, standing still after 48
// frames and on the last of 32 frames of a camera move of 2.5 units a frame:
//     error      mean |output - the settled run's output of the same frame|
//     flicker    mean |output - the output one frame earlier|, standing still (the settled run's own value is the floor:
//                the model's output under the jitter alone)
//     p99        the 99th percentile of that frame-to-frame change
struct SpecRow { const char* mode; const char* way; Diff err, flicker, camera; bool ok = true; };

static int SpecTest(Size& s, const std::string& out)
{
    static const UINT ways[5] = { 1, 3, 4, 2, 5 }; static const char* const wayNames[5] = { "settled", "1 x 1", "2 x 2", "4 x 4", "4 x 4 interpolated" };
    const Mode* modes[2] = { &kRr, &kRrInv }; std::vector<SpecRow> rows; char name[200];
    printf("\n-spec: a stand-in reflection term handed to Ray Reconstruction five ways, %ux%u -> %ux%u\n", s.w, s.h, kOutW, kOutH);
    for (int mi = 0; mi < 2; ++mi) {
        const Mode& m = *modes[mi]; Img settledStill[2], settledMove, plain; Mask mask;
        // without the term: where it lands (the mask)
        { gSpec = 0; Camera cam = CameraAt(0); s.p.ResetHistory(); UINT n = 0; float sx, sy; bool ok = true;
          for (int i = 0; i < 48 && ok; ++i) { JitterOf(s, m, n++, &sx, &sy); Trace(s, cam, cam, sx, sy, m, { 0, 0, 0 }, { 0, 0, 0 }); ok = Upscale(s, cam, sx, sy, m, i == 0); }
          if (!ok) { Expect(false, "%s: evaluate without the term", m.name); continue; } plain = Display(s, m); }
        for (int wi = 0; wi < 5; ++wi) {
            SpecRow r; r.mode = m.name; r.way = wayNames[wi]; gSpec = ways[wi]; printf("  %s, %s\n", r.mode, r.way);
            Camera cam = CameraAt(0); s.p.ResetHistory(); UINT n = 0; float sx, sy; Img d[2];
            for (int i = 0; i < 50 && r.ok; ++i) { JitterOf(s, m, n++, &sx, &sy); Trace(s, cam, cam, sx, sy, m, { 0, 0, 0 }, { 0, 0, 0 }); r.ok = Upscale(s, cam, sx, sy, m, i == 0); if (r.ok && i >= 48) d[i - 48] = Display(s, m); }
            Img moved;
            if (r.ok) { Camera prev = cam;
                for (int i = 1; i <= 32 && r.ok; ++i) { Camera now = CameraAt(2.5f * i); JitterOf(s, m, n++, &sx, &sy); Trace(s, now, prev, sx, sy, m, { 0, 0, 0 }, { 0, 0, 0 }); r.ok = Upscale(s, now, sx, sy, m, false); prev = now; }
                if (r.ok) moved = Display(s, m); }
            Expect(r.ok, "%s, %s: every evaluate succeeded", r.mode, r.way);
            if (!r.ok) { rows.push_back(r); continue; }
            if (wi == 0) { settledStill[0] = d[0]; settledStill[1] = d[1]; settledMove = moved; mask = ChangedMask(d[1], plain); long cnt = 0; for (unsigned char v : mask) cnt += v; printf("    the term changes %ld of %u output pixels\n", cnt, kOutW * kOutH); }
            r.err = Compare(d[1], settledStill[1], &mask); r.flicker = Compare(d[1], d[0], &mask); r.camera = Compare(moved, settledMove, &mask);
            snprintf(name, sizeof name, "%sspec_%d_%d_still.png", out.c_str(), mi, wi); SavePng(name, d[1], 2);
            snprintf(name, sizeof name, "%sspec_%d_%d_camera.png", out.c_str(), mi, wi); SavePng(name, moved, 2);
            rows.push_back(r);
        }
    }
    gSpec = 0;
    printf("\n%-22s %-20s | %-27s | %-17s | %s\n", "", "", "standing still", "", "camera moving");
    printf("%-22s %-20s | %8s %8s %8s | %8s %8s | %8s %8s\n", "", "term handed over as", "error", "flicker", "p99", "err p99", "", "error", "p99");
    for (const SpecRow& r : rows) if (r.ok) printf("%-22s %-20s | %8.3f %8.3f %8.2f | %8.2f %8s | %8.3f %8.2f\n", r.mode, r.way, r.err.mae, r.flicker.mae, r.flicker.p99, r.err.p99, "", r.camera.mae, r.camera.p99);
    // The one thing this must show whatever the numbers are: the settled hand-over is as steady as any (to 0.05 grey levels: the model's own frame-to-frame change under the jitter). The rest is the answer, not a check.
    for (size_t i = 0; i + 4 < rows.size(); i += 5) if (rows[i].ok) for (int k = 1; k < 5; ++k) if (rows[i + k].ok)
        Expect(rows[i].flicker.mae <= rows[i + k].flicker.mae + 0.05, "%s: the settled term flickers no more than the term handed over %s (%.3f against %.3f grey levels a frame)", rows[i].mode, rows[i + k].way, rows[i].flicker.mae, rows[i + k].flicker.mae);
    s.rr.Release(); if (s.sr) { NVSDK_NGX_D3D12_ReleaseFeature(s.sr); s.sr = nullptr; }
    printf("\n%d check(s) failed\n", failures);
    return failures;
}

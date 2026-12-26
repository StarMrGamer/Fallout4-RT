// Contact shadows (rtp::FLAG_CONTACT, F4RHI_CONTACTSHADOWS; rt_common.hlsli ContactShadow): rt_test -contact.
// Included by rt_test.cpp before main.
//
// Scene 9: a slab with a strap lying 0.3 units over it, 0.4 thick - all of it nearer the slab than a shadow ray's
// start, so the rays alone leave the slab beside the strap lit.
static const V3 kStrapSun = Norm({ 0.8f, 0, 0.6f });
static size_t contactStrap;
static void BuildContactScene()
{
    { Object& o = Add(0.6f, 0.6f, 0.6f); o.scene = 9; Quad(o, { -400, -400, 0 }, { 400, -400, 0 }, { 400, 400, 0 }, { -400, 400, 0 }); }
    { Object& o = Add(0.7f, 0.6f, 0.5f); o.scene = 9; Box(o, { 0, 0, 25 }, { 20, 0, 0 }, { 0, 20, 0 }, { 0, 0, 25 }); }                    // the slab: its top at 50
    contactStrap = objects.size(); { Object& o = Add(0.2f, 0.2f, 0.2f); o.scene = 9; Box(o, { 0, 0, 50.5f }, { 1.5f, 0, 0 }, { 0, 20, 0 }, { 0, 0, 0.2f }); }   // the strap: 50.3 .. 50.7
}
static int ContactTests(const std::string& out)
{
    printf("contact shadows: %ux%u drawn inside %ux%u targets\n\n", RW, RH, W, H);
    const UINT kContact = rtp::FLAG_CONTACT;
    printf("a strap 0.3 units over a slab, 0.4 thick (all of it under the shadow rays' start), the sun at 37 degrees:\n");
    Camera sc; sc.fov = 40; sc.eye = { 0, -60, 110 }; sc.target = { 0, 0, 50 }; sc.Update();
    Opt so; so.scene = 9; so.gi = false; so.denoise = false; so.shadowSpp = 1; so.flags = rtp::FLAG_SUN; so.toSun = kStrapSun; gContactReach = 1000; gContactLen = 0;
    auto shot = [&](UINT extra) { Opt o = so; o.flags |= extra; frameIndex = 500; Frame(sc, sc, o); return ReadBack(passes.ShadowResult()); };
    Img plain = shot(0), depth = ReadBack(gDepth.Get()), plainAgain = shot(0), contact = shot(kContact);
    { long d = 0; Expect(SameBits(plain, plainAgain, &d), "(two frames without the switch are bit-identical: %ld pixels differ)", d); }
    struct Zone { double off = 0, on = 0; long n = 0, changed = 0; } band, rest;
    for (int y = 0; y < (int)RH; ++y) for (int x = 0; x < (int)RW; ++x) {
        const float dp = depth.at(x, y)[0]; if (dp >= 0.99999f) continue;
        const V3 p = sc.Unproject(x + 0.5f, y + 0.5f, dp); const float a = plain.at(x, y)[0], b = contact.at(x, y)[0];
        const bool top = std::fabs(p.z - 50) < 0.05f && std::fabs(p.x) < 19.9f && std::fabs(p.y) < 19.9f; const float d = -1.5f - p.x;   // d: beyond the strap's edge, on the side its shadow falls to
        Zone* z = top && std::fabs(p.y) < 15 && d > 0.1f && d < 0.7f ? &band : !(top && d > -0.1f && d < 1.3f) ? &rest : nullptr; if (!z) continue;
        z->off += a; z->on += b; ++z->n; if (a != b) ++z->changed;
    }
    if (band.n) { band.off /= band.n; band.on /= band.n; } if (rest.n) { rest.off /= rest.n; rest.on /= rest.n; }
    SavePng(out + "contact_off.png", plain, 2); SavePng(out + "contact_on.png", contact, 2);
    Expect(band.n > 500 && band.off > 0.97, "switch off: the slab beside the strap is lit - the rays start above the strap: %.3f over %ld pixels", band.off, band.n);
    Expect(band.on < 0.1, "switch on: the same pixels are in the strap's shadow: %.3f", band.on);
    Expect(rest.n > 100000 && (double)rest.changed / rest.n < 0.002, "everywhere else the mask is as without the switch: %ld of %ld pixels differ (%.4f %%), mean %.4f against %.4f", rest.changed, rest.n, 100.0 * rest.changed / rest.n, rest.on, rest.off);
    objects[contactStrap].on = false; Img bare = shot(0), bareOn = shot(kContact); objects[contactStrap].on = true;
    { long d = 0, n = 0; for (int y = 0; y < (int)RH; ++y) for (int x = 0; x < (int)RW; ++x) { ++n; if (bare.at(x, y)[0] != bareOn.at(x, y)[0]) ++d; }
      Expect((double)d / n < 0.002, "without the strap the switch darkens nothing to speak of: %ld of %ld pixels differ (%.4f %%)", d, n, 100.0 * d / n); }
    gContactReach = 20; Img close = shot(kContact); gContactReach = 1000;
    { long d = 0; Expect(SameBits(plain, close, &d), "pixels beyond the reach get no march: with a reach of 20 units the mask is bit-identical to the switch off (%ld pixels differ)", d); }

    // false shadows where nothing is in contact: the open box and the interior, a jittered projection, eight frames each
    printf("\nscenes with nothing in contact (how many pixels the switch darkens; jittered projection, 8 frames):\n");
    for (int scene = 0; scene < 2; ++scene) {
        Camera c; c.eye = { 0, -700, 380 }; c.target = { 0, 0, 110 }; if (scene) c = InteriorCamera(); c.Update();
        Opt o; o.scene = scene; o.gi = false; o.denoise = false; long d = 0, n = 0; double lost = 0;
        for (int k = 0; k < 8; ++k) { Img a, b; for (int on = 0; on < 2; ++on) { Opt q = o; if (on) q.flags |= kContact; gAutoJitter = true; frameIndex = 900 + k; Frame(c, c, q); gAutoJitter = false; (on ? b : a) = ReadBack(passes.ShadowResult()); }
            for (int y = 0; y < (int)RH; ++y) for (int x = 0; x < (int)RW; ++x) { ++n; const float da = a.at(x, y)[0] - b.at(x, y)[0]; if (da != 0) { ++d; lost += da; } } }
        Expect((double)d / n < 0.005, "%s: %ld of %ld pixels differ (%.4f %%); mean light lost %.5f", scene ? "the interior" : "the open box (bar, card, glass)", d, n, 100.0 * d / n, lost / n);
    }

    // bump-mapped ground seen at a low angle, the sun low and ahead: nothing is in contact, and the shading normal says little about the depth's slope
    printf("\nbump-mapped ground at a low angle, low sun (the slab's floor from 40 units up; stand-in normal map 0.6; jittered, 8 frames):\n");
    {
        Camera c; c.fov = 60; c.eye = { 0, -390, 40 }; c.target = { 0, 300, 0 }; c.Update();
        Opt o = so; o.toSun = Norm({ 0.35f, 0.9f, 0.26f }); const float bumpWas = gBump; gBump = 0.6f; long lit = 0, lost = 0;
        for (int k = 0; k < 8; ++k) { Img a, b; for (int on = 0; on < 2; ++on) { Opt q = o; if (on) q.flags |= kContact; gAutoJitter = true; frameIndex = 1200 + k; Frame(c, c, q); gAutoJitter = false; (on ? b : a) = ReadBack(passes.ShadowResult()); }
            Img dp = ReadBack(gDepth.Get());
            for (int y = 0; y < (int)RH; ++y) for (int x = 0; x < (int)RW; ++x) { const float d = dp.at(x, y)[0]; if (d >= 0.99999f) continue; const V3 p = c.Unproject(x + 0.5f, y + 0.5f, d);
                if (std::fabs(p.z) > 0.05f || std::fabs(p.x) < 120 || p.y < -300 || std::fabs(p.x) > 390 || p.y > 390) continue;   // the open floor, away from the slab and its shadow
                if (a.at(x, y)[0] > 0.5f) { ++lit; if (b.at(x, y)[0] < 0.5f) ++lost; } } }
        gBump = bumpWas;
        Expect(lit > 20000 && (double)lost / lit < 0.002, "lit floor pixels the switch darkens: %ld of %ld (%.3f %%)", lost, lit, 100.0 * lost / (lit ? lit : 1));
    }

    printf("\nGPU time of the sun's trace, the open box, one ray a pixel (the march runs on every lit pixel within reach - here all of them):\n");
    { Camera c; c.eye = { 0, -700, 380 }; c.target = { 0, 0, 110 }; c.Update(); Opt o; o.gi = false; o.denoise = false; gContactReach = 1e6f;
      double ms[2], lo[2]; for (int k = 0; k < 2; ++k) { Opt q = o; if (k) q.flags |= kContact; Time(c, q, 30); ms[k] = passMs["shadow trace"]; lo[k] = passLow["shadow trace"]; }
      printf("        %ux%u: switch off %.3f ms (%.3f), on %.3f ms (%.3f): the march costs %.3f ms (%.3f among the least disturbed frames)\n", RW, RH, ms[0], lo[0], ms[1], lo[1], ms[1] - ms[0], lo[1] - lo[0]);
      gContactReach = 1000; }
    printf("\n%s (%d failed)\n", failures ? "FAILED" : "ALL PASSED", failures);
    return failures ? 1 : 0;
}

// Glowing shapes as lights (F4RHI_EMISSIVE_LIGHTS; docs\port\rt_emissive.md): what a shape that gives off light
// - a sign, a screen, a glowing panel - and has no lamp of its own becomes in the local lights' list (rt_lights.hlsl,
// and the list the indirect light's hits read). Plain C++, no Direct3D: f4rhi.cpp feeds it and rhi\rt\test\lights_test.cpp
// checks it.
//
// The light a small source of radiance E and area A gives a surface facing it at distance d is E x A / (pi d^2) (in the
// units of the lists: what a surface facing the light receives, which the game's composite multiplies by the albedo).
// The game's lights do not fall off by the square of the distance but by (1 - d / radius)^2.2, so:
//   power    P = scale x luma(E) x A / pi, shared among the shape's points;
//   radius   where the inverse-square light has fallen to `floor`: sqrt(P / floor), `maxRadius` at most;
//   colour   such that the game's falloff gives what the inverse square gives at a third of the radius, `cap` at most.
// With the radius not cut the colour's luma is the same for every source (9 x floor / (2/3)^2.2): a larger or brighter
// shape reaches FURTHER, it does not burn its surroundings. A shape whose radius would be under `minRadius` gets no light.
//
// Shape: a box (centre, three axes, half extents) and, for a flat shape that shows one side (a screen, a panel on a
// wall), the side it shows. A one-sided shape becomes hemisphere lights just off its face: they light only what is in
// front of it, so neither the shape itself nor the wall behind it is in the way or lit. Any other shape becomes point
// lights along its middle whose shadow rays stop short of them by the shape's smallest half extent (LIGHT_SKIP: the
// mechanism of a bulb inside its shade), so the shape does not shadow its own light. A long shape (a tube, a wide
// screen) is split into up to 4 points along its longest axis.
#pragma once
#include <math.h>

namespace rtp {

struct EmissiveRules {
    float scale = 1.0f;        // F4RHI_EMISSIVE_LIGHTS_SCALE: multiplies the power (so the radius goes with its square root)
    float floor = 0.02f;       // the light at the radius, were it to fall off by the inverse square
    float minRadius = 40.0f;   // F4RHI_EMISSIVE_LIGHTS_MIN: no light for a shape whose radius would be less (size x brightness too small)
    float maxRadius = 256.0f;  // F4RHI_EMISSIVE_LIGHTS_RADIUS: the most a light reaches
    float cap = 0.6f;          // F4RHI_EMISSIVE_LIGHTS_CAP: the most a light's colour (luma) may be
    float split = 96.0f;       // one more point for every this many units of the longest axis (4 points at most)
};
struct EmissiveShapeIn {
    float centre[3];
    float axis[3][3];          // unit vectors
    float half[3];             // half extents along them
    float area;                // of the surface that glows (both faces of a closed shape counted)
    float normal[3];           // unit: the side a flat one-sided shape shows; all 0: none
    float emissive[3];         // radiance, linear
};
enum EmissiveRefusal { ER_NONE, ER_DARK, ER_SMALL };

// The lights of one shape: up to 4 into out; returns their number (0: none, *why says which rule). *radiusOut: their radius.
template <class L>
inline unsigned EmissiveLightsFor(const EmissiveShapeIn& s, const EmissiveRules& r, L* out, int* why = nullptr, float* radiusOut = nullptr)
{
    if (why) *why = ER_DARK; if (radiusOut) *radiusOut = 0;
    const float lum = 0.2126f * s.emissive[0] + 0.7152f * s.emissive[1] + 0.0722f * s.emissive[2];
    if (!(lum > 0) || !(s.area > 0) || !(r.scale > 0)) return 0;
    int a0 = 0, a2 = 0; for (int k = 1; k < 3; ++k) { if (s.half[k] > s.half[a0]) a0 = k; if (s.half[k] < s.half[a2]) a2 = k; }
    const bool oneSided = s.normal[0] * s.normal[0] + s.normal[1] * s.normal[1] + s.normal[2] * s.normal[2] > 0.25f;
    const float len = 2 * s.half[a0]; unsigned n = r.split > 0 ? (unsigned)(len / r.split) + 1 : 1; if (n > 4) n = 4; if (n < 1) n = 1;
    // (a closed shape shows a quarter of its surface to any one side, as a sphere does)
    const float power = r.scale * lum * (oneSided ? s.area : 0.25f * s.area) / (3.14159265f * n);
    float radius = sqrtf(power / r.floor);
    if (!(radius >= r.minRadius)) { if (why) *why = ER_SMALL; return 0; }
    if (radius > r.maxRadius) radius = r.maxRadius;
    float peak = power / ((radius / 3) * (radius / 3) * 0.4099f);   // (2/3)^2.2
    if (peak > r.cap) peak = r.cap;
    float off = 0; if (oneSided) { for (int k = 0; k < 3; ++k) off += fabsf(s.normal[0] * s.axis[k][0] + s.normal[1] * s.axis[k][1] + s.normal[2] * s.axis[k][2]) * s.half[k]; off += 2; }
    unsigned skip = (unsigned)((s.half[a2] + 4 + 3.999f) / 4); if (skip > 15) skip = 15;   // 60 units at most
    for (unsigned i = 0; i < n; ++i) {
        L l = {}; const float t = ((2 * i + 1) / (float)n - 1) * s.half[a0];
        for (int k = 0; k < 3; ++k) { l.pos[k] = s.centre[k] + s.axis[a0][k] * t + s.normal[k] * off; l.color[k] = s.emissive[k] / lum * peak; }
        l.radius = radius; l.atten[0] = 0; l.atten[1] = 1; l.atten[2] = 1; l.axis[0] = 1;
        if (oneSided) { l.flags = 2u /* LIGHT_HEMI */; for (int k = 0; k < 3; ++k) l.axis[k] = s.normal[k]; }
        else l.flags = skip << 10 /* LIGHT_SKIP_SHIFT */;
        out[i] = l;
    }
    if (why) *why = ER_NONE; if (radiusOut) *radiusOut = radius;
    return n;
}

}

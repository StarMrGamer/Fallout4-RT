// Test-only shaders for refl_test.cpp: they stand in for the game around the reflection pass. `gbuffer` and
// `gmaterial` draw what the game's G-buffer pass would hand over, in the game's conventions and into the rendered
// rectangle only (depth not reversed in depthMin..1, target 27's normal encoding, motion as previous uv minus current
// uv without jitter, target 30's gloss and strength); `composite` is the game's lit picture with the traced
// reflection added the way f4rhi adds it (next frame's "last frame's lit colour"); `reference` is the answer the pass
// is checked against, computed another way (many rays a pixel, drawn from the distribution of normals instead of the
// visible normals and weighted, every hit lit in full).
//
// Test conventions in the instance record (nothing the game uses): pad0 = gloss, alphaRef = specular strength,
// uvRect.z = edge of a checker pattern in scene units (0: plain), uvRect.w = the darker checker's colour factor.
// Per frame, in constants the reflection pass does not read: g_giSpp = the one moving instance, g_ambX.w / g_ambY.w /
// g_ambZ.w = how far it moved since last frame.
#include "../rt_reflect.hlsl"

// The sky the test's world has (refl_test.cpp builds the cube map from the same formula: TestSky there).
float3 TestSky(float3 d)
{
    float up = saturate(d.z);
    float3 c = lerp(float3(0.85, 0.80, 0.70), float3(0.15, 0.35, 0.90), sqrt(up));
    return c + float3(1.6, 0.9, 0.3) * pow(saturate(dot(d, normalize(float3(-0.3, 0.9, 0.3)))), 6);
}
// The surface colour the game's picture has: the instance's colour, checkered where the test says so. The traced
// scene only knows the instance's mean colour (as the game's colour table: one colour a texture).
float3 TestAlbedo(RtInstance i, float3 at)
{
    if (i.uvRect.z <= 0) return i.albedo;
    float3 c = floor(at / i.uvRect.z + 0.001); bool dark = (int(c.x + c.y + c.z) & 1) != 0;
    return i.albedo * (dark ? i.uvRect.w : 2 - i.uvRect.w);   // (mean = the instance's colour)
}
// Direct light as the test's "game" draws it: sun with a hard shadow, every local light, the ambient.
float3 TestLight(float3 at, float3 n)
{
    float3 from = at + n * g_rayBias, light = Sky(n) * r_hitAmbient;
    if (g_flags & RT_FLAG_SUN) { float nl = dot(n, g_toSun); if (nl > 0) light += g_sunColor * nl * Visibility(from, g_toSun, 0, g_shadowRayLength); }
    return light + LocalLights(at, n, from, 0, 0, true);
}
float2 UnjitteredUv(float4 clipNow) { return GbufUv(clipNow) - r_jitter; }

// u_0 depth, u_1 normal, u_2 motion. p_a, p_b: near and far plane distances (floats). Dispatch over the rectangle.
[numthreads(8, 8, 1)]
void gbuffer(uint3 id : SV_DispatchThreadID)
{
    GbufView v = View(); uint2 px = id.xy; if (any(px >= uint2(v.rect))) return;
    float zn = asfloat(p_a), zf = asfloat(p_b);
    float3 d = GbufViewDir(v, px + 0.5);
    float3 forward = float3(g_viewToWorld[0][2], g_viewToWorld[1][2], g_viewToWorld[2][2]);   // (the view axis itself: with a jittered projection the centre of the picture is not on it)
    RtHit h;
    if (!Closest(g_cameraPos, d, zn, 1e6, h)) { u_0[px] = 1; u_1[px] = 0.5; u_2[px] = 0; return; }
    float3 at = g_cameraPos + d * h.t;
    float z = dot(at - g_cameraPos, forward);
    float ndcZ = zf / (zf - zn) - zf * zn / (zf - zn) / z;
    u_0[px] = g_depthMin + ndcZ * (1 - g_depthMin);
    float3 nv = mul(h.normal, (float3x3)g_viewToWorld);
    u_1[px] = float4(nv.xy / sqrt(8 * (1 - nv.z)) + 0.5, 0, 0);
    float3 was = at; if (h.inst == g_giSpp) was -= float3(g_ambX.w, g_ambY.w, g_ambZ.w);
    float2 now = UnjitteredUv(mul(r_worldToClip, float4(at, 1)));
    u_2[px] = float4(GbufUv(mul(g_worldToPrevClip, float4(was, 1))) - now, 0, 0);
}
// u_0 the material target: gloss, strength, instance id / 255 (test only), material id 255.
[numthreads(8, 8, 1)]
void gmaterial(uint3 id : SV_DispatchThreadID)
{
    GbufView v = View(); uint2 px = id.xy; if (any(px >= uint2(v.rect))) return;
    RtHit h;
    if (!Closest(g_cameraPos, GbufViewDir(v, px + 0.5), asfloat(p_a), 1e6, h)) { u_0[px] = float4(0, 0, 1, 1); return; }
    RtInstance i = g_instances[h.inst];
    u_0[px] = float4(i.thin, i.alphaRef, h.inst / 255.0, 1);   // (gloss rides in the record's spare float, `thin`; no object here is RT_INST_THIN)
}

// The lit picture. t_a: the reflection pass's result (null: none). u_0: the picture, linear; a = 1.
// p_a: 0 with the reflection, 1 without, 2 the reflection term alone.
[numthreads(8, 8, 1)]
void composite(uint3 id : SV_DispatchThreadID)
{
    GbufView v = View(); uint2 px = id.xy; if (any(px >= uint2(v.rect))) return;
    float3 d = GbufViewDir(v, px + 0.5), pos; float dist;
    if (!GbufSurface(v, px, pos, dist)) { u_0[px] = float4(TestSky(d), 1); return; }
    float4 m = t_material.Load(int3(px, 0)); RtInstance i = g_instances[uint(m.z * 255 + 0.5)];
    float3 n = GbufNormal(px);
    float3 c = i.emissive + TestAlbedo(i, pos) * TestLight(pos, n);
    float4 r = t_a.Load(int3(px, 0));
    float3 refl = max(r.rgb, 0) * (r.a * ReflWeight(0, m.x, m.y, dot(n, -d), 0, 0));
    u_0[px] = float4(p_a == 2 ? refl : p_a == 1 ? c : c + refl, 1);
}

// ---- the reference --------------------------------------------------------------------------------------------------
// (Pcg: rt_common.hlsli's, the same function; this file had its own before the merge with w3-lights)
// u_0: rgb = the lobe's mean radiance at every pixel of the rectangle the pass would trace at, a = what the mirror direction
// meets (0: nothing traced here; 1: sky; 2 + instance). p_a: rays a pixel in its low 8 bits, the rest tells one batch of rays from the next. p_b bit 0: hits show the picture's
// colour (TestAlbedo: what last frame's lit colour gives), else the instance's mean colour (what a hit lit by the pass
// gives); bit 1: misses return the ambient instead of the sky.
[numthreads(8, 8, 1)]
void reference(uint3 id : SV_DispatchThreadID)
{
    GbufView v = View(); uint2 px = id.xy; if (any(px >= uint2(v.rect))) return;
    float3 pos; float dist; u_0[px] = 0;
    if (!GbufSurface(v, px, pos, dist)) return;
    float4 m = t_material.Load(int3(px, 0));
    if (ReflCoverage(m, r_glossMin, r_glossFade, r_strengthMin) <= 0) return;
    float3 n = GbufNormal(px), toEye = normalize(g_cameraPos - pos); float a = min(ReflAlpha(m.x), r_alphaCap);
    float3 t, b; Basis(n, t, b); float3 ve = float3(dot(toEye, t), dot(toEye, b), dot(toEye, n));
    float3 from = pos + n * Bias(dist), sum = 0; float wSum = 0; uint count = p_a & 255u, seed = Pcg(px.x + px.y * 8192u + (p_a >> 8) * 0x9e3779b9u);
    for (uint s = 0; s < count; ++s) {
        seed = Pcg(seed); float u1 = (seed >> 8) / 16777216.0; seed = Pcg(seed); float u2 = (seed >> 8) / 16777216.0;
        float ct = sqrt((1 - u1) / (1 + (a * a - 1) * u1)), st = sqrt(max(0, 1 - ct * ct)), phi = 6.2831853 * u2;
        float3 hv = float3(st * cos(phi), st * sin(phi), ct); float vh = dot(ve, hv); if (vh <= 0) continue;
        float w = vh / ct;   // visible normals over normals x cosine, up to a factor that is the same for every ray of the pixel
        float3 ld = reflect(-ve, hv); if (ld.z < 0.01) ld.z = 0.02 - ld.z;
        float3 dir = normalize(t * ld.x + b * ld.y + n * ld.z), c; RtHit h;
        if (Closest(from, dir, 0, r_rayLength, h)) {
            float3 at = from + dir * h.t; RtInstance i = g_instances[h.inst];
            c = h.emissive + ((p_b & 1) ? TestAlbedo(i, at) : i.albedo) * TestLight(at, h.normal);
        } else c = (p_b & 2) ? Sky(dir) : TestSky(dir);
        float l = Luma(c); if (l > r_clampLuma) c *= r_clampLuma / l;
        sum += c * w; wSum += w;
    }
    RtHit hm; float3 md = reflect(-toEye, n); uint code = 1;
    if (Closest(from, md, 0, r_rayLength, hm)) code = 2 + hm.inst;
    u_0[px] = float4(wSum > 0 ? sum / wSum : 0, code);
}

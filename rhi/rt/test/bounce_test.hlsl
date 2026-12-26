// Test-only: the reference the radiance cache is measured against (bounce_test.inl; docs\port\rt_bounces.md).
// `pathref` path-traces the indirect light of the trace grid's pixels with a set number of bounces, every light of a
// hit's grid cell with its own shadow ray, no cache, no screen-space sources, no denoiser: with one bounce it is what
// rt_gi.hlsl's trace gives with RT_FLAG_ALL_LIGHTS, with N it is the light that arrives after at most N reflections.
// u_0 (trace grid): rgb = the cosine-weighted mean of incoming radiance, as rt_gi.hlsl's trace writes.
// p_a: bounces (bits 0-7), paths a pixel (bits 8-23); p_b: a seed (the caller averages several dispatches).
#include "../rt_common.hlsli"

uint PrHash(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }
float PrNext(inout uint s) { s = s * 747796405u + 2891336453u; uint w = ((s >> ((s >> 28) + 4)) ^ s) * 277803737u; w ^= w >> 22; return (w >> 8) * (1.0 / 16777216.0); }

[numthreads(8, 8, 1)]
void pathref(uint3 id : SV_DispatchThreadID)
{
    uint2 hp = id.xy, px = hp * 2;
    if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float3 pos;
    if (!SurfaceAt(px, pos)) { u_0[hp] = 0; return; }
    float3 n0 = DecodeNormal(t_normal.Load(int3(px, 0)));
    uint bounces = max(p_a & 255, 1u), paths = max((p_a >> 8) & 0xffff, 1u);
    uint seed = PrHash(hp.x + PrHash(hp.y + PrHash(p_b)));
    float3 sum = 0;
    for (uint s = 0; s < paths; ++s) {
        float3 o = pos + n0 * Bias(length(pos - g_cameraPos)), n = n0, through = 1, light = 0;
        for (uint b = 1; b <= bounces; ++b) {
            float3 d = CosineSample(n, float2(PrNext(seed), PrNext(seed)));
            RtHit h;
            if (!Closest(o, d, 0, g_giRayLength, h)) { light += through * Sky(d); break; }
            if (h.back && (g_flags & RT_FLAG_BACK_BLACK)) break;
            float3 at = o + d * h.t, from = at + h.normal * g_rayBias, direct = 0;
            if (g_flags & RT_FLAG_SUN) {
                float nl = dot(h.normal, g_toSun);
                if (nl > 0) direct += g_sunColor * nl * Visibility(from, SunSample(float2(PrNext(seed), PrNext(seed))), 0, g_shadowRayLength);
            }
            direct += LocalLights(at, h.normal, from, 0, 0, true);
            light += through * (h.emissive + h.albedo * direct);
            through *= h.albedo; o = from; n = h.normal;
        }
        sum += light;
    }
    u_0[hp] = float4(sum / paths, 1);
}

// The radiance cache's update pass (check R10; docs\port\rt_bounces.md; the cache itself: rt_cache.hlsli).
// One dispatch over the table, 1024 slots a row. Each cell that a hit asked for this frame or last sends a few
// cosine-weighted rays from the point offered to it (or from its anchor), shades what they hit with Shade() - direct
// light by shadow rays, glow, the colour table, and the CACHE at that hit, which is what makes bounces add up over
// frames - and moves its light toward their mean. Run through rtp::Passes::Custom, so every binding of rt_common.hlsli
// is there. p_a = 1: the table is cleared instead.
// The header (after the last cell): words 0..3 count the cells updated in frame & 3; the count of the frame before
// sets how many rays a cell may send, or (more cells than rays) which share of the cells is updated this frame.
#define RT_CACHE_UPDATE   // Shade(): no screen-space sources (the cache must not depend on where the camera looks)
#include "rt_gi.hlsl"

[numthreads(8, 8, 1)]
void cache_update(uint3 id : SV_DispatchThreadID)
{
    uint slot = id.y * 1024 + id.x; if (slot > c_mask) return;
    uint i = slot * RC_WORDS, header = (c_mask + 1) * RC_WORDS, w;
    if (p_a == 1) { for (w = 0; w < RC_WORDS; ++w) g_cache[i + w] = 0; if (slot == 0) for (w = 0; w < RC_WORDS; ++w) g_cache[header + w] = 0; return; }
    if (slot == 0) g_cache[header + ((c_frame + 1) & 3)] = 0;
    if (!g_cache[i]) return;
    uint unasked = c_frame - g_cache[i + 1];
    if (unasked > c_evict) { g_cache[i + 11] = 0; g_cache[i + 6] = 0; g_cache[i] = 0; return; }
    if (unasked > 1) return;   // it keeps its light, and is brought up to date when asked for again
    InterlockedAdd(g_cache[header + (c_frame & 3)], 1u);
    uint live = g_cache[header + ((c_frame - 1) & 3)], samples = 1;
    if (live > c_budget) { uint stride = (live + c_budget - 1) / c_budget; if ((slot + c_frame) % stride) return; }
    else if (live) samples = clamp(c_budget / live, 1u, c_maxSamples);

    uint meta = g_cache[i + 11], level = (meta >> 12) & 15;
    if (!RC_COUNT(meta)) return;   // being made at this moment by a hit of this very pass
    uint count = RC_COUNT(meta) - 1;
    if (((c_frame - (meta >> 16)) & 4095) > 8) count = min(count, 1u);   // not updated for a while: what it holds may be of another time
    float3 p = float3(asfloat(g_cache[i + 2]), asfloat(g_cache[i + 3]), asfloat(g_cache[i + 4])), n = OctDecode(g_cache[i + 5]);
    uint offered = g_cache[i + 6]; float size = RcSize(level);
    if ((offered >> 31) && level < 5) {   // (in the largest cells ten bits an axis are too coarse to stay on the surface)
        p = floor(p / size) * size + (float3(offered & 1023, (offered >> 10) & 1023, (offered >> 20) & 1023) + 0.5) * (size / 1024);
        n = OctDecode(g_cache[i + 7]);
    }
    p -= c_origin;
    float3 from = p + n * g_rayBias, sum = 0;
    for (uint s = 0; s < samples; ++s) {
        uint k = c_frame * 8 + s, r = RcHash(slot + RcHash(k));
        float3 d = CosineSample(n, float2((r & 0xffff) / 65536.0, (r >> 16) / 65536.0));
        RtHit h; float3 c;
        if (Closest(from, d, 0, g_giRayLength, h)) c = Shade(uint2(slot & 1023, slot >> 10), k, from + d * h.t, d, h); else c = Sky(d);
        float l = Luma(c); if (l > g_giClamp) c *= g_giClamp / l;
        sum += c;
    }
    sum /= samples;
    float3 e = count ? lerp(RcRgb(i), sum, 1.0 / (min(count, c_history) + 1.0)) : sum;
    if (!(all(e >= 0) && all(e < 1e6))) e = 0;
    g_cache[i + 8] = asuint(e.x); g_cache[i + 9] = asuint(e.y); g_cache[i + 10] = asuint(e.z);
    g_cache[i + 11] = min(count + 2, 4095u) | (level << 12) | ((c_frame & 4095) << 16) | (min((g_cache[i + 11] >> 28) + 1, 15u) << 28);   // (the run of clean updates read afresh: a hit may have ended it meanwhile)
}

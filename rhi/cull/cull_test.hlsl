// The bounds test of the feedback occlusion culling (rhi\cull\f4cull_core.cpp; docs/port/native_culling.md "C3 as built").
// One thread per bound. The answer for a bound is not "hidden or not" but "hidden, and it stays hidden while the camera
// moves up to d": the processor knows, when it uses the answer a frame or two later, how far the camera really moved
// since the depth was drawn, and hides the object only if the answer covers that distance.
//
//   0        visible (or not provable: touches the near plane, not wholly on screen, pyramid too coarse)
//   1        hidden from exactly this camera position
//   2 + k    hidden for every camera position within levelBase * 2^k of this one (k = 0 .. levels - 1)
// bits 8..31: the area of the bound's screen rectangle in pixels (for the statistics of late objects).
//
// Why a level holds. Let the camera move by d. A point of the object at view distance wb moves on the screen, relative
// to an occluder at view distance wo < wb, by at most P = focal * d * (1/wo - 1/wb) pixels. So:
//   (a) every depth pixel within P of the bound's rectangle must be nearer than the bound's nearest point, and
//   (b) no two neighbouring depth pixels in that area may differ by a step that opens to more than gapPx pixels
//       under that move (focal * d * step in 1/w): at such an edge the nearer surface hides a strip nothing is known
//       about, and the object could be seen through it.
//   (c) the area holds no silhouette (two neighbouring depth pixels whose view distances differ by more than the
//       factor 1 + silhouette): see cull_hzb.hlsl. This is what makes turning on the spot safe.
// wo is taken as the nearest depth anywhere within capPx of the rectangle; a level that needs P > capPx fails.
// Moving occluders and objects that write depth while being see-through are not covered (see the document).
#pragma pack_matrix(row_major)

cbuffer Cull : register(b0) {
    row_major float4x4 viewProj;        // camera-relative position (world - posAdjust) -> clip, for column vectors
    float3 posAdjust; uint count;
    float2 screen;            // the rendered rectangle of the depth buffer, in pixels
    uint2 dim;                // pyramid level 0
    uint mips; float depthOffset, depthScale, projA;   // stored depth = depthOffset + depthScale * ndc; ndc = projA + projB / w
    float projB, focal, gapPx, capPx;                   // focal: pixels a point at w = 1 moves when the camera moves 1 sideways
    uint levels; float levelBase; uint edge; float depthSlack;
    float silhouette;         // rule (c); 0: off
    float guardPx;            // the rectangle is widened by this much: rasterizer rounding, temporal jitter, an occluder that moves
};

StructuredBuffer<float4> spheres : register(t0);
Texture2D<float4> hzb : register(t1);
RWStructuredBuffer<uint> result : register(u0);

// farthest depth, nearest depth, largest step and largest distance ratio over a pixel rectangle; ok false: the pyramid cannot answer (too coarse)
float4 Region(float2 lo, float2 hi, out bool ok)
{
    uint2 t0 = min(uint2(lo * float2(dim) / screen), dim - 1);
    uint2 t1 = min(uint2(hi * float2(dim) / screen), dim - 1);
    uint level = 0;
    while (level + 1 < mips && (((t1.x >> level) - (t0.x >> level)) > 3 || ((t1.y >> level) - (t0.y >> level)) > 3)) ++level;
    uint2 a = t0 >> level, b = t1 >> level;
    ok = !(b.x - a.x > 3 || b.y - a.y > 3);
    if (!ok) return float4(1, 0, 1, 1e9);
    float4 r = float4(0, 1, 0, 0);
    for (uint y = a.y; y <= b.y; ++y) for (uint x = a.x; x <= b.x; ++x) {
        float4 t = hzb.Load(int3(x, y, level));
        r = float4(max(r.x, t.x), min(r.y, t.y), max(r.z, t.z), max(r.w, t.w));
    }
    return r;
}
bool OnScreen(float2 lo, float2 hi) { return lo.x >= 0 && lo.y >= 0 && hi.x <= screen.x - 1 && hi.y <= screen.y - 1; }

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x; if (i >= count) return;
    float4 s = spheres[i]; s.xyz -= posAdjust;
    float minNdc = 1e30, maxW = 0; float2 lo = 1e30, hi = -1e30; bool behind = false;
    for (uint k = 0; k < 8; ++k) {
        float3 c = s.xyz + s.w * float3((k & 1) ? 1.0 : -1.0, (k & 2) ? 1.0 : -1.0, (k & 4) ? 1.0 : -1.0);
        float4 p = mul(viewProj, float4(c, 1));
        if (p.w <= 1e-3) { behind = true; break; }             // touches or crosses the camera plane: no rectangle
        float3 n = p.xyz / p.w;
        float2 px = float2(n.x * 0.5 + 0.5, 0.5 - n.y * 0.5) * screen;
        lo = min(lo, px); hi = max(hi, px); minNdc = min(minNdc, n.z); maxW = max(maxW, p.w);
    }
    if (behind || minNdc <= 0) { result[i] = 0; return; }       // in front of the near plane in part: call it visible
    lo -= guardPx; hi += guardPx;
    const uint area = (uint)min((hi.x - lo.x) * (hi.y - lo.y), 16777215.0) << 8;
    if (!OnScreen(lo, hi)) { result[i] = area; return; }        // what is off screen was not drawn: nothing is known about it
    const float zb = depthOffset + depthScale * minNdc - depthSlack;
    bool ok; float4 t = Region(lo, hi, ok);
    if (!ok || !(zb > t.x) || (silhouette > 0 && t.w > silhouette)) { result[i] = area; return; }
    uint level = 1;
    // the nearest occluder that can matter: anything within capPx of the rectangle
    float4 cap = Region(max(lo - capPx, 0), min(hi + capPx, screen - 1), ok);
    if (ok) {
        const float invWo = max((((cap.y - depthOffset) / depthScale) - projA) / projB, 0);   // 1 / view distance of the nearest depth
        const float par = max(invWo - 1.0 / maxW, 0);
        const float stepToInvW = 1.0 / (depthScale * abs(projB));
        for (uint k = 0; k < levels; ++k) {
            const float d = levelBase * (float)(1u << k);
            const float P = focal * d * par;
            if (P > capPx) break;
            float2 l2 = lo - P, h2 = hi + P;
            if (!OnScreen(l2, h2)) break;
            float4 r = Region(l2, h2, ok);
            if (!ok || !(zb > r.x) || (silhouette > 0 && r.w > silhouette)) break;
            if (edge && focal * d * r.z * stepToInvW > gapPx) break;
            level = 2 + k;
        }
    }
    result[i] = area | level;
}

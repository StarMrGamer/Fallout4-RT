// Depth pyramid of the feedback occlusion culling (rhi\cull\f4cull_core.cpp; docs/port/native_culling.md "C3 as built").
// Depth is 0 near, 1 far (the game: 0.01 + 0.99 x NDC depth for the world, below 0.01 for first-person geometry).
// A texel holds, of every depth pixel its area touches:
//   x  the FARTHEST depth          ("the object's nearest point is farther than this" proves the object hidden)
//   y  the NEAREST depth           (how near an occluder in this area can be: bounds the parallax when the camera moves)
//   z  the largest depth step between two neighbouring pixels (a silhouette edge: what is behind the nearer surface
//      there is not known, and a gap opens at such an edge when the camera moves sideways)
//   w  the largest RATIO of view distances between two neighbouring pixels, minus 1 (0.5: one surface is half as far
//      again as its neighbour). A large ratio is a silhouette. Between the two pixels a sliver of something farther
//      can show that no pixel centre hit in this frame and one will hit in the next (the picture shifts by a fraction
//      of a pixel every frame, and by more when the camera turns): nothing is hidden on the strength of such an area.
// Level 0 has power-of-two sides, not the depth buffer's; only the rendered rectangle srcW x srcH of the depth texture
// is read (dynamic resolution).
cbuffer C : register(b0) { uint srcW, srcH, dstW, dstH; float zInf; }   // zInf: the stored depth of a point infinitely far away
RWTexture2D<float4> dst : register(u0);

#ifdef MIP0
Texture2D<float> src : register(t0);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= dstW || id.y >= dstH) return;
    uint x0 = id.x * srcW / dstW, x1 = min(srcW - 1, ((id.x + 1) * srcW + dstW - 1) / dstW - 1);
    uint y0 = id.y * srcH / dstH, y1 = min(srcH - 1, ((id.y + 1) * srcH + dstH - 1) / dstH - 1);
    float far = 0, near = 1, step = 0, ratio = 0;
    for (uint y = y0; y <= y1; ++y) for (uint x = x0; x <= x1; ++x) {
        float z = src.Load(int3(x, y, 0));
        float zr = src.Load(int3(min(x + 1, srcW - 1), y, 0)), zd = src.Load(int3(x, min(y + 1, srcH - 1), 0));
        far = max(far, z); near = min(near, z); step = max(step, max(abs(z - zr), abs(z - zd)));
        ratio = max(ratio, (zInf - min(z, min(zr, zd))) / max(zInf - max(z, max(zr, zd)), 1e-7) - 1.0);
    }
    dst[id.xy] = float4(far, near, step, ratio);
}
#else
Texture2D<float4> src : register(t0);
[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= dstW || id.y >= dstH) return;
    uint2 p = id.xy * 2, q = min(p + 1, uint2(srcW - 1, srcH - 1));
    float4 a = src.Load(int3(p.x, p.y, 0)), b = src.Load(int3(q.x, p.y, 0)), c = src.Load(int3(p.x, q.y, 0)), d = src.Load(int3(q.x, q.y, 0));
    dst[id.xy] = float4(max(max(a.x, b.x), max(c.x, d.x)), min(min(a.y, b.y), min(c.y, d.y)), max(max(a.z, b.z), max(c.z, d.z)), max(max(a.w, b.w), max(c.w, d.w)));
}
#endif

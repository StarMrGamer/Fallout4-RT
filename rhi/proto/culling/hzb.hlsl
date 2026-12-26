// Depth pyramid of the prototype: each texel holds the FARTHEST depth (largest value; depth is 0 near, 1 far) of
// everything under it, so "nearest point of the object is farther than this" proves the object hidden.
// Level 0 has power-of-two sides, not the depth buffer's: a texel takes every depth pixel its area touches.
cbuffer C : register(b0) { uint srcW, srcH, dstW, dstH; }
Texture2D<float> src : register(t0);
RWTexture2D<float> dst : register(u0);

[numthreads(8, 8, 1)]
void Mip0(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= dstW || id.y >= dstH) return;
    uint x0 = id.x * srcW / dstW, x1 = min(srcW - 1, ((id.x + 1) * srcW + dstW - 1) / dstW - 1);
    uint y0 = id.y * srcH / dstH, y1 = min(srcH - 1, ((id.y + 1) * srcH + dstH - 1) / dstH - 1);
    float m = 0;
    for (uint y = y0; y <= y1; ++y) for (uint x = x0; x <= x1; ++x) m = max(m, src.Load(int3(x, y, 0)));
    dst[id.xy] = m;
}

[numthreads(8, 8, 1)]
void Down(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= dstW || id.y >= dstH) return;
    uint2 p = id.xy * 2, q = min(p + 1, uint2(srcW - 1, srcH - 1));
    dst[id.xy] = max(max(src.Load(int3(p.x, p.y, 0)), src.Load(int3(q.x, p.y, 0))), max(src.Load(int3(p.x, q.y, 0)), src.Load(int3(q.x, q.y, 0))));
}

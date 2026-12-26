// Once a frame, before the other passes: the game's depth and normal targets as one texture the denoisers can tap
// cheaply and that is still there next frame (the game overwrites its own): scene-space normal in xyz, distance from
// the camera in w (0: sky). u_0 at full resolution; u_1 at half resolution (the full-resolution pixel 2x, 2y), for the
// indirect-light passes. Dispatch over the rendered rectangle.
//
// Which normal. The G-buffer's is bump-mapped: it changes from texel to texel, and with the projection's jitter from
// frame to frame at the same pixel, so edge tests made with it (same surface as last frame? same plane as the
// neighbour?) fail all over a rough surface and the denoiser leaves its noise there. With RT_FLAG_GEO_NORMAL the
// texture holds the surface's own normal instead, rebuilt from the depth buffer: across each axis the neighbour nearer
// in distance is taken (the other may lie across an edge); where both neighbours are across an edge (a thin thing),
// and beyond g_geoNormalReach (the depth buffer's steps are too coarse there), the G-buffer's normal stays.
#include "rt_common.hlsli"

bool Side(int2 q, float3 pos, float dist, out float3 d, out float err)
{
    d = 0; err = 1e30; float3 p;
    if (q.x < 0 || q.y < 0 || q.x >= (int)g_size.x || q.y >= (int)g_size.y || !SurfaceAt(q, p)) return false;
    d = p - pos; err = abs(length(p - g_cameraPos) - dist); return true;
}
float3 GeoNormal(int2 px, float3 pos, float dist, float3 shading)
{
    if (dist > g_geoNormalReach) return shading;
    float3 l, r, u, d; float el, er, eu, ed;
    Side(px - int2(1, 0), pos, dist, l, el); Side(px + int2(1, 0), pos, dist, r, er);
    Side(px - int2(0, 1), pos, dist, u, eu); Side(px + int2(0, 1), pos, dist, d, ed);
    float3 dx = el < er ? -l : r, dy = eu < ed ? -u : d; float ex = min(el, er), ey = min(eu, ed);
    // a step in distance of more than a pixel's width at a steep angle would be a surface seen at under 6 degrees: an edge
    float pixel = dist * length(ViewDir(px + float2(1.5, 0.5)) - ViewDir(px + 0.5));
    if (ex > 10 * pixel || ey > 10 * pixel) return shading;
    float3 n = cross(dx, dy); float len = length(n); if (len < 1e-12) return shading;
    n /= len; if (dot(n, pos - g_cameraPos) > 0) n = -n;
    return n;
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float3 pos; float4 geo = 0;
    if (SurfaceAt(px, pos)) {
        float dist = length(pos - g_cameraPos); float3 n = DecodeNormal(t_normal.Load(int3(px, 0)));
        if (g_flags & RT_FLAG_GEO_NORMAL) n = GeoNormal(px, pos, dist, n);
        geo = float4(n, min(dist, 60000.0));
    }
    u_0[px] = geo;
    if (!((px.x | px.y) & 1)) u_1[px >> 1] = geo;
}

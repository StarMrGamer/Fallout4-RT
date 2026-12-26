// Test-only: rt_test.hlsl's `gbuffer` for a jittered projection, for the ReSTIR GI checks (restir_test.inl).
// The constants bound for this dispatch carry the JITTERED clipToWorld (pixel centre p + 0.5 looks where the unjittered
// projection has p + 0.5 - jitter); p_a, p_b: the jitter in pixels (floats). As in the game, the motion vectors do not
// contain the jitter: previous minus current position of the surface point, both unjittered.
// u_0 depth, u_1 normal, u_2 motion. Near and far planes as rt_test.cpp's kNear, kFar.
#include "../rt_common.hlsli"

[numthreads(8, 8, 1)]
void gbuffer_jitter(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    const float zn = 5, zf = 5000; float2 jitter = float2(asfloat(p_a), asfloat(p_b));
    float3 d = ViewDir(px + 0.5), forward = normalize(Unproject(float2(0, 0) + float2(2 * jitter.x, -2 * jitter.y) * g_invSize, 1) - g_cameraPos);   // (the unjittered view axis)
    RtHit h;
    if (!Closest(g_cameraPos, d, zn, 1e6, h)) { u_0[px] = 1; u_1[px] = 0.5; u_2[px] = 0; return; }
    float3 at = g_cameraPos + d * h.t;
    float z = dot(at - g_cameraPos, forward);
    float ndcZ = zf / (zf - zn) - zf * zn / (zf - zn) / z;
    u_0[px] = g_depthMin + ndcZ * (1 - g_depthMin);
    float3 nv = mul(h.normal, (float3x3)g_viewToWorld);
    u_1[px] = float4(nv.xy / sqrt(8 * (1 - nv.z)) + 0.5, 0, 0);
    if (h.inst == 5) at -= float3(g_ambX.w, g_ambY.w, g_ambZ.w);   // the bar, as rt_test.hlsl
    float4 c = mul(g_worldToPrevClip, float4(at, 1));
    u_2[px] = float4(float2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5) - (px + 0.5 - jitter) * g_invSize, 0, 0);
}

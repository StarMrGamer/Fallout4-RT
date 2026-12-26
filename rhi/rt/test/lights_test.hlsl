// Test-only shaders for lights_test.cpp (check R11): they stand in for the game. `gbuffer` and `gbuffer2` draw what the
// game's G-buffer pass hands rt_lights.hlsl (depth, normals, motion vectors; albedo and the material target), with a
// first-person object drawn through its own projection into depth 0..depthMin as the game does; `reference` is the brute
// force the passes are checked against: every light, each with its own shadow rays.
#include "../rt_lights.hlsl"

// The first-person stand-in: a ball in VIEW space (x right, y up, z forward), seen through a projection of its own.
static const float3 kFpCentre = float3(9.0, -6.5, 30.0);
static const float kFpRadius = 5.0, kFpTan = 0.5206, kFpNear = 1.0, kFpFar = 600.0;   // tan of half the vertical field of view (55 degrees)
bool FirstPerson(uint2 px, out float3 pv, out float3 nv)
{
    float2 ndc = NdcOf(px + 0.5);
    float3 d = normalize(float3(ndc.x * kFpTan * g_size.x * g_invSize.y, ndc.y * kFpTan, 1));
    float b = dot(d, kFpCentre), c = dot(kFpCentre, kFpCentre) - kFpRadius * kFpRadius, disc = b * b - c;
    pv = 0; nv = 0; if (disc <= 0 || !(g_flags & 0x10000u)) return false;
    pv = d * (b - sqrt(disc)); nv = normalize(pv - kFpCentre); return true;
}

// u_0 depth, u_1 normal, u_2 motion. p_a, p_b: near and far plane distances (floats); p_c: the moving instance
// (its shift since last frame in g_ambX.w, g_ambY.w, g_ambZ.w).
[numthreads(8, 8, 1)]
void gbuffer(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float zn = asfloat(p_a), zf = asfloat(p_b);
    float3 pv, nv;
    if (FirstPerson(px, pv, nv)) {
        u_0[px] = g_depthMin * (kFpFar / (kFpFar - kFpNear) - kFpFar * kFpNear / (kFpFar - kFpNear) / pv.z);
        u_1[px] = float4(nv.xy / sqrt(8 * (1 - nv.z)) + 0.5, 0, 0); u_2[px] = 0; return;
    }
    float3 d = ViewDir(px + 0.5), forward = normalize(Unproject(float2(0, 0), 1) - g_cameraPos);
    RtHit h; g_rtBody = 0;   // (the game does not draw the player's own body in first person: the camera is inside it)
    if (!Closest(g_cameraPos, d, zn, 1e6, h)) { u_0[px] = 1; u_1[px] = 0.5; u_2[px] = 0; return; }
    float3 at = g_cameraPos + d * h.t;
    float z = dot(at - g_cameraPos, forward);
    float ndcZ = zf / (zf - zn) - zf * zn / (zf - zn) / z;
    u_0[px] = g_depthMin + ndcZ * (1 - g_depthMin);
    // a bumped normal, as a normal map gives: the unshadowed light must keep such detail
    float3 n = normalize(h.normal + 0.12 * sin(at.yzx * 0.37) * (1 - abs(h.normal)));
    float3 nvw = mul(n, (float3x3)g_viewToWorld);   // scene to view: the transpose
    u_1[px] = float4(nvw.xy / sqrt(8 * (1 - nvw.z)) + 0.5, 0, 0);
    if (h.inst == p_c) at -= float3(g_ambX.w, g_ambY.w, g_ambZ.w);
    float4 c = mul(g_worldToPrevClip, float4(at, 1));
    // (previous place minus present place, both without the projection's shift: the point drawn at this pixel centre has its unshifted place at centre - jitter)
    u_2[px] = float4(float2(c.x / c.w * 0.5 + 0.5, 0.5 - c.y / c.w * 0.5) - (px + 0.5 - g_jitter) * g_invSize, 0, 0);
}
// u_0 albedo (linear; a: the hair's diffuse cap), u_1 the material target (x gloss, y specular strength; hair: a
// view-space direction and w = 1 / 255). An instance's gloss is its pad0; below zero it is hair.
[numthreads(8, 8, 1)]
void gbuffer2(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float3 pv, nv;
    if (FirstPerson(px, pv, nv)) { u_0[px] = float4(0.55, 0.5, 0.42, 1); u_1[px] = float4(0.7, 0.8, 0, 0); return; }
    RtHit h; g_rtBody = 0;
    if (!Closest(g_cameraPos, ViewDir(px + 0.5), asfloat(p_a), 1e6, h)) { u_0[px] = 0; u_1[px] = 0; return; }
    float gloss = g_instances[h.inst].thin;   // (the record's spare float, which is `thin` since light through thin things; no test object here is RT_INST_THIN, so nothing else reads it)
    if (gloss < 0) { u_0[px] = float4(h.albedo, 0.8); u_1[px] = float4(normalize(float3(0.3, 0.9, 0.3)), 1.0 / 255); return; }
    u_0[px] = float4(h.albedo, 1); u_1[px] = float4(gloss, 0.2 + 0.6 * gloss, 0, 0);
}

// Every light of the list with its own shadow ray(s): t_a albedo, t_b material; u_0 diffuse light / 3 (what the game's
// target 33 would get), u_1 specular light, u_2 the same two sums without shadows (rgb diffuse / 3; a: specular luma).
// p_a: rays a light (more than one: points on the light's source of radius g_lsLightSize); p_b: the sample offset.
[numthreads(8, 8, 1)]
void reference(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    u_0[px] = 0; u_1[px] = 0; u_2[px] = 0;
    Surface sf; bool firstPerson;
    if (!LampSurface(px, sf.pos, firstPerson)) return;
    sf.N = DecodeNormal(GNormal(px)); sf.V = normalize(g_cameraPos - sf.pos); sf.NV = dot(sf.N, sf.V);
    sf.material = GMaterial(px); sf.albedo = GAlbedo(px);
    sf.hair = abs(sf.material.w * 255.0 - 1.0) < 0.25;
    float3 D = 0, S = 0, Du = 0, Su = 0;
    for (uint i = 0; i < g_lightCount; ++i) {
        RtLight l = g_lights[i]; float3 d3, s3, L; float dist, NL;
        if (!Lamp(l, sf, d3, s3, L, dist, NL)) continue;
        Du += d3; Su += s3;
        float3 vis = 0;
        if ((g_lsFlags & RT_LS_NOSHADOW) || (l.flags & RT_LIGHT_NOSHADOW) || (firstPerson && !FpRays())) vis = 1;
        else for (uint k = 0; k < p_a; ++k) {
            if (BodySoft(firstPerson, LampSize(l))) {   // the player's body through a source of its own size: as trace has it
                float3 fromB = sf.pos + (NL < 0 ? -sf.N : sf.N) * Bias(length(sf.pos - g_cameraPos)), dirB = l.pos - fromB; float lenB = length(dirB); dirB /= max(lenB, 1e-3);
                g_rtBody = RT_MASK_PLAYER; float3 v = Visibility(fromB, dirB, 0, max(lenB - LampStop(l, lenB), 0)); g_rtBody = RT_BODY_ALL;
                vis += v * BodyLets(fromB, l.pos, L, dist, float2(Hash(px, p_b * 64 + k, 9 + i * 5), Hash(px, p_b * 64 + k, 10 + i * 7))) / p_a; continue;
            }
            float3 target = l.pos;
            if (LampSize(l) > 0 && p_a > 1) { float3 t, b; Basis(L, t, b); float a = Hash(px, p_b * 64 + k, 7 + i) * 6.2831853, rr = sqrt(Hash(px, p_b * 64 + k, 8 + i * 3)) * min(LampSize(l), 0.25 * dist);
                                                target += t * (rr * cos(a)) + b * (rr * sin(a)); }
            float3 from = sf.pos + (NL < 0 ? -sf.N : sf.N) * Bias(length(sf.pos - g_cameraPos));
            float3 dir = target - from; float len = length(dir); dir /= max(len, 1e-3);
            vis += Visibility(from, dir, 0, max(len - LampStop(l, len), 0)) / p_a;
        }
        D += d3 * vis; S += s3 * vis;
    }
    u_0[px] = float4(D / 3, 0); u_1[px] = float4(S, 0); u_2[px] = float4(Du / 3, Luma(Su));
}

// What the game's targets hold outside the rectangle it renders into: plausible enough to do harm if read (a surface's
// depth, bright albedo), different at every pixel. p_a 0: u_0 depth, u_1 normal, u_2 motion; 1: u_0 albedo, u_1 material.
[numthreads(8, 8, 1)]
void garbage(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; float h = Hash(px, 7, 1), h2 = Hash(px, 7, 2);
    if (p_a == 0) { u_0[px] = 0.5 + 0.4 * h; u_1[px] = float4(h, h2, 0, 0); u_2[px] = float4(h - 0.5, h2 - 0.5, 0, 0); }
    else { u_0[px] = float4(40, 60, 80, 1) * (0.5 + h); u_1[px] = float4(h, h2, 0, 0); }
}

// The fullscreen triangle the game's lamp pixel shader (rhi\lighting\df_light.hlsl, the parity build) is drawn with.
float4 fullscreen(uint v : SV_VertexID) : SV_Position { return float4(float(v & 1) * 4 - 1, float(v >> 1) * 4 - 1, 0, 1); }

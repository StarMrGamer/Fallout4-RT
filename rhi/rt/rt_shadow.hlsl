// Soft sun shadows (checks R4, R6, R8): from the surface the game drew at each pixel, g_shadowSpp rays (1 in the game)
// into the sun's disc. Output u_0, full resolution: rgb = the fraction of sunlight arriving, coloured where it came
// through glass or thin things (RT_FLAG_TRANSMIT: leaves, cloth; rt_common.hlsli, ThinPass); a = 1. Noisy at 1 ray a
// pixel by design: rt_denoise.hlsl (temporal, then atrous) follows.
// A pixel facing away from the sun gets 0 without a ray unless RT_FLAG_BACKSUN is set (see below).
// With RT_FLAG_OCCLUDER_DIST (an outside denoiser, rt_nrd.h): a = the penumbra's radius at the pixel from the nearest
// occluder (RtNrdPenumbraSun: 0 where the surface faces away and is not traced, 65504 where nothing is in the way).
#include "rt_common.hlsli"
#include "rt_nrd_pack.hlsli"

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy; if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float3 pos;
    const bool wantT = (g_flags & RT_FLAG_OCCLUDER_DIST) != 0;
    if (!SurfaceAt(px, pos)) { u_0[px] = float4(1, 1, 1, wantT ? kRtNoOccluder : 1); return; }
    float3 n = ShadingNormal(px);   // (the game lights with this one: what faces away from the sun is its to say)
    // A surface facing away from the sun. The game's sun shader still lights some of them: back = albedo x albedo.a x
    // sat(-N.L) and a wrap term from target 30 (docs\lighting_model.md 297-300), which is how leaves and other thin
    // two-sided things glow against the light. Without RT_FLAG_BACKSUN they get 0 and lose that. With it the ray starts
    // on the sunward side of the surface: a thin sheet is then lit unless something else stands in the way, and a solid
    // body still shadows itself (the start is inside it and the ray meets its far side from within). With
    // RT_FLAG_TRANSMIT this start is also what keeps a leaf from dimming its own back: the ray never crosses the sheet
    // the pixel lies on, only the others between it and the sun.
    bool away = dot(n, g_toSun) <= 0;
    if (away && !(g_flags & RT_FLAG_BACKSUN)) { u_0[px] = float4(0, 0, 0, wantT ? 0 : 1); return; }
    float dist = length(pos - g_cameraPos);
    // off the surface along its normal (pulling toward the eye instead gave rings next to lamps: BASELINE_CHECKS R4)
    float3 from = pos + (away ? -n : n) * Bias(dist);
    uint spp = max(g_shadowSpp, 1u); float3 sum = 0; float tNear = kRtNoOccluder;
    for (uint s = 0; s < spp; ++s) {
        uint k = g_frame * spp + s;
        float3 dir = SunSample(float2(Rand(px, k, 0), Rand(px, k, 1)));
        if (wantT) { float t; sum += VisibilityT(from, dir, 0, g_shadowRayLength, t); tNear = min(tNear, t); }
        else sum += Visibility(from, dir, 0, g_shadowRayLength);
    }
    if (!away && any(sum > 0) && ContactShadow(px, pos, n, g_toSun, dist) == 0) { sum = 0; tNear = min(tNear, 1.0); }   // RT_FLAG_CONTACT: what the start offset skipped (an occluder a unit away)
    u_0[px] = float4(sum / spp, wantT ? RtNrdPenumbraSun(tNear, g_sunTanRadius) : 1);
}

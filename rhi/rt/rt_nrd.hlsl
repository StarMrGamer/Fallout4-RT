// The passes around NVIDIA's NRD (rt_nrd.h; docs\port\rt_nrd.md): they turn what the game and the traces of this
// folder have into what NRD reads, and NRD's outputs back. Built only with the NRD SDK (rhi\build.ps1 -Nrd): the
// packing of normals and of SIGMA's and ReLAX's signals is NRD's own (NRD.hlsli), so it cannot drift from the library.
// Run through rtp::Passes::Custom (rt_common.hlsli bindings: t_a..t_d are t10..t13, u_0..u_2).
// Every pass: p_a low byte = the ratio between the game's pixels and this signal's (1 or 2), dispatched over the
// signal's size; the signal's pixel q stands for the game's pixel q * ratio (as rt_prep's half-resolution geometry).
#include "rt_common.hlsli"
#include "NRD.hlsli"

static const float kSkyViewZ = 1e7;   // beyond CommonSettings::denoisingRange: NRD leaves such pixels alone

// guides: the three textures every NRD denoiser reads.
//   t_geo (full resolution): scene-space normal, distance from the camera (0: sky); t_depth, t_motion: the game's.
//   t_a: roughness in r, full resolution (only with p_a bit 8; else every surface is rough = 1).
//   p_b (float): the length of the w row of the world-to-clip matrix (1 for a plain projection): clip w * that = view depth.
//   u_0 IN_VIEWZ (R32F): view depth, positive in front of the camera (the wrapper hands NRD a left-handed view).
//   u_1 IN_NORMAL_ROUGHNESS: scene-space normal and linear roughness in the encoding the library was built with.
//   u_2 IN_MV (RG16F): the game's motion vector as it is: previous UV minus current UV, no jitter (NRD's 2D
//       screen-space motion with motionVectorScale 1, 1, 0).
[numthreads(8, 8, 1)]
void guides(uint3 id : SV_DispatchThreadID)
{
    uint ratio = p_a & 255; uint2 q = id.xy, px = q * ratio;
    if (px.x >= (uint)g_size.x || px.y >= (uint)g_size.y) return;
    float raw = t_depth.Load(int3(px, 0)); float4 geo = t_geo.Load(int3(px, 0));
    if (raw >= 0.99999 || geo.w <= 0) { u_0[q] = kSkyViewZ; u_1[q] = 0; u_2[q] = 0; return; }
    float4 p = mul(g_clipToWorld, float4(NdcOf(px + 0.5), saturate((raw - g_depthMin) / (1 - g_depthMin)), 1));
    float viewZ = 1 / (p.w * asfloat(p_b));   // world = M clip, so M (ndc, d, 1) is the point over clip w
    float rough = (p_a & 256) ? t_a.Load(int3(px, 0)).r : 1;
    u_0[q] = viewZ;
    float3 n = (p_a & 512) ? DecodeNormal(t_normal.Load(int3(px, 0))) : geo.xyz;   // bit 9: the G-buffer's (bump-mapped) normal instead of t_geo's
    u_1[q] = NRD_FrontEnd_PackNormalAndRoughness(n, rough, 0);
    u_2[q] = float4(t_motion.Load(int3(px, 0)), 0, 0);
}

// sigma_in: a shadow trace's texel (rt_nrd_pack.hlsli: rgb = light through, a = penumbra) split into SIGMA's inputs.
//   t_a the trace; u_0 IN_PENUMBRA (R16F); u_1 IN_TRANSLUCENCY (RGBA8), only with p_a bit 8.
[numthreads(8, 8, 1)]
void sigma_in(uint3 id : SV_DispatchThreadID)
{
    uint ratio = p_a & 255; uint2 q = id.xy;
    if (q.x * ratio >= (uint)g_size.x || q.y * ratio >= (uint)g_size.y) return;
    float4 s = t_a.Load(int3(q, 0));
    u_0[q] = s.a;
    if (p_a & 256) u_1[q] = SIGMA_FrontEnd_PackTranslucency(s.a, s.rgb);   // (its first argument is only compared against "no occluder", which the penumbra keeps)
}

// sigma_out: OUT_SHADOW_TRANSLUCENCY to the share of light arriving, rgb (a = 1), as rt_shadow's own denoiser leaves it.
//   t_a SIGMA's output; t_b IN_VIEWZ (sky pixels, which NRD does not write, are lit); p_a bit 8: with translucency.
//   With translucency the answer is yzw alone. SIGMA filters its four channels alike (SIGMA_Blur: result += s * w),
//   and sigma_in gave it in yzw the light through of every ray (1 for a ray that met nothing, the glass's colour, 0),
//   so the filtered yzw is the mean light arriving. lerp(yzw, 1, x), as NRD's sample composes it, would count the
//   rays that met nothing twice (m + m - m^2 in a penumbra that is m lit): that composition is for a translucency
//   that is only defined where something was hit.
[numthreads(8, 8, 1)]
void sigma_out(uint3 id : SV_DispatchThreadID)
{
    uint ratio = p_a & 255; uint2 q = id.xy;
    if (q.x * ratio >= (uint)g_size.x || q.y * ratio >= (uint)g_size.y) return;
    if (t_b.Load(int3(q, 0)).r >= kSkyViewZ * 0.5) { u_0[q] = float4(1, 1, 1, 1); return; }
    float4 s = SIGMA_BackEnd_UnpackShadow(t_a.Load(int3(q, 0)));
    u_0[q] = float4((p_a & 256) ? s.yzw : s.xxx, 1);
}

// radiance_in: a radiance trace (rgb, a = hit distance: what RELAX_FrontEnd_PackRadianceAndHitDist writes) copied
// pixel for pixel into a texture of NRD's size, when the caller's has another (rt_nrd.cpp, Radiance). t_a in, u_0 out.
[numthreads(8, 8, 1)]
void radiance_in(uint3 id : SV_DispatchThreadID)
{
    uint ratio = p_a & 255; uint2 q = id.xy;
    if (q.x * ratio >= (uint)g_size.x || q.y * ratio >= (uint)g_size.y) return;
    u_0[q] = t_a.Load(int3(q, 0));
}

// radiance_out: ReLAX's OUT_DIFF_RADIANCE_HITDIST / OUT_SPEC_RADIANCE_HITDIST to rgb = radiance, a = frames of
// history NRD holds for the pixel (0 for sky, where the result is 0). t_a NRD's output; t_b IN_VIEWZ.
// (ReLAX's input needs no pass: radiance in rgb and the hit distance in a is what RELAX_FrontEnd_PackRadianceAndHitDist writes.)
[numthreads(8, 8, 1)]
void radiance_out(uint3 id : SV_DispatchThreadID)
{
    uint ratio = p_a & 255; uint2 q = id.xy;
    if (q.x * ratio >= (uint)g_size.x || q.y * ratio >= (uint)g_size.y) return;
    if (t_b.Load(int3(q, 0)).r >= kSkyViewZ * 0.5) { u_0[q] = 0; return; }
    u_0[q] = RELAX_BackEnd_UnpackRadiance(t_a.Load(int3(q, 0)));
}

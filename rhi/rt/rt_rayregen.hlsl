// What AMD's FSR Ray Regeneration reads beside the traced reflections (rt_rayregen.h), on the traced grid. Written
// against rt_reflect.hlsl's declarations and run through rtp::Reflections::Custom. t_geo: this frame's traced geometry.
// Lengths go out in p_b (a float) per scene unit, because the denoiser is made for metres.
#include "rt_reflect.hlsl"

// A row's length: clip w over it is the view depth in scene units.
float ViewDepth(float4x4 m, float3 p) { return mul(m, float4(p, 1)).w / length(m[3].xyz); }

// u_0 view depth (2e5: not traced, which the denoiser leaves alone, and behind everything: rt_rayregen_suite.hlsl kSkyDepth); u_1 motion: previous uv minus current uv, and the same
// for the view depth; u_2 normal (octahedral, 0..1), linear roughness, material type 0
[numthreads(8, 8, 1)]
void rayregen_geometry(uint3 id : SV_DispatchThreadID)
{
    GbufView v = View(); uint2 q = id.xy; if (any(q >= TracedSize(v))) return;
    float4 g = t_geo.Load(int3(q, 0)); if (g.a <= 0) { u_0[q] = 2e5; u_1[q] = 0; u_2[q] = float4(0.5, 0.5, 1, 0); return; }
    float3 n; float alpha; uint source; UnpackGeo(g, n, alpha, source);
    float2 c = GeoPixel(q, g); float3 pos = g_cameraPos + GbufViewDir(v, c) * g.a; float unit = asfloat(p_b), z = ViewDepth(r_worldToClip, pos);
    u_0[q] = z * unit; u_1[q] = float4(GbufMotion(uint2(c)), (ViewDepth(g_worldToPrevClip, pos) - z) * unit, 0);
    u_2[q] = float4(OctEnc(n) * 0.5 + 0.5, sqrt(alpha), 0);
}

// t_a: the raw trace. u_0 radiance and hit distance (a miss: as far as a half float goes); u_1 the square root of the share of it the surface shows
[numthreads(8, 8, 1)]
void rayregen_signal(uint3 id : SV_DispatchThreadID)
{
    GbufView v = View(); uint2 q = id.xy; if (any(q >= TracedSize(v))) return;
    float4 g = t_geo.Load(int3(q, 0)), raw = t_a.Load(int3(q, 0)); if (g.a <= 0) { u_0[q] = 0; u_1[q] = 0; return; }
    float3 n; float alpha; uint source; UnpackGeo(g, n, alpha, source);
    float2 c = GeoPixel(q, g); int3 px = int3(c, 0); float4 m = t_material.Load(px); float3 env = (r_flags & REFL_ENVMAP) ? t_envmap.Load(px).xyz : 0;
    float w = ReflWeight((r_flags & REFL_W_GGX) ? 1u : 0u, m.x, m.y, dot(n, -GbufViewDir(v, c)), ReflGameEnvWeight(m.x, m.y, env), r_envGain);
    u_0[q] = float4(Finite(raw.rgb), raw.a > 0 ? min(raw.a * asfloat(p_b), 65504.0) : 65504.0);
    u_1[q] = float4(sqrt(saturate(w)).xxx, 1);
}

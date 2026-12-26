// Shadow-map lookups of Fallout 4's deferred light shaders, as the game's own bytecode does them. Included by
// df_light.hlsl after its constant buffers; nothing here depends on the lighting model, so the GGX build and the
// parity build shade the same pixels (one exception: the 16 offsets of the scattered filter, see kShadowTaps).
//
//   DF_SHADOW         1 = spot light, one frustum map                              (technique bit 0x20)
//                     2 = hemisphere light, one paraboloid map                     (0x10)
//                     3 = omnidirectional light, two paraboloid maps               (0x8)
//                     4 = sun, cascades                                            (0x2)
//   DF_SHADOW_FILTER  0 = one point sample of t4, compared in the shader
//                     1 = one comparison sample of t5 (hardware 2 x 2)             (0x80000)
//                     2 = 3 x 3 comparison samples one texel apart                 (0x100000)
//                     3 = 16 scattered comparison samples                          (0x200000)
//                     4 = sun only: blocker search (5 x 5 of t4), then 5 x 5 comparison samples whose spacing
//                         grows with the distance to the blocker                   (0x400000)
//                     5 = sun only: the same search, then the 16 scattered samples (0x800000)
//   DF_CASCADES       sun: 1 = a single map, slice cb2[9].y (0x10000); 2 (default); 3 (0x8000000)
//   DF_CASCADE_BLEND  sun: smoothstep from one cascade to the next where their ranges overlap (0x1000000)
//
// Constants (cb2), local lights: rows 11-14 world-to-light matrix; 15 x depth bias, zw texel size; 19 x squared fade
// distance; 20 x cone exponent, y cone centre, z cone half width (also the atlas scale of the paraboloid maps).
// Sun: 9 y slice of the single map, w far limit of the shadows (NDC z); 10 cascade limits (NDC z); 11-13, 14-16,
// 17-19 per cascade: u row, v row, depth row; 20 zw texel size; 21-23 per cascade: xy map size, zw depth range;
// 24 x squared fade distance.
#ifndef DF_SHADOW_HLSL
#define DF_SHADOW_HLSL

#ifndef DF_SHADOW_FILTER
#define DF_SHADOW_FILTER 0
#endif
#ifndef DF_CASCADES
#define DF_CASCADES 2
#endif

#if DF_SHADOW_FILTER == 0 || DF_SHADOW_FILTER == 4 || DF_SHADOW_FILTER == 5
Texture2DArray<float4> tShadowDepth : register(t4);
SamplerState s4 : register(s4);
#endif
#if DF_SHADOW_FILTER != 0
Texture2DArray<float4> tShadowCompare : register(t5);
SamplerComparisonState s5 : register(s5);
#endif

#if DF_SHADOW_FILTER == 3 || DF_SHADOW_FILTER == 5
#if DF_MODEL == 0
// The parity build takes the game's own 16 offsets, which test/build.ps1 copies out of the original bytecode into
// .local (game data: not in the repository).
#include "game_shadow_taps.hlsl"
#define kShadowTaps kGameShadowTaps
#else
// Our own 16 offsets in the unit square (an additive-recurrence sequence): same count, same radius, another pattern
// than the game's.
static const float2 kShadowTaps[16] = {
    float2(0.2549, 0.0698), float2(0.0098, 0.6397), float2(0.7646, 0.2095), float2(0.5195, 0.7794),
    float2(0.2744, 0.3492), float2(0.0293, 0.9190), float2(0.7841, 0.4889), float2(0.5390, 0.0587),
    float2(0.2939, 0.6286), float2(0.0488, 0.1984), float2(0.8037, 0.7682), float2(0.5585, 0.3381),
    float2(0.3134, 0.9079), float2(0.0683, 0.4778), float2(0.8232, 0.0476), float2(0.5781, 0.6174) };
#endif
#endif

#if DF_SHADOW_FILTER == 3 || DF_SHADOW_FILTER == 5
float ShadowScattered(float2 uv, float slice, float ref, float radius)
{
    float sum = 0.0;
    for (uint k = 0; k < 16; ++k)
        sum += tShadowCompare.SampleCmpLevelZero(s5, float3(uv + 2.0 * ((kShadowTaps[k] - 0.5) * radius), slice), ref);
    return sum * 0.0625;
}
#endif

// ---- local lights ---------------------------------------------------------------------------------------------------
#if DF_SHADOW >= 1 && DF_SHADOW <= 3
float LocalShadowLookup(float2 uv, float slice, float ref)
{
#if DF_SHADOW_FILTER == 0
    return tShadowDepth.SampleLevel(s4, float3(uv, slice), 0).x >= ref ? 1.0 : 0.0;
#elif DF_SHADOW_FILTER == 1
    return tShadowCompare.SampleCmpLevelZero(s5, float3(uv, slice), ref);
#elif DF_SHADOW_FILTER == 2
    float sum = 0.0;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            sum += tShadowCompare.SampleCmpLevelZero(s5, float3(float2((float)i - 1.0, (float)j - 1.0) * c2[15].zw + uv, slice), ref);
    return sum * 0.111111;
#else
    return ShadowScattered(uv, slice, ref, c2[15].z * 3.0);
#endif
}

// Q = light-space position (rows 11-14 times the view-space position)
float LocalShadow(float3 P, float4 Q)
{
    float shadow;
#if DF_SHADOW == 1
    float3 q = Q.xyz / Q.w;
    float2 uv = q.xy * 0.5 + 0.5;
    shadow = LocalShadowLookup(uv, 0.0, q.z - c2[15].x);
    float2 fromCentre = (float2(uv.x, 1.0 - uv.y) - c2[20].y) / c2[20].z;
    shadow *= 1.0 - min(pow(sqrt(dot(fromCentre, fromCentre)), c2[20].x), 1.0);
#else
    float side = Q.z * 0.5 + 0.5;
    float3 q = Q.xyz / Q.w;
    float lengthSquared = dot(q, q);
    bool front = side >= 0.0;
#if DF_SHADOW == 3
    bool back = side < 0.0;
#else
    bool back = false;
#endif
    float3 h = normalize(q * rsqrt(lengthSquared) + float3(0.0, 0.0, back ? -1.0 : 1.0));
    float2 t = h.xy / h.z * 0.5 + 0.5;
    float flipped = front ? 1.0 - t.y : t.y;
    float u = t.x * c2[20].z;
    float v = front ? 1.0 - flipped * c2[20].z : flipped * c2[20].z;
    float slice = 0.0;
#if DF_SHADOW == 3
    if (back) { v = 1.0 - v; slice = 1.0; }
#endif
    float ref = saturate(sqrt(lengthSquared) / c2[1].w) - c2[15].x;
    shadow = LocalShadowLookup(float2(u, v), slice, ref);
#if DF_SHADOW == 2
    if (!front) shadow = 0.0;
#endif
#endif
    float fade = saturate(dot(P, P) / c2[19].x);
    fade *= fade;
    fade *= fade;
    return shadow * (1.0 - fade * fade);
}
#endif

// ---- sun ------------------------------------------------------------------------------------------------------------
#if DF_SHADOW == 4
#if DF_SHADOW_FILTER == 4 || DF_SHADOW_FILTER == 5
// Blocker search: the mean depth of the texels of a 5 x 5 neighbourhood that are nearer the light than the pixel,
// turned into the spacing of the filter samples. x = spacing factor, y = 0 if nothing is nearer (fully lit).
float2 SunBlockerSearch(float2 uv, float slice, float ref, float4 map)
{
    float2 texel = 1.0 / map.xy;
    float sum = 0.0, count = 0.0;
    for (int i = -2; i <= 2; ++i)
        for (int j = -2; j <= 2; ++j)
        {
            float d = tShadowDepth.SampleLevel(s4, float3(float2((float)i, (float)j) * texel + uv, slice), 0).x;
            if (d < ref) { sum += d; count += 1.0; }
        }
    if (count == 0.0) return float2(0.0, 0.0);
    float range = map.w - map.z;
    float pixelDepth = range * ref + map.z;
    float blockerDepth = range * (sum / count) + map.z;
    float penumbra = saturate((pixelDepth - blockerDepth) * 0.0078125);
    return float2(blockerDepth < map.z + 0.001 ? 1.9 : penumbra * 1.8 + 0.1, 1.0);
}
#endif

// one cascade: row = index of its constants (0, 1, 2), slice = its layer in the map array. The scattered filter moves
// the depth toward the light by `bias` over the cascade's depth range: 0.275 for the first cascade and for the
// single map, 1 for the further cascades.
float SunShadowLookup(float2 uv, float slice, uint row, float ref, float bias)
{
#if DF_SHADOW_FILTER == 0
    return tShadowDepth.SampleLevel(s4, float3(uv, slice), 0).x >= ref ? 1.0 : 0.0;
#elif DF_SHADOW_FILTER == 1
    return tShadowCompare.SampleCmpLevelZero(s5, float3(uv, slice), ref);
#elif DF_SHADOW_FILTER == 2
    float sum = 0.0;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            sum += tShadowCompare.SampleCmpLevelZero(s5, float3(float2((float)i - 1.0, (float)j - 1.0) * c2[20].zw + uv, slice), ref);
    return sum * 0.111111;
#elif DF_SHADOW_FILTER == 3
    float4 map = c2[21 + row];
    return ShadowScattered(uv, slice, ref - bias / (map.w - map.z), c2[20].z * 3.0);
#elif DF_SHADOW_FILTER == 4
    float4 map = c2[21 + row];
    float2 texel = 1.0 / map.xy;
    float centre = tShadowDepth.SampleLevel(s4, float3(uv, slice), 0).x;
    float2 search = SunBlockerSearch(uv, slice, ref, map);
    if (search.y == 0.0) return 1.0;
    float sum = centre >= ref ? 1.0 : 0.0;       // as the game: 26 terms over 25
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 5; ++j)
            sum += tShadowCompare.SampleCmpLevelZero(s5, float3(search.x * float2((float)i - 2.0, (float)j - 2.0) * texel * 0.5 + uv, slice), ref);
    return sum * 0.04;
#else
    float4 map = c2[21 + row];
    float2 search = SunBlockerSearch(uv, slice, ref, map);
    if (search.y == 0.0) return 1.0;
    return ShadowScattered(uv, slice, ref, search.x / map.x);
#endif
}

float SunSmooth(float z, float from, float to)
{
    float t = saturate((z - from) * (1.0 / (to - from)));
    return min(t * t * (3.0 - 2.0 * t), 1.0);
}

// z = the pixel's NDC depth
float SunShadow(float3 P, float z)
{
    float4 p1 = float4(P, 1.0);
    float shadow = 1.0;
#if DF_CASCADES == 1
    shadow = SunShadowLookup(float2(dot(c2[11], p1), dot(c2[12], p1)), c2[9].y, (uint)c2[9].y, dot(c2[13], p1), 0.275);
#else
#if !defined(DF_CASCADE_BLEND)
    if (z >= c2[9].w) return 1.0;
#endif
    float4 limits = c2[10];
    float s0 = 1.0, s1 = 1.0;
    if (z < limits.y) s0 = SunShadowLookup(float2(dot(c2[11], p1), dot(c2[12], p1)), 0.0, 0, dot(c2[13], p1), 0.275);
#if DF_CASCADES == 2
    if (limits.x < z) s1 = SunShadowLookup(float2(dot(c2[14], p1), dot(c2[15], p1)), 1.0, 1, dot(c2[16], p1), 1.0);
#if defined(DF_CASCADE_BLEND)
    shadow = limits.y < z ? s1 : lerp(s0, s1, SunSmooth(z, limits.x, limits.y));
#else
    shadow = limits.y < z ? s1 : 1.0;
#endif
    if (z < limits.x) shadow = s0;
#else
    float s2 = 1.0;
    if (z < limits.w && limits.x < z) s1 = SunShadowLookup(float2(dot(c2[14], p1), dot(c2[15], p1)), 1.0, 1, dot(c2[16], p1), 1.0);
    if (limits.z < z) s2 = SunShadowLookup(float2(dot(c2[17], p1), dot(c2[18], p1)), 2.0, 2, dot(c2[19], p1), 1.0);
    shadow = s2;
#if defined(DF_CASCADE_BLEND)
    if (z < limits.w && limits.z < z) shadow = lerp(s1, s2, SunSmooth(z, limits.z, limits.w));
    if (z < limits.y) shadow = lerp(s0, s1, SunSmooth(z, limits.x, limits.y));
    if (z < limits.z && limits.y < z) shadow = s1;
#else
    if (z < limits.z && limits.y < z) shadow = s1;
#endif
    if (z < limits.x) shadow = s0;
#endif
#endif
    float fade = saturate(dot(P, P) / c2[24].x);
    fade *= fade;
    fade *= fade;
    return 1.0 + (1.0 - fade * fade) * (shadow - 1.0);
}
#endif

#endif

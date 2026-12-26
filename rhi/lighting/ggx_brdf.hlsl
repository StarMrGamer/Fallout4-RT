// GGX lighting replacement for Fallout 4's deferred lights: material mapping and the BRDF.
// No bindings in this file: it is included by the light shaders (df_light.hlsl, df_tiled.hlsl) and by the offline
// test shader (test/brdf_test.hlsl), so the test integrates exactly the functions the light shaders call.
// Design and justification: docs/port/lighting_ggx.md.
#ifndef GGX_BRDF_HLSL
#define GGX_BRDF_HLSL

#include "ggx_lut.hlsl"

#define GGX_PI 3.14159265

// Smallest GGX alpha. The game's largest exponent, 2048 at gloss 1, maps to alpha 0.0312, so 0.03 is a floor that
// gloss alone never reaches; rain can lower the exponent, never raise it. It guards the division in GgxD.
#ifndef GGX_MIN_ALPHA
#define GGX_MIN_ALPHA 0.03
#endif
// Reflectance at normal incidence for specular strength 1. The game's Schlick term uses F0 = 0.2 for every material
// and multiplies the whole lobe by the strength, so strength * 0.2 is the game's own normal-incidence reflectance.
#ifndef GGX_F0_SCALE
#define GGX_F0_SCALE 0.2
#endif
// Ceiling of a light's specular factor (pi * f_s * n.l, what multiplies the light colour). Not part of the BRDF: a limit
// on what one light may write to the light target. The game's own ceiling is 15 pi = 47 times strength; without one, a
// glossy surface lit at a grazing angle returns several hundred times the light colour (correct for a point source, but
// the game's bloom and eye adaptation were never fed such values). 64 leaves the peak at normal incidence (51 at gloss
// 1, strength 1) uncut. Define as 1e30 to switch it off.
#ifndef GGX_SPECULAR_MAX
#define GGX_SPECULAR_MAX 64.0
#endif
// Diffuse model: 0 Lambert with specular coupling (default; the only one the white-furnace test covers),
// 1 Burley (Disney) with the same coupling, 2 the game's Oren-Nayar (roughness 1 - gloss) with the same coupling:
// not energy conserving, kept as the fallback if rough surfaces must keep the game's brightness.
#ifndef GGX_DIFFUSE_MODEL
#define GGX_DIFFUSE_MODEL 0
#endif
// 1: add the light that leaves the surface after more than one bounce between microfacets (Kulla and Conty 2017),
// which the single-bounce lobe drops: up to half of the reflectance of a rough metal-like surface. With it a surface
// with F0 = F90 = 1 reflects everything at every gloss; the diffuse coupling takes the larger specular albedo into
// account, so specular + diffuse stays 1. Off by default (rough surfaces become a little brighter and less diffuse).
#ifndef GGX_MULTISCATTER
#define GGX_MULTISCATTER 0
#endif

// ---- material mapping ------------------------------------------------------------------------------------------

// The game's Blinn-Phong exponent for gloss g (RT 30 x): 2^(10 g + 1), 2 to 2048. (In shader bytecode "exp" is 2^x.)
float GameSpecularExponent(float gloss) { return exp2(gloss * 10.0 + 1.0); }

// Blinn-Phong exponent -> GGX alpha. alpha^2 = 2 / (p + 2) gives the GGX lobe the same peak as the game's normalised
// Blinn-Phong lobe: 1 / (pi alpha^2) = (p + 2) / (2 pi).
float GgxAlphaFromExponent(float exponent) { return max(sqrt(2.0 / (exponent + 2.0)), GGX_MIN_ALPHA); }

float GgxF0(float specularStrength) { return GGX_F0_SCALE * specularStrength; }
// Grazing reflectance: 1, fading to 0 with F0 below 0.02 so that strength 0 still means "no specular at all".
float GgxF90(float f0) { return saturate(50.0 * f0); }

// ---- lobe ------------------------------------------------------------------------------------------------------

// GGX / Trowbridge-Reitz distribution. Written with |n x h|^2 so that 1 - (n.h)^2 keeps its precision near the peak.
float GgxD(float3 N, float3 H, float NH, float alpha)
{
    float3 c = cross(N, H);
    float a = NH * alpha;
    float k = alpha / (dot(c, c) + a * a);
    return k * k * (1.0 / GGX_PI);
}

// Smith height-correlated visibility: G2 / (4 n.l n.v).
float GgxV(float nl, float nv, float alpha)
{
    float a2 = alpha * alpha;
    float gv = nl * sqrt(nv * nv * (1.0 - a2) + a2);
    float gl = nv * sqrt(nl * nl * (1.0 - a2) + a2);
    return 0.5 / max(gv + gl, 1e-7);
}

float GgxFresnel(float f0, float f90, float vh)
{
    float f = 1.0 - vh;
    float f2 = f * f;
    return f0 + (f90 - f0) * (f2 * f2 * f);
}

// Albedo of the lobe at cosine mu (table of ggx_lut.hlsl, bilinear): x = part scaled by F0, y = part scaled by F90.
float2 GgxEnvAB(float mu, float alpha)
{
    float x = sqrt(saturate(mu)) * 15.0, y = sqrt(saturate(alpha)) * 15.0;
    float x0 = min(floor(x), 14.0), y0 = min(floor(y), 14.0);
    float fx = x - x0, fy = y - y0;
    uint i = (uint)y0 * 16 + (uint)x0;
    float2 a = lerp(kGgxEnv[i], kGgxEnv[i + 1], fx);
    float2 b = lerp(kGgxEnv[i + 16], kGgxEnv[i + 17], fx);
    return lerp(a, b, fy);
}
float GgxEnv(float mu, float alpha, float f0, float f90)
{
    float2 ab = GgxEnvAB(mu, alpha);
    return saturate(f0 * ab.x + f90 * ab.y);
}
float GgxEnvAverage(float alpha, float f0, float f90)
{
    float y = sqrt(saturate(alpha)) * 15.0;
    float y0 = min(floor(y), 14.0);
    float2 ab = lerp(kGgxEnvAvg[(uint)y0], kGgxEnvAvg[(uint)y0 + 1], y - y0);
    return saturate(f0 * ab.x + f90 * ab.y);
}

float VanillaDiffuse(float3 N, float3 V, float3 L, float NL, float NV, float rough);

struct GgxMaterial
{
    float alpha;
    float f0;
    float f90;
};

GgxMaterial GgxMaterialFromGame(float exponent, float specularStrength)
{
    GgxMaterial m;
    m.alpha = GgxAlphaFromExponent(exponent);
    m.f0 = GgxF0(specularStrength);
    m.f90 = GgxF90(m.f0);
    return m;
}

// Multiple scattering. Ess = albedo of the single-bounce lobe with Fresnel 1 (table x + y); the lobe
// (1 - Ess(l)) (1 - Ess(v)) / (pi (1 - EssAvg)) carries exactly the missing energy, and the factor
// Favg^2 EssAvg / (1 - Favg (1 - EssAvg)) accounts for the Fresnel loss at each further bounce.
float GgxMultiscatterFactor(GgxMaterial m)
{
#if GGX_MULTISCATTER
    float essAvg = saturate(GgxEnvAverage(m.alpha, 1.0, 1.0));
    float favg = m.f0 + (m.f90 - m.f0) * (1.0 / 21.0);        // cosine-weighted mean of the Schlick curve
    return favg * favg * essAvg / max(1.0 - favg * (1.0 - essAvg), 1e-4);
#else
    return 0.0;
#endif
}
// The smooth lobe of the light scattered more than once (per steradian, no cosine); 0 without GGX_MULTISCATTER.
float GgxMultiscatterBrdf(GgxMaterial m, float3 N, float3 V, float3 L)
{
#if GGX_MULTISCATTER
    float nl = saturate(dot(N, L));
    float nv = abs(dot(N, V)) + 1e-5;
    float essAvg = saturate(GgxEnvAverage(m.alpha, 1.0, 1.0));
    return GgxMultiscatterFactor(m) * (1.0 - GgxEnv(nl, m.alpha, 1.0, 1.0)) * (1.0 - GgxEnv(nv, m.alpha, 1.0, 1.0)) / (GGX_PI * max(1.0 - essAvg, 1e-3));
#else
    return 0.0;
#endif
}
// Share of the light arriving at cosine mu that the specular part (all bounces) reflects, and its cosine-weighted mean.
float GgxAlbedo(GgxMaterial m, float mu)
{
    float e = GgxEnv(mu, m.alpha, m.f0, m.f90);
#if GGX_MULTISCATTER
    e = saturate(e + GgxMultiscatterFactor(m) * (1.0 - GgxEnv(mu, m.alpha, 1.0, 1.0)));
#endif
    return e;
}
float GgxAlbedoAverage(GgxMaterial m)
{
    float e = GgxEnvAverage(m.alpha, m.f0, m.f90);
#if GGX_MULTISCATTER
    e = saturate(e + GgxMultiscatterFactor(m) * (1.0 - GgxEnvAverage(m.alpha, 1.0, 1.0)));
#endif
    return e;
}

// Specular BRDF value f_s of the single-bounce lobe (per steradian, no cosine).
float GgxSpecularBrdf(GgxMaterial m, float3 N, float3 V, float3 L)
{
    float nl = saturate(dot(N, L));
    float nv = abs(dot(N, V)) + 1e-5;
    float3 H = normalize(V + L);
    float NH = saturate(dot(N, H));
    float VH = saturate(dot(V, H));
    return GgxD(N, H, NH, m.alpha) * GgxV(nl, nv, m.alpha) * GgxFresnel(m.f0, m.f90, VH);
}

// Diffuse BRDF value f_d for albedo 1 (per steradian, no cosine). `coupled`: the light also casts the specular lobe,
// so the diffuse lobe gets only the energy the specular lobe leaves: (1 - E(l)) (1 - E(v)) / (1 - Eavg), which is
// symmetric in l and v and integrates to 1 - E(v).
float GgxDiffuseBrdf(GgxMaterial m, float3 N, float3 V, float3 L, bool coupled)
{
    float nl = saturate(dot(N, L));
    float nv = abs(dot(N, V)) + 1e-5;
    float fd = 1.0 / GGX_PI;
#if GGX_DIFFUSE_MODEL == 2
    {
        float NL = dot(N, L), NV = dot(N, V);
        float rough = saturate(1.0 - (log2(2.0 / (m.alpha * m.alpha) - 2.0) - 1.0) * 0.1);     // back from alpha to 1 - gloss
        fd = VanillaDiffuse(N, V, L, NL, NV, rough) / (GGX_PI * max(nl, 1e-6));
    }
#elif GGX_DIFFUSE_MODEL == 1
    {
        float3 H = normalize(V + L);
        float lh = saturate(dot(L, H));
        float fd90 = 0.5 + 2.0 * lh * lh * sqrt(m.alpha);
        float a = 1.0 - nl, b = 1.0 - nv;
        fd *= (1.0 + (fd90 - 1.0) * a * a * a * a * a) * (1.0 + (fd90 - 1.0) * b * b * b * b * b);
    }
#endif
    if (coupled)
    {
        float el = GgxAlbedo(m, nl), ev = GgxAlbedo(m, nv);
        fd *= (1.0 - el) * (1.0 - ev) / max(1.0 - GgxAlbedoAverage(m), 1e-3);
    }
    return fd;
}

// What a light pass adds for a light of colour C (the game's convention: a surface of albedo a facing the light
// shows a * C, so C stands for pi * radiance): diffuse factor (to be multiplied by C and, in the composite, by the
// albedo) and specular factor (to be multiplied by C). Both include the cosine.
void GgxLight(GgxMaterial m, float3 N, float3 V, float3 L, bool specular, out float diffuse, out float spec)
{
    float nl = saturate(dot(N, L));
    diffuse = GGX_PI * GgxDiffuseBrdf(m, N, V, L, specular) * nl;
    spec = specular ? min(GGX_PI * (GgxSpecularBrdf(m, N, V, L) + GgxMultiscatterBrdf(m, N, V, L)) * nl, GGX_SPECULAR_MAX) : 0.0;
}

// Ambient light from the game's ambient cube `amb(direction)`: the factors for amb(N) (diffuse) and for
// amb(GgxAmbientDirection) (specular).
float3 GgxAmbientDirection(GgxMaterial m, float3 N, float3 V)
{
    float3 R = 2.0 * dot(N, V) * N - V;
    return normalize(lerp(R, N, m.alpha));          // a rough lobe looks toward the normal
}
void GgxAmbient(GgxMaterial m, float3 N, float3 V, out float diffuse, out float spec)
{
    float e = GgxAlbedo(m, saturate(dot(N, V)));
    diffuse = 1.0 - e;
    spec = e;
}

// Specular occlusion from an ambient-occlusion value (Lagarde, "Moving Frostbite to PBR").
float GgxSpecularOcclusion(float nv, float ao, float alpha)
{
    return saturate(pow(abs(saturate(nv) + ao), exp2(-16.0 * alpha - 1.0)) - 1.0 + ao);
}

// ---- the game's own model (for the parity build and for hair, which keeps it) ---------------------------------------

// Oren-Nayar factor as the game computes it, times max(n.l, 0). rough = 1 - gloss.
float VanillaDiffuse(float3 N, float3 V, float3 L, float NL, float NV, float rough)
{
    float s = rough * rough;
    float A = 1.0 - 0.5 * s / (s + 0.57);
    float B = 0.45 * s / (s + 0.09);
    float cosp = max(0.0, dot(V - N * NV, L - N * NL));
    float sinTan = sqrt(saturate((1.0 - NV * NV) * (1.0 - NL * NL))) / max(NL, NV);
    return (cosp * B * sinTan + A) * max(NL, 0.0);
}

// The game's "rim" term.
float VanillaRim(float3 V, float3 L, float nl, float NV, float rough)
{
    return pow(1.0 - saturate(NV), 0.01) * saturate(dot(V, -L)) * nl * rough;
}

// The game's specular factor before strength, pi, n.l and colour: min(Dist * (G / n.v) * F / 4, 15).
float VanillaSpecular(float3 N, float3 V, float3 L, float nl, float NV, float exponent, float coefficientExponent)
{
    float3 H = normalize(V + L);
    float nv = saturate(NV);
    float VH = max(saturate(dot(V, H)), 0.0);
    float NH = saturate(dot(H, N));
    float dist = (coefficientExponent + 2.0) * 0.159155 * pow(NH, exponent);
    float m = min(nv, nl);
    float twoNH = NH + NH;
    float k = (nv == m) ? 1.0 : nl / nv;
    float g = (VH >= twoNH * m) ? twoNH * k / VH : 1.0 / nv;
    float f = 1.0 - VH;
    float f4 = (f * f) * (f * f);
    float fresnel = min((1.0 - f * f4) * 0.2 + f * f4, 1.0);
    return min(dist * (g * fresnel) * 0.25, 15.0);
}

// The game's hair model (material id 1): T = RT 30 xyz, hairScale = cb12[28], hairShift = cb12[29].
float VanillaHairTerm(float TL, float sinL, float TV, float sinV, float angle, float exponent)
{
    float s, c;
    sincos(angle, s, c);
    float shifted = -(TL * c) - sinL * s;
    return pow(max(shifted * TV + sinV * sqrt(1.0 - shifted * shifted), 0.0), exponent);
}
void VanillaHair(float3 T, float3 V, float3 L, float NL, float albedoAlpha, float4 hairScale, float4 hairShift,
                 out float diffuse, out float spec)
{
    float TL = dot(T, L), TV = dot(T, V);
    float sinL = sqrt(1.0 - min(TL * TL, 1.0)), sinV = sqrt(1.0 - min(TV * TV, 1.0));
    diffuse = min(albedoAlpha, saturate(hairScale.z * VanillaHairTerm(TL, sinL, TV, sinV, hairShift.y, hairScale.w) + max(NL, 0.0)));
    spec = hairScale.x * VanillaHairTerm(TL, sinL, TV, sinV, hairShift.x, hairScale.y);
}

#endif

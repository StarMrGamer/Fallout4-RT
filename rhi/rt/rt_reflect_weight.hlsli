// How much of a traced reflection a surface shows: plain functions of the G-buffer's material values, no resources, so
// that the trace and the resolve (rt_reflect.hlsl) and the offline test's composite all use the same numbers.
// Material values are the game's (docs\port\lighting_ggx.md 2.2): gloss = target 30 x, strength = target 30 y.
#ifndef RT_REFLECT_WEIGHT_HLSLI
#define RT_REFLECT_WEIGHT_HLSLI

// GGX alpha (roughness squared) of a gloss value: the game's Blinn-Phong exponent 2^(10 g + 1) through the standard
// equivalence, as the GGX replacement shaders map it (lighting_ggx.md section 3). g = 0.3 -> 0.33, 0.5 -> 0.17, 1 -> 0.031.
float ReflAlpha(float gloss) { float p = exp2(10 * gloss + 1); return max(sqrt(2 / (p + 2)), 0.03); }

// The share of a lobe's incoming light a surface reflects toward the viewer, split as F0 * x + F90 * y (Karis'
// analytic fit of the split-sum table; the GGX shaders use a 16 x 16 table of the same quantity, GgxAlbedo).
float2 ReflEnvAB(float alpha, float nv)
{
    const float4 c0 = float4(-1, -0.0275, -0.572, 0.022), c1 = float4(1, 0.0425, 1.04, -0.04);
    float4 r = sqrt(alpha) * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y;
    return float2(-1.04, 1.04) * a004 + r.zw;
}
// The game's own weight of its cube-map term (DFComposite: cube * w * envScale * diffuse light, lighting_ggx.md
// section 9): env = target 29 (y: cube index / 255, 0 = no cube map; z: sqrt(0.02 * the material's envmap scale)).
float ReflGameEnvWeight(float gloss, float strength, float3 env)
{
    if (env.y <= 0.5 / 255) return 0;
    return 3 * strength * min(1, sqrt(saturate(gloss - 0.3))) * 50 * env.z * env.z;
}
// The factor the traced radiance is multiplied by before it is added to the specular light.
//   model 0: the game's lighting. Fresnel as its light shaders have it: base 0.2 x strength, strength at grazing.
//   model 1: the GGX replacement (F4RHI_GGX): F0 = 0.2 x strength, F90 = saturate(50 F0).
//   envWeight: ReflGameEnvWeight at the pixel; envGain: how much of it counts (the game leans on its cube-map term for
//   the look of metal: with gain 1 a cube-mapped material reflects at least what the game's weight says, up to a
//   full mirror; with gain 0 every surface reflects by Fresnel alone).
float ReflWeight(uint model, float gloss, float strength, float nv, float envWeight, float envGain)
{
    float f0 = 0.2 * strength, f90 = model == 1 ? saturate(50 * f0) : strength;
    float2 ab = ReflEnvAB(ReflAlpha(gloss), saturate(nv));
    return max(saturate(f0 * ab.x + f90 * ab.y), saturate(envWeight * envGain));
}
// Which surfaces are traced at all: glossy enough, some specular strength, not hair (material id 1, whose target 30
// holds a direction instead). Returns 0 (not traced) .. 1; in between over `fade` of gloss above the threshold, so
// that the traced reflection does not start at a hard line across a surface whose gloss map varies.
float ReflCoverage(float4 material, float glossMin, float glossFade, float strengthMin)
{
    if (abs(material.w * 255 - 1) < 0.25) return 0;
    if (material.x < glossMin || material.y < strengthMin) return 0;
    return saturate((material.x - glossMin) / max(glossFade, 1e-4) + 1.0 / 16);
}
#endif

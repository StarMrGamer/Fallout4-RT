// Offline checks of the BRDF in ../ggx_brdf.hlsl, run by ggx_test.exe. The functions tested are the ones the light
// shaders call.
//
// mode 0, white furnace: pixel column -> view cosine, pixel row -> gloss. Integrates BRDF * cosine over the hemisphere
//         of light directions by midpoint quadrature. Output: x specular albedo, y diffuse albedo (surface
//         albedo 1), z the same two for the game's own model (specular + diffuse and rim), w the albedo of the
//         multiple-scattering lobe (0 unless built with GGX_MULTISCATTER).
// mode 1, reciprocity: pixel -> a pair of directions and a gloss. Output: x f(l, v), y f(v, l) for the GGX model
//         (specular + diffuse, no cosine), z and w the same for the game's model.
#include "../ggx_brdf.hlsl"

cbuffer Test : register(b0)
{
    float4 size;        // x columns, y rows
    float4 params;      // x mode, y specular strength, z theta steps, w phi steps
};

float Hash(uint n)
{
    n = (n << 13u) ^ n;
    n = n * (n * n * 15731u + 789221u) + 1376312589u;
    return (float)(n & 0x00ffffffu) / 16777216.0;
}

float3 Direction(float cosTheta, float phi)
{
    float s = sqrt(saturate(1.0 - cosTheta * cosTheta));
    return float3(s * cos(phi), s * sin(phi), cosTheta);
}

// The game's model as a BRDF (per steradian, no cosine), albedo 1: light factor / (pi n.l).
float GameBrdf(float3 N, float3 V, float3 L, float gloss, float strength, out float spec)
{
    float NL = dot(N, L), NV = dot(N, V);
    float nl = saturate(NL);
    float p = GameSpecularExponent(gloss);
    float d = VanillaDiffuse(N, V, L, NL, NV, 1.0 - gloss) + VanillaRim(V, L, nl, NV, 1.0 - gloss);
    float s = VanillaSpecular(N, V, L, nl, NV, p, p) * strength * 3.141593 * nl;
    spec = s / (GGX_PI * max(nl, 1e-6));
    return d / (GGX_PI * max(nl, 1e-6));
}

float4 main(float4 pos : SV_Position) : SV_Target
{
    const float3 N = float3(0.0, 0.0, 1.0);
    uint column = (uint)pos.x, row = (uint)pos.y;
    float strength = params.y;
    if (params.x < 0.5)
    {
        float mu = ((float)column + 0.5) / size.x;
        float gloss = (float)row / (size.y - 1.0);
        float3 V = Direction(mu, 0.0);
        GgxMaterial m = GgxMaterialFromGame(GameSpecularExponent(gloss), strength);
        uint nTheta = (uint)params.z, nPhi = (uint)params.w;
        float specSum = 0.0, diffSum = 0.0, gameSpec = 0.0, gameDiff = 0.0, multiSum = 0.0;
        // diffuse lobes (smooth): midpoint rule over the light direction, half the circle and its mirror image
        float dTheta = 0.5 * GGX_PI / (float)nTheta, dPhi = GGX_PI / (float)nPhi;
        [loop] for (uint i = 0; i < nTheta; ++i)
        {
            float theta = ((float)i + 0.5) * dTheta;
            float st, ct;
            sincos(theta, st, ct);
            float rowDiff = 0.0, rowGameDiff = 0.0, rowMulti = 0.0;
            [loop] for (uint j = 0; j < nPhi; ++j)
            {
                float phi = ((float)j + 0.5) * dPhi;
                float3 L = float3(st * cos(phi), st * sin(phi), ct);
                rowDiff += GgxDiffuseBrdf(m, N, V, L, true);
                rowMulti += GgxMultiscatterBrdf(m, N, V, L);
                float gs;
                rowGameDiff += GameBrdf(N, V, L, gloss, strength, gs);
            }
            float w = ct * st * dTheta * dPhi * 2.0;
            diffSum += rowDiff * w;
            multiSum += rowMulti * w;
            gameDiff += rowGameDiff * w;
        }
        // specular lobes (as narrow as 2 degrees, cut by the horizon at grazing views): midpoint rule over the half
        // vector, spaced by the GGX distribution; each sample stands for the solid angle 4 v.h / (D n.h) of light
        // directions. (A grid over the light direction converges too slowly there: at view cosine 0.02 and alpha 0.03,
        // 512 x 512 gives 0.47, 2000 x 1000 gives 0.60, this rule and a Monte Carlo estimate give 0.67.)
        float a2 = m.alpha * m.alpha;
        [loop] for (uint k = 0; k < nTheta; ++k)
        {
            float u = ((float)k + 0.5) / (float)nTheta;
            float cosH = sqrt((1.0 - u) / (1.0 + (a2 - 1.0) * u));
            float rowSpec = 0.0, rowGameSpec = 0.0;
            [loop] for (uint j = 0; j < nPhi; ++j)
            {
                float3 H = Direction(cosH, ((float)j + 0.5) * (2.0 * GGX_PI / (float)nPhi));
                float vh = dot(V, H);
                float3 L = 2.0 * vh * H - V;
                if (vh <= 0.0 || L.z <= 0.0) continue;
                float solidAngle = 4.0 * vh / (GgxD(N, H, cosH, m.alpha) * cosH);
                rowSpec += GgxSpecularBrdf(m, N, V, L) * L.z * solidAngle;
                float gs;
                GameBrdf(N, V, L, gloss, strength, gs);
                rowGameSpec += gs * L.z * solidAngle;
            }
            specSum += rowSpec;
            gameSpec += rowGameSpec;
        }
        specSum /= (float)(nTheta * nPhi);
        gameSpec /= (float)(nTheta * nPhi);
        return float4(specSum, diffSum, gameSpec + gameDiff, multiSum);
    }
    uint seed = row * 4096u + column;
    float3 A = Direction(0.02 + 0.98 * Hash(seed * 7u + 1u), 6.2831853 * Hash(seed * 7u + 2u));
    float3 B = Direction(0.02 + 0.98 * Hash(seed * 7u + 3u), 6.2831853 * Hash(seed * 7u + 4u));
    float gloss = Hash(seed * 7u + 5u);
    GgxMaterial m = GgxMaterialFromGame(GameSpecularExponent(gloss), strength);
    float ab = GgxSpecularBrdf(m, N, A, B) + GgxMultiscatterBrdf(m, N, A, B) + GgxDiffuseBrdf(m, N, A, B, true);
    float ba = GgxSpecularBrdf(m, N, B, A) + GgxMultiscatterBrdf(m, N, B, A) + GgxDiffuseBrdf(m, N, B, A, true);
    float s1, s2;
    float gab = GameBrdf(N, A, B, gloss, strength, s1);
    float gba = GameBrdf(N, B, A, gloss, strength, s2);
    return float4(ab, ba, gab + s1, gba + s2);
}

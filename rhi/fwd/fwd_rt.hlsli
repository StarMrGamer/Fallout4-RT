// Sun visibility by an inline ray query, for the game's forward-lit pixel shaders rebuilt as DXIL (checks R8, L6).
// Design and the list of shaders: docs\port\rt_forward.md. Included by the sources devtools\shaders\fwd.py writes
// (never by hand: those sources are recovered from the game and stay under .local\).
//
// Everything here lives in register space 1: the game's shaders own space 0. The native layer has three root
// parameters for it (rhi\native\n11_context.h, kRootExtra) and N11_SetExtra fills them:
//   t0  the top-level acceleration structure of f4rhi.cpp's scene (the one rhi\rt traces)
//   t1  one F4FwdInstance per instance of it, in instance order (the records of rhi\rt\rt_common.hlsli: RtInstance)
//   b0  F4FwdCb (C++: rhi\fwd\fwd_rt.h, fwd::Constants)
// With nothing bound the constants read as zeros: flags 0, every function below answers "lit" and no ray is traced.
//
// The ray: one a pixel, from the surface the pixel shader is drawing (found from SV_Position, so no shader needs a
// world position of its own) toward the sun, first hit ends it. It follows Visibility() of rt_common.hlsli: opaque
// instances stop it; glass (mask 0x04) tints it and never stops it; cut-outs (mask 0x02) either stop it as solid cards
// or are left out, by flag, because their alpha lives in a texture this stage has no binding for yet.
//
// F4FWD_OFF (a define): nothing is declared and everything answers "lit". The harness build: a shader edited by fwd.py
// must then give what the unedited rebuild gives.
#ifndef F4FWD_RT_HLSLI
#define F4FWD_RT_HLSLI

#define F4FWD_FLAG_ON            1u   // trace (off: no sun, an interior without one, or the scene is not ready)
#define F4FWD_FLAG_GLASS         2u   // glass instances are met and tint the light (needs t1)
#define F4FWD_FLAG_CUTOUT_SOLID  4u   // alpha-tested instances stop the ray as solid cards (else they are not met at all)
#define F4FWD_FLAG_DEBUG         8u   // (reserved for a debug view; no shader reads it)
#define F4FWD_FLAG_WAVES        32u   // the water moves (fwd_waves.hlsli; F4RHI_WAVES)
#define F4FWD_FLAG_RIVER        64u   // the Commonwealth: waves follow its rivers (fwd_river.hlsli)
#define F4FWD_FLAG_WATER        16u   // the water shaders' own sun lobe and depth colour (fwd_water.hlsli; F4RHI_WATER)

// Which share of its sun term a shadowed pixel keeps, by family (the define F4FWD_FAMILY fwd.py passes):
// 0 Lighting (the term is direct sunlight: none), 1 Effect (the term is the sun light's ambient colour, the engine has
// no direct term there: part of it stays), 2 Water (sun colour of the highlight and the scatter).
#ifndef F4FWD_FAMILY
#define F4FWD_FAMILY 0
#endif

#ifdef F4FWD_OFF

bool   F4FwdActive() { return false; }
float3 F4FwdSun(float4 svPosition) { return float3(1.0, 1.0, 1.0); }
float  F4FwdSunScalar(float4 svPosition) { return 1.0; }
float3 F4FwdScale(float4 svPosition) { return float3(1.0, 1.0, 1.0); }

#else

struct F4FwdInstance {     // rt_common.hlsli: RtInstance (64 bytes)
    uint   attrBase, tex; float alphaRef; uint flags;   // flags: 1 cut-out, 2 glass (alphaRef: its opacity)
    float4 uvRect;
    float3 albedo;   float pad0;                        // glass: its tint, linear
    float3 emissive; uint glow;                         // (w2-gi: 1 + the colour-table texel that multiplies emissive; not read here)
};
RaytracingAccelerationStructure  f4fwd_scene     : register(t0, space1);
StructuredBuffer<F4FwdInstance>  f4fwd_instances : register(t1, space1);
cbuffer F4FwdCb : register(b0, space1)
{
    row_major float4x4 f4fwd_pixelToScene;   // (SV_Position.xyz, 1) -> the scene's space, homogeneous; column vectors
    float3 f4fwd_toSun;      uint  f4fwd_flags;        // unit vector toward the sun, scene space; F4FWD_FLAG_*
    float3 f4fwd_cameraPos;  float f4fwd_depthMin;     // camera, scene space; SV_Position.z below this is not the world (first-person models): lit
    float  f4fwd_bias;       float f4fwd_biasSlope;  float f4fwd_rayLength;  float f4fwd_maxDistance;   // ray start = bias + slope x distance from the camera, along the sun direction; pixels farther than maxDistance are not traced (0: no limit)
    float  f4fwd_floorLighting; float f4fwd_floorEffect; float f4fwd_floorWater; float f4fwd_waterBend;        // see F4FWD_FAMILY
    float4 f4fwd_water;      // fwd_water.hlsli: x strength of the glint, y its peak (in sun colours), z light lost in the water, w least alpha of the lobe
    float4 f4fwd_wave;       // fwd_waves.hlsli: x seconds, y crest to trough, z length of the longest wave (units), w its heading (radians)
};

#define F4FWD_MASK_OPAQUE 0x41   // 0x40: rtp::MASK_PLAYER (the player's own shapes while the player's light is in the lamp pass: they stop these rays as before)
#define F4FWD_MASK_CUTOUT 0x02
#define F4FWD_MASK_GLASS  0x04

bool F4FwdActive() { return (f4fwd_flags & F4FWD_FLAG_ON) != 0u; }

float3 F4FwdTrace(float4 svPosition)
{
    if (svPosition.z < f4fwd_depthMin) return float3(1.0, 1.0, 1.0);
    float4 h = mul(f4fwd_pixelToScene, float4(svPosition.xyz, 1.0));
    float3 p = h.xyz / h.w;
    float dist = length(p - f4fwd_cameraPos);
    if (f4fwd_maxDistance > 0.0 && dist > f4fwd_maxDistance) return float3(1.0, 1.0, 1.0);
    float start = f4fwd_bias + f4fwd_biasSlope * dist;
    RayDesc r; r.Origin = p; r.Direction = f4fwd_toSun; r.TMin = start; r.TMax = f4fwd_rayLength;
    uint mask = F4FWD_MASK_OPAQUE;
    if (f4fwd_flags & F4FWD_FLAG_CUTOUT_SOLID) mask |= F4FWD_MASK_CUTOUT;
    if (f4fwd_flags & F4FWD_FLAG_GLASS) mask |= F4FWD_MASK_GLASS;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(f4fwd_scene, 0, mask, r);
    float3 through = float3(1.0, 1.0, 1.0);
    while (q.Proceed()) {
        if (q.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE) continue;
        if (!(f4fwd_flags & F4FWD_FLAG_GLASS)) { q.CommitNonOpaqueTriangleHit(); continue; }   // only cut-outs can be here: solid
        F4FwdInstance i = f4fwd_instances[q.CandidateInstanceIndex()];
        if (i.flags & 2u) {
            through *= lerp(float3(1.0, 1.0, 1.0), i.albedo, saturate(i.alphaRef));
            if (max(through.r, max(through.g, through.b)) < 0.004) { q.Abort(); return float3(0.0, 0.0, 0.0); }
        } else q.CommitNonOpaqueTriangleHit();
    }
    return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? float3(0.0, 0.0, 0.0) : through;
}

// The share of sunlight reaching this pixel's surface: traced once a pixel, however often the shader asks.
static float4 f4fwd_cache = float4(1.0, 1.0, 1.0, -1.0);
float3 F4FwdSun(float4 svPosition)
{
    if (!F4FwdActive()) return float3(1.0, 1.0, 1.0);
    if (f4fwd_cache.w < 0.0) f4fwd_cache = float4(F4FwdTrace(svPosition), 1.0);
    return f4fwd_cache.xyz;
}
float F4FwdSunScalar(float4 svPosition) { return dot(F4FwdSun(svPosition), float3(0.2126, 0.7152, 0.0722)); }
// What a sun colour is multiplied with: the visibility, not below the family's floor.
float3 F4FwdScale(float4 svPosition)
{
    if (!F4FwdActive()) return float3(1.0, 1.0, 1.0);
#if F4FWD_FAMILY == 1
    float f = f4fwd_floorEffect;
#elif F4FWD_FAMILY == 2
    float f = f4fwd_floorWater;
#else
    float f = f4fwd_floorLighting;
#endif
    return lerp(float3(f, f, f), float3(1.0, 1.0, 1.0), F4FwdSun(svPosition));
}

#endif   // F4FWD_OFF

// A constant-buffer row that holds a sun colour in xyz: the colour as it arrives at this pixel. w is left as it is.
#define F4FWD_SUN(row) float4((row).xyz * F4FwdScale(v0), (row).w)

#endif

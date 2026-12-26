// The one place where a pass reads the game's G-buffer when the game renders into a corner of its targets
// (F4RHI_RENDERSCALE, DLSS: the picture is the top-left `scale` of each full-size texture) with a jittered projection.
// Used by rt_reflect.hlsl; written so that any pass can use it. Include after rt_common.hlsli (it uses g_clipToWorld,
// g_cameraPos, g_depthMin, DecodeNormal and the three game textures t_depth, t_normal, t_motion).
//
// Conventions, all as the game has them (docs\render_targets.md):
//   - texel (x, y) of a game texture is pixel (x, y) of the rendered rectangle: Load() needs no scale; a bilinear
//     Sample() does (GbufSampleUv), and must not reach past the rectangle's edge;
//   - "uv" here is always a fraction of the RENDERED RECTANGLE, y down, not of the texture;
//   - g_clipToWorld is the inverse of the matrix the frame was DRAWN with, jitter included, so pixel -> scene position
//     needs no jitter term. Matrices of other frames (g_worldToPrevClip) are unjittered: a point they put at uv was
//     drawn at uv + that frame's jitter (GbufJitterUv turns the game's projection offset into that);
//   - motion vectors (target 32) are previous uv minus current uv, without jitter, in fractions of the rectangle;
//   - depth: world in g_depthMin..1, not reversed; below g_depthMin is first-person geometry, drawn with another
//     projection (its position cannot be had from g_clipToWorld: GbufSurface reports it as no surface).
#ifndef RT_GBUF_HLSLI
#define RT_GBUF_HLSLI

struct GbufView { float2 rect; float2 invRect; float2 texSize; };   // the rendered rectangle in pixels, its inverse, the textures' size
// texSize: the game's full target size; scale: the share of it the game rendered into (1: all of it; DLSS quality 0.667).
GbufView GbufMake(float2 texSize, float2 scale)
{
    GbufView v; v.texSize = texSize; v.rect = max(floor(texSize * scale), 1); v.invRect = 1 / v.rect; return v;
}
float2 GbufNdc(GbufView v, float2 pixelCentre) { return float2(pixelCentre.x * v.invRect.x * 2 - 1, 1 - pixelCentre.y * v.invRect.y * 2); }
float3 GbufPosition(GbufView v, float2 pixelCentre, float rawDepth)
{
    float4 p = mul(g_clipToWorld, float4(GbufNdc(v, pixelCentre), saturate((rawDepth - g_depthMin) / (1 - g_depthMin)), 1)); return p.xyz / p.w;
}
// The direction from the camera through a pixel centre.
float3 GbufViewDir(GbufView v, float2 pixelCentre)
{
    float4 p = mul(g_clipToWorld, float4(GbufNdc(v, pixelCentre), 1, 1)); return normalize(p.xyz / p.w - g_cameraPos);
}
bool GbufIsSky(float raw) { return raw >= 0.99999; }
bool GbufIsFirstPerson(float raw) { return raw < g_depthMin; }
// The world surface the game drew at a pixel of the rectangle. False for sky and for first-person geometry.
bool GbufSurface(GbufView v, uint2 px, out float3 pos, out float dist)
{
    float raw = t_depth.Load(int3(px, 0)); pos = 0; dist = 0;
    // rt_common.hlsli, g_rtBody: rays from a first-person pixel must not meet the player's own body. No ray starts on one
    // here (first person is "no surface"), and the mask is set as SurfaceAt sets it so that this stays true if that changes.
    g_rtBody = raw <= g_depthMin ? 0u : RT_MASK_PLAYERBODY;
    if (GbufIsSky(raw) || GbufIsFirstPerson(raw)) return false;
    pos = GbufPosition(v, px + 0.5, raw); dist = length(pos - g_cameraPos);
    return true;
}
float3 GbufNormal(uint2 px) { return DecodeNormal(t_normal.Load(int3(px, 0))); }   // scene space
float2 GbufMotion(uint2 px) { return t_motion.Load(int3(px, 0)); }                 // previous uv minus current uv, unjittered
// uv of a clip-space position (of any frame's matrix).
float2 GbufUv(float4 clip) { return float2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5); }
bool GbufInside(float2 uv) { return all(uv > 0) && all(uv < 1); }
int2 GbufPixel(GbufView v, float2 uv) { return clamp(int2(uv * v.rect), 0, int2(v.rect) - 1); }
// Texture coordinate for a bilinear Sample() of a game texture at uv: scaled into the corner, held half a texel
// inside the rectangle so that the filter never mixes in what lies beyond it.
float2 GbufSampleUv(GbufView v, float2 uv) { return clamp(uv * v.rect, 0.5, v.rect - 0.5) / v.texSize; }
// The game's projection offset (BSGraphics::State fOffsetX / fOffsetY, NDC units) as a uv shift: a point an unjittered
// matrix puts at uv was drawn at uv + GbufJitterUv(offset).
float2 GbufJitterUv(float2 ndcOffset) { return float2(ndcOffset.x * 0.5, -ndcOffset.y * 0.5); }
// Where the surface at pixel centre `pc` of THIS frame's picture is in LAST frame's picture (uv to sample last frame's
// textures at): through the game's motion vector, taking this frame's jitter out and putting last frame's in.
float2 GbufPrevUv(GbufView v, float2 pixelCentre, float2 motion, float2 jitterUv, float2 prevJitterUv)
{
    return pixelCentre * v.invRect + motion + (prevJitterUv - jitterUv);
}
#endif

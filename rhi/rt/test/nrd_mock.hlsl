// Shaders of the stand-in NRD library (nrd_mock.cpp): NOT a denoiser worth using, only something that consumes
// exactly what the wrapper (rhi\rt\rt_nrd.cpp) hands NRD, by NRD's rules, so that the wrapper's plumbing and
// conventions can be tested without the real library. Bindings as NRD's DXIL shaders: textures t0.. and writable
// textures u0.. in space 0, the constants b0 and the two samplers s0 (nearest), s1 (linear) in space 1.
// KIND: 0 SIGMA_SHADOW, 1 SIGMA_SHADOW_TRANSLUCENCY, 2 RELAX_DIFFUSE.
// Three dispatches a signal:
//   temporal  reprojects last frame's result along IN_MV, keeps it where last frame's view depth at that place is
//             the depth the camera matrices predict for this surface (this is where a wrong matrix, a wrong motion
//             vector sign or a wrong view depth shows: no history survives), and accumulates
//   tiles     a 16x-smaller picture of the accumulation (a downsampled pool texture)
//   blur      a small depth- and normal-guided blur into the output
#include "NRD.hlsli"

cbuffer MockCb : register(b0, space1)
{
    float4x4 gWorldToView;        // as CommonSettings: stored column-major, for column vectors
    float4x4 gViewToClip;
    float4x4 gWorldToClipPrev;
    float4 gMvScale;
    float2 gRectSize; float2 gRectSizeInv;
    float gDenoisingRange; float gMaxFrames; uint gFrame; uint gReset;
    float4 gLightDirView;         // (unused by the shaders; the test reads it back from the C++ side)
    float2 gResScale; float2 gResScalePrev;   // the drawn rectangle over the textures' size (NRD's gResolutionScale): rectangle UV -> texture UV
};
SamplerState gNearestClamp : register(s0, space1);
SamplerState gLinearClamp : register(s1, space1);

Texture2D<float>  gIn_ViewZ    : register(t0, space0);
Texture2D<float2> gIn_Mv       : register(t1, space0);
Texture2D<float4> gIn_Normal   : register(t2, space0);
Texture2D<float4> gIn_Signal   : register(t3, space0);
Texture2D<float4> gIn_Extra    : register(t4, space0);   // KIND 1: IN_TRANSLUCENCY; tiles in the blur
Texture2D<float4> gIn_History  : register(t5, space0);
Texture2D<float>  gIn_PrevZ    : register(t6, space0);
Texture2D<float>  gIn_PrevLen  : register(t7, space0);
RWTexture2D<float4> gOut_0 : register(u0, space0);
RWTexture2D<float4> gOut_1 : register(u1, space0);
RWTexture2D<float4> gOut_2 : register(u2, space0);

float4 Signal(int2 px)
{
#if KIND == 0
    float pen = gIn_Signal[px].r; float v = pen >= NRD_FP16_MAX ? 1 : 0; return float4(v, v, v, v);
#elif KIND == 1
    return gIn_Extra[px];   // x: nothing in the way, yzw: the light through
#else
    return float4(gIn_Signal[px].rgb, 0);
#endif
}
float4 History(float2 uv)
{
    float4 h = gIn_History.SampleLevel(gLinearClamp, uv * gResScalePrev, 0);
#if KIND == 2
    return float4(h.rgb, 0);
#else
    return h;
#endif
}

[numthreads(8, 8, 1)]
void temporal(uint3 id : SV_DispatchThreadID)
{
    int2 px = id.xy; if (px.x >= (int)gRectSize.x || px.y >= (int)gRectSize.y) return;
    float z = gIn_ViewZ[px];
    if (z >= gDenoisingRange) { gOut_0[px] = 0; gOut_1[px] = z; gOut_2[px] = 0; return; }
    float4 now = Signal(px); float len = 0; float4 acc = now;
    float2 uv = (px + 0.5) * gRectSizeInv, prevUv = uv + gIn_Mv[px] * gMvScale.xy;
    // this surface in view space (the projection's x and y scales and centre), in the world, and in last frame's clip space
    float2 ndc = float2(uv.x * 2 - 1, 1 - uv.y * 2);
    float3 pv = float3((ndc.x - gViewToClip[0][2]) / gViewToClip[0][0] * z, (ndc.y - gViewToClip[1][2]) / gViewToClip[1][1] * z, z);
    float3 t = float3(gWorldToView[0][3], gWorldToView[1][3], gWorldToView[2][3]);
    float3 pw = mul(transpose((float3x3)gWorldToView), pv - t);
    float4 pc = mul(gWorldToClipPrev, float4(pw, 1));
    if (!gReset && pc.w > 0 && all(prevUv > 0) && all(prevUv < 1)) {
        float was = gIn_PrevZ.SampleLevel(gNearestClamp, prevUv * gResScalePrev, 0);
        if (abs(was - pc.w) < 0.02 * pc.w + 0.5) {
            len = min(gIn_PrevLen.SampleLevel(gNearestClamp, prevUv * gResScalePrev, 0) * 255.0, gMaxFrames);
            acc = lerp(History(prevUv), now, 1 / (len + 1));
        }
    }
    gOut_0[px] = acc; gOut_1[px] = z; gOut_2[px] = min(len + 1, 255) / 255.0;
}

[numthreads(8, 8, 1)]
void tiles(uint3 id : SV_DispatchThreadID)
{
    int2 q = id.xy; int2 size = (int2(gRectSize) + 15) / 16; if (q.x >= size.x || q.y >= size.y) return;
    float4 s = 0; for (int j = 0; j < 4; ++j) s += gIn_Signal[min(q * 16 + int2(j & 1, j >> 1) * 8 + 4, int2(gRectSize) - 1)];
    gOut_0[q] = saturate(s / 4);
}

[numthreads(8, 8, 1)]
void blur(uint3 id : SV_DispatchThreadID)
{
    int2 px = id.xy; if (px.x >= (int)gRectSize.x || px.y >= (int)gRectSize.y) return;
    float z = gIn_ViewZ[px];
    gOut_1[px] = 0;
    if (z >= gDenoisingRange) return;   // as NRD: pixels beyond the range are not written
    float3 n = NRD_FrontEnd_UnpackNormalAndRoughness(gIn_Normal[px]).xyz;
    float4 sum = 0; float w = 0;
    for (int y = -2; y <= 2; ++y) for (int x = -2; x <= 2; ++x) {
#if KIND == 2
        int2 q = px + int2(x, y) * 2;
#else
        int2 q = px + int2(x, y);   // (shadows: a narrower blur, or every penumbra comes out the blur's width)
#endif
        if (any(q < 0) || q.x >= (int)gRectSize.x || q.y >= (int)gRectSize.y) continue;
        float zq = gIn_ViewZ[q]; if (zq >= gDenoisingRange) continue;
        float k = exp(-abs(zq - z) / (0.01 * z + 1e-3)) * pow(saturate(dot(n, NRD_FrontEnd_UnpackNormalAndRoughness(gIn_Normal[q]).xyz)), 16);
        sum += gIn_Signal[q] * k; w += k;
    }
    float4 c = w > 0 ? sum / w : gIn_Signal[px];
    float tile = gIn_Extra.SampleLevel(gLinearClamp, (px + 0.5) * gRectSizeInv * gResScale, 0).a;   // (read so that the downsampled texture and the linear sampler are used)
    c.a += tile * 0;
#if KIND == 2
    gOut_0[px] = float4(c.rgb, gIn_PrevLen[px] * 255.0);   // ReLAX leaves the history length in a
    gOut_1[px] = float4(c.rgb, 0);                         // next frame's history: the blurred picture
#else
    gOut_0[px] = sqrt(saturate(c));                        // stored as a square root (SIGMA_BackEnd_UnpackShadow squares it)
    gOut_1[px] = gIn_Signal[px];                           // next frame's history: the accumulation, not blurred again
#endif
}

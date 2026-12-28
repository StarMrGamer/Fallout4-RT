// The two small passes round AMD's and Intel's upscalers (F4RHI_UPSCALER; rhi\upscale\f4up.cpp). cs_6_0.
//   in    colour as the game holds it where the upscaler sits -> linear light, and the depth out of the depth-stencil
//         format -> one float: both models want linear colour, and FSR has no format for a 24-bit depth
//   out   the model's linear picture -> the game's encoding
// The pair is exact, so the picture's look stays the game's. 1 = paper white; under HDR output values go on above it.
cbuffer C : register(b0) { uint2 g_size; uint g_flags; uint g_pad; };
#define UP_OUT    1u   // the way back
#define UP_LINEAR 2u   // the colour is linear already (F4RHI_DLSS_HDR=1: the upscaler sits before tone mapping)
Texture2D<float4> t_colour : register(t0);
Texture2D<float>  t_depth  : register(t1);
RWTexture2D<float4> u_colour : register(u0);
RWTexture2D<float>  u_depth  : register(u1);

[numthreads(8, 8, 1)]
void main(uint2 px : SV_DispatchThreadID)
{
    if (any(px >= g_size)) return;
    float3 c = max(t_colour.Load(int3(px, 0)).rgb, 0);
    if (!(g_flags & UP_LINEAR)) c = pow(c, g_flags & UP_OUT ? 1 / 2.2 : 2.2);
    u_colour[px] = float4(c, 1);
    if (!(g_flags & UP_OUT)) u_depth[px] = t_depth.Load(int3(px, 0));
}

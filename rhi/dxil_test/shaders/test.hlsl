// dxil_test: shaders written for this test (nothing here comes from the game). The same source is built with fxc
// (vs_5_0 / ps_5_0 / cs_5_0, DXBC) and with dxc (*_6_5, DXIL) by build.ps1.
//
// Bindings on purpose: b1 is a root descriptor of the vertex stage in the layer, b3 goes through the pixel stage's
// constant-buffer table, t0 / s0 through its resource and sampler tables, u0 through the compute table.

cbuffer VsConsts : register(b1) { float4 scaleOffset; float4 uvScaleOffset; };
cbuffer PsConsts : register(b3) { float4 tint; float4 add; };
Texture2D tex0 : register(t0);
SamplerState samp0 : register(s0);

struct VI { float3 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };
struct VO { float4 pos : SV_Position; float2 uv : TEXCOORD0; float4 col : COLOR0; };

VO VSMain(VI i)
{
    VO o;
    o.pos = float4(i.pos.xy * scaleOffset.xy + scaleOffset.zw, i.pos.z, 1);
    o.uv = i.uv * uvScaleOffset.xy + uvScaleOffset.zw;
    o.col = i.col;
    return o;
}

float4 PSMain(VO i) : SV_Target
{
    float4 t = tex0.Sample(samp0, i.uv);
    return t * tint * i.col + add;
}

// Tells the two builds apart on screen: build.ps1 gives dxc -DMARK, so the DXIL build is green where the DXBC build is red.
float4 PSMark(VO i) : SV_Target
{
#ifdef MARK
    return float4(0, 1, 0, 1) * tint.a + add * 0;
#else
    return float4(1, 0, 0, 1) * tint.a + add * 0;
#endif
}

// Only ever used as a (wrong) replacement for PSMain: it reads an input VSMain does not write, so Direct3D 12 refuses
// the pipeline and the layer has to fall back to the original shaders.
float4 PSBad(VO i, float4 extra : TEXCOORD5) : SV_Target
{
    return tex0.Sample(samp0, i.uv) * tint + extra;
}

cbuffer CsConsts : register(b0) { uint4 seed; };
RWStructuredBuffer<uint> outBuf : register(u0);

[numthreads(16, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    outBuf[id.x] = (id.x * seed.x + seed.y) ^ (id.x << seed.z);
}

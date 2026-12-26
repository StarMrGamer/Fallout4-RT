// fwd_test: shaders written for this test (nothing here comes from the game). Built by build.ps1 with fxc (the
// "game's" DXBC) and with dxc (the replacements: PSSun with -DFWD is what devtools\shaders\fwd.py makes of an effect
// shader: a constant-buffer row holding a sun colour goes through F4FWD_SUN).
cbuffer PerGeometry : register(b2) { float4 rows[13]; };   // rows[12]: the sun colour (BSEffectShader's DLightColor sits in such a row)

struct VO { float4 pos : SV_Position; };
VO VSMain(float3 pos : POSITION) { VO o; o.pos = float4(pos, 1); return o; }

#ifdef FWD
static float4 v0 = float4(0.0, 0.0, 0.0, 0.0);   // the recovered shaders keep SV_Position in v0
#define F4FWD_FAMILY 1
#include "fwd_rt.hlsli"
#endif

float4 PSSun(VO i) : SV_Target
{
#ifdef FWD
    v0 = i.pos;
    float4 sun = F4FWD_SUN(rows[12]);
#else
    float4 sun = rows[12];
#endif
    return float4(sun.xyz, rows[0].w);
}

// A second pixel shader whose replacement has no bindings in space 1.
float4 PSPlain(VO i) : SV_Target { return float4(rows[12].zyx * 0.5, rows[0].w); }

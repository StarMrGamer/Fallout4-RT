// Motion vectors for game shaders that write none (docs/port/motion_vectors.md, section 4).
//
// Included by the edited copies of the game's shaders that devtools/shaders/mv.py writes under .local/shaders/mv
// (never committed). Nothing of the game is in this file. The including shader has already declared the game's
// per-frame buffer as `cbuffer cb12 : register(b12) { float4 cb12[N]; }` with N >= 41 (vertex stage only: the pixel
// stage gets everything through two interpolants, so it needs no register its original did not declare).
//
// PerFrame rows used (BSGraphics::Renderer::SetPerFrameConstants 0x141d11160; matrices are stored transposed, so
// component r of M*v is dot(row r, v)):
//   16-19  inverse of the (jittered) view-projection: clip position -> camera-relative world position
//   31-34  previous view-projection, unjittered        35  PosAdjust        36  PreviousPosAdjust
//   37-40  view-projection, unjittered
// World positions in shaders are relative to PosAdjust (current) or PreviousPosAdjust (previous).
//
// The vector is the game's own convention (render target 32): previous UV minus current UV, y down.
#ifndef F4MV_GAME_HLSLI
#define F4MV_GAME_HLSLI

#ifndef F4MV_OFF

#ifdef F4MV_VERTEX
// For geometry that does not move in the world (distant-tree LOD): the camera's motion alone, from the clip position
// the shader has just written. cur and prev are (x, y, w) of the unjittered clip positions now and a frame ago.
void F4MvStatic(float4 clip, out float3 cur, out float3 prev)
{
    float4 world;
    world.x = dot(cb12[16].xyzw, clip);
    world.y = dot(cb12[17].xyzw, clip);
    world.z = dot(cb12[18].xyzw, clip);
    world.w = dot(cb12[19].xyzw, clip);
    float4 now = float4(world.xyz / world.w, 1.0);
    float4 before = float4(now.xyz + cb12[35].xyz - cb12[36].xyz, 1.0);
    cur = float3(dot(cb12[37].xyzw, now), dot(cb12[38].xyzw, now), dot(cb12[40].xyzw, now));
    prev = float3(dot(cb12[31].xyzw, before), dot(cb12[32].xyzw, before), dot(cb12[34].xyzw, before));
}
#endif

// Pixel stage: the two interpolated (x, y, w) triples to the vector. Alpha 1 so that a blend state shared by all
// targets replaces the old value.
float4 F4MvOut(float3 cur, float3 prev)
{
    float2 d = cur.xy / cur.z - prev.xy / prev.z;
    return float4(d * float2(-0.5, 0.5), 0.0, 1.0);
}

// Tessellated G-buffer shaders: the previous position the domain shader hands over (POSITION2) in place of the
// current one the shipped pixel shaders project with the previous matrix.
#define F4MV_PREV(current, previous) float4((previous).xyz, 1.0)

#else

#define F4MV_PREV(current, previous) (current)

#endif
#endif

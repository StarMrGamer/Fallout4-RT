// Culling pass of the prototype (docs/port/native_culling.md). One thread per object: sphere against the six frustum
// planes, then the box around the sphere against the depth pyramid; an object that is to be drawn has its ready-made
// indirect command copied into its pipeline bucket's range of the argument buffer.
//
//   phase 1  draw what was visible last frame (and is in the frustum now)
//   phase 2  test everything against the pyramid built from phase 1's depth; store the answer for the next frame;
//            draw what is visible and was not drawn in phase 1
//   phase 3  one-phase variant: test against the previous frame's pyramid with the previous frame's matrix, draw
//
// LEAN: the command is a bare DrawIndexedInstanced record (20 bytes); otherwise it also carries a root constant-buffer
// address, a vertex buffer view and an index buffer view (64 bytes with padding).
#pragma pack_matrix(row_major)

struct Object { float4 sphere; uint bucket; uint bucketStart; uint pad0; uint pad1; };
#ifdef LEAN
struct Args { uint v[5]; };
#else
struct Args { uint v[16]; };
#endif

cbuffer Cull : register(b0) {
    float4x4 hzbViewProj;     // the matrix the pyramid's depth was drawn with
    float4 planes[6];         // this frame's frustum, normals pointing in
    float2 screen;            // size of the depth buffer in pixels
    uint2 hzbDim;             // size of pyramid level 0
    uint count, phase, hzbMips; float znear;
};

StructuredBuffer<Object> objects : register(t0);
StructuredBuffer<Args> templates : register(t1);
Texture2D<float> hzb : register(t2);
RWStructuredBuffer<Args> argsOut : register(u0);
RWByteAddressBuffer counts : register(u1);          // one counter per bucket
RWStructuredBuffer<uint> visible : register(u2);    // phase 2's answer, read by the next frame's phase 1
RWStructuredBuffer<uint> flags : register(u3);      // bit 0 drawn in phase 1, bit 1 in phase 2, bit 2 in phase 3

bool InFrustum(float4 s)
{
    for (uint i = 0; i < 6; ++i) if (dot(planes[i].xyz, s.xyz) + planes[i].w < -s.w) return false;
    return true;
}

// True only when every depth sample under the box's screen rectangle is nearer than the box's nearest corner.
bool Occluded(float4 s, bool mustBeOnScreen)
{
    float minZ = 1; float2 lo = 1e30, hi = -1e30;
    for (uint k = 0; k < 8; ++k) {
        float3 c = s.xyz + s.w * float3((k & 1) ? 1.0 : -1.0, (k & 2) ? 1.0 : -1.0, (k & 4) ? 1.0 : -1.0);
        float4 p = mul(hzbViewProj, float4(c, 1));
        if (p.w <= znear) return false;                       // touches the near plane: no rectangle, call it visible
        float3 n = p.xyz / p.w;
        float2 px = float2(n.x * 0.5 + 0.5, 0.5 - n.y * 0.5) * screen;
        lo = min(lo, px); hi = max(hi, px); minZ = min(minZ, n.z);
    }
    lo -= 1; hi += 1;                                          // a pixel of slack for the rasterizer's own rounding
    if (mustBeOnScreen && (lo.x < 0 || lo.y < 0 || hi.x > screen.x || hi.y > screen.y)) return false;   // not all of it was on screen in that frame
    lo = clamp(lo, 0, screen - 0.5); hi = clamp(hi, 0, screen - 0.5);
    uint2 t0 = min(uint2(lo * float2(hzbDim) / screen), hzbDim - 1);
    uint2 t1 = min(uint2(hi * float2(hzbDim) / screen), hzbDim - 1);
    uint level = 0;
    while (level + 1 < hzbMips && (((t1.x >> level) - (t0.x >> level)) > 1 || ((t1.y >> level) - (t0.y >> level)) > 1)) ++level;
    if (((t1.x >> level) - (t0.x >> level)) > 1 || ((t1.y >> level) - (t0.y >> level)) > 1) return false;
    uint2 a = t0 >> level, b = t1 >> level;
    float d = max(max(hzb.Load(int3(a.x, a.y, level)), hzb.Load(int3(b.x, a.y, level))), max(hzb.Load(int3(a.x, b.y, level)), hzb.Load(int3(b.x, b.y, level))));
    return minZ - 4e-7 > d;
}

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    uint i = id.x; if (i >= count) return;
    Object o = objects[i];
    bool inside = InFrustum(o.sphere), draw;
    if (phase == 1) { draw = inside && visible[i] != 0; flags[i] = draw ? 1 : 0; }
    else if (phase == 2) {
        bool vis = inside && !Occluded(o.sphere, false);
        visible[i] = vis ? 1 : 0;
        uint f = flags[i]; draw = vis && !(f & 1); if (draw) flags[i] = f | 2;
    } else { draw = inside && !Occluded(o.sphere, true); flags[i] = draw ? 4 : 0; }
    if (!draw) return;
    uint slot; counts.InterlockedAdd(o.bucket * 4, 1, slot);
    argsOut[o.bucketStart + slot] = templates[i];
}

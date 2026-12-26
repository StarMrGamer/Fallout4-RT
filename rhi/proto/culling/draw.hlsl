// Drawing shaders of the prototype. Default: the object's constants are a constant buffer at b2 whose address each
// indirect command sets (the way the game's unchanged shaders read their per-object constants). LEAN: the object's
// index arrives as a per-instance vertex attribute (the command's StartInstanceLocation picks it) and the constants
// are read from one structured buffer; this needs a changed vertex shader.
#pragma pack_matrix(row_major)
cbuffer Frame : register(b0) { float4x4 viewProj; }
cbuffer Material : register(b1) { float4 tint; }
#ifdef LEAN
struct ObjConst { float4x4 world; uint id; uint3 p0; float4 p1[11]; };   // 256 bytes, the constant block as it lies in memory
StructuredBuffer<ObjConst> objs : register(t0);
#else
cbuffer Obj : register(b2) { float4x4 world; uint objId; }
#endif

struct VI {
    float3 pos : POSITION; float3 nrm : NORMAL;
#ifdef LEAN
    uint obj : OBJ;
#endif
};
struct VO { float4 pos : SV_Position; float3 nrm : NORMAL; nointerpolation uint id : ID; };

VO vsmain(VI v)
{
#ifdef LEAN
    float4x4 world = objs[v.obj].world; uint objId = objs[v.obj].id;
#endif
    VO o; o.pos = mul(viewProj, mul(world, float4(v.pos, 1))); o.nrm = mul((float3x3)world, v.nrm); o.id = objId; return o;
}

struct PO { float4 colour : SV_Target0; uint id : SV_Target1; };
PO psmain(VO i)
{
    PO o; float l = 0.35 + 0.65 * saturate(dot(normalize(i.nrm), normalize(float3(0.4, 0.8, -0.45))));
    o.colour = float4(tint.rgb * l, 1); o.id = i.id + 1; return o;
}

// Drawing of the offline culling test (rhi\cull\test\cull_test.cpp): one draw per object, the object's number as the colour.
#pragma pack_matrix(row_major)
cbuffer Frame : register(b0) { row_major float4x4 viewProj; }
cbuffer Draw : register(b1) { uint object; }
struct World { row_major float4x4 m; };
StructuredBuffer<World> worlds : register(t0);
float4 vsmain(float3 p : POSITION) : SV_Position { return mul(viewProj, mul(worlds[object].m, float4(p, 1))); }
uint psmain() : SV_Target { return object + 1; }

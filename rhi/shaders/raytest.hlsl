// Ray tracing smoke test: one inline ray per pixel, straight into the screen, against the test scene.
// Compiled by rhi\build.ps1 with dxc (ps_6_5) into out\raytest_ps.h.
RaytracingAccelerationStructure scene : register(t0);
cbuffer c : register(b0) { float2 size; }

float4 main(float4 pos : SV_Position) : SV_Target
{
    RayDesc ray;
    ray.Origin = float3(pos.x / size.x * 2 - 1, 1 - pos.y / size.y * 2, -1);
    ray.Direction = float3(0, 0, 1);
    ray.TMin = 0; ray.TMax = 10;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;
    q.TraceRayInline(scene, 0, 0xff, ray);
    q.Proceed();
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        return float4(0, q.CommittedRayT() * 0.5, 1, 1);   // the test triangle is at distance 1: green 0.5
    return float4(0.25, 0, 0, 1);
}

float4 vsmain(uint id : SV_VertexID) : SV_Position { return float4(float(id & 1) * 4 - 1, 1 - float(id >> 1) * 4, 0, 1); }

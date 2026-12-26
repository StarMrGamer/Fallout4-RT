// The Commonwealth's rivers as rough centre lines, for waves that follow them up from the sea (fwd_waves.hlsli); the count grows downstream. Measured by hand; every
// branch ends with the count of the place where it meets the next water.
#ifndef F4RIVER_HLSLI
#define F4RIVER_HLSLI
struct F4River { float4 line_; float start; };       // from xy to zw; units along the river at its start
static const int F4RIVER_COUNT = 34;
static const F4River f4river[F4RIVER_COUNT] = {
    { float4(-4462, -144925, -8575, -131878), 0 },
    { float4(-8575, -131878, -19244, -112661), 13680 },
    { float4(-19244, -112661, -26550, -95544), 35660 },
    { float4(-26550, -95544, -27236, -73992), 54271 },
    { float4(-27236, -73992, -37326, -73221), 75834 },
    { float4(-37326, -73221, -36340, -54539), 85953 },
    { float4(-36340, -54539, -48059, -43163), 104661 },
    { float4(-48059, -43163, -49173, -30181), 120994 },
    { float4(-49173, -30181, -56779, -18269), 134023 },
    { float4(-56779, -18269, -54764, -187), 148157 },
    { float4(-54764, -187, -45424, 9475), 166351 },
    { float4(-45424, 9475, -37068, 5833), 179789 },
    { float4(-37068, 5833, -34177, -4258), 188904 },
    { float4(-34177, -4258, -19265, -8564), 199401 },
    { float4(-19265, -8564, -5318, -8778), 214922 },
    { float4(-5318, -8778, 7428, -3679), 228871 },
    { float4(7428, -3679, 11434, 3348), 242599 },
    { float4(11434, 3348, 23946, 6818), 250688 },
    { float4(23946, 6818, 34101, 9989), 263672 },
    { float4(34101, 9989, 37957, -1322), 274311 },
    { float4(37957, -1322, 46033, -16234), 286261 },
    { float4(-15988, 52729, -12817, 42918), 199287 },
    { float4(-12817, 42918, -4118, 32591), 209598 },
    { float4(-4118, 32591, 2158, 31456), 223101 },
    { float4(2158, 31456, 7964, 23122), 229478 },
    { float4(7964, 23122, 20775, 22072), 239635 },
    { float4(20775, 22072, 34572, 17144), 252489 },
    { float4(34572, 17144, 34101, 9989), 267140 },
    { float4(29602, 100140, 33330, 85828), 216525 },
    { float4(33330, 85828, 46163, 77688), 231314 },
    { float4(46163, 77688, 55995, 77131), 246511 },
    { float4(55995, 77131, 58910, 59435), 256359 },
    { float4(58910, 59435, 62466, 45188), 274293 },
    { float4(62466, 45188, 69150, 32612), 288977 }
};

// Where a place lies along (x) and across (y) the river, which way that is there, and how far the centre line is.
// Segments are blended by nearness, so the count has no seam in a bend.
void F4RiverPlace(float2 p, out float2 place, out float2 along, out float away)
{
    float3 sum = float3(0.0, 0.0, 0.0); along = float2(0.0, 0.0); float nearest = 1e12;
    for (int i = 0; i < F4RIVER_COUNT; ++i) {
        float2 a = f4river[i].line_.xy, d = f4river[i].line_.zw - a, r = p - a;
        float len = length(d); d /= len;
        float s = dot(r, d), t = dot(r, float2(-d.y, d.x)), off = s - clamp(s, 0.0, len), q = off * off + t * t;
        nearest = min(nearest, q);
        float w = 1e6 / (q + 1e6); w = w * w * w;
        sum += float3(f4river[i].start + s, t, 1.0) * w; along += d * w;
    }
    place = sum.xy / sum.z; along = normalize(along); away = sqrt(nearest);
}
#endif
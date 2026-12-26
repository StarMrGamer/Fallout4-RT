// Forward-lit surfaces and the ray-traced sun (checks R8, L6): what f4rhi.cpp hands the native layer for the game's
// pixel shaders that fwd.py rebuilt with a ray query (rhi\fwd\fwd_rt.hlsli; docs\port\rt_forward.md).
// The layout is the shader's F4FwdCb, register b0 of space 1.
#pragma once
#include <cstring>

namespace fwd {

enum : unsigned { FLAG_ON = 1, FLAG_GLASS = 2, FLAG_CUTOUT_SOLID = 4, FLAG_DEBUG = 8, FLAG_WATER = 16, FLAG_WAVES = 32, FLAG_RIVER = 64 };
enum : unsigned { SLOT_SCENE = 0, SLOT_INSTANCES = 1, SLOT_CONSTANTS = 2 };   // N11_SetExtra

struct Constants {                 // 160 bytes; a constant buffer view wants 256: the caller pads
    float pixelToScene[16];        // row-major, multiplies the column vector (SV_Position.x, y, z, 1)
    float toSun[3];      unsigned flags;
    float cameraPos[3];  float depthMin;
    float bias, biasSlope, rayLength, maxDistance;
    float floorLighting, floorEffect, floorWater, waterBend;
    float water[4];                // F4RHI_WATER: glint strength, its peak in sun colours, light lost in the water, least alpha of the lobe
    float wave[4];                 // F4RHI_WAVES: seconds, crest to trough, length of the longest wave, its heading
};
static_assert(sizeof(Constants) == 160, "F4FwdCb");

// pixelToScene from the matrix the ray tracing passes use for the same job (rtp::Constants::clipToWorld: row-major,
// column vectors, taking (ndc x, ndc y, depth with depthMin taken out, 1)) and the rectangle the world is drawn into:
// x, y its top-left corner in pixels, w, h its size. ndc x = (px - x) / w * 2 - 1, ndc y = 1 - (py - y) / h * 2,
// d = (z - depthMin) / (1 - depthMin).
inline void PixelToScene(float out[16], const float clipToScene[16], float x, float y, float w, float h, float depthMin)
{
    const float a[16] = {
        2.0f / w, 0, 0, -2.0f * x / w - 1.0f,
        0, -2.0f / h, 0, 2.0f * y / h + 1.0f,
        0, 0, 1.0f / (1.0f - depthMin), -depthMin / (1.0f - depthMin),
        0, 0, 0, 1 };
    for (int r = 0; r < 4; ++r) for (int c = 0; c < 4; ++c) {
        float s = 0; for (int k = 0; k < 4; ++k) s += clipToScene[r * 4 + k] * a[k * 4 + c];
        out[r * 4 + c] = s;
    }
}

}   // namespace fwd

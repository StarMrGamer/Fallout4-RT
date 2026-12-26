// F4RHI: frame-rate independence switches (docs/port/CHANGES.md 3.12; dev notes frame_time.md, section 4.5).
//
// f4rhi.dll exports `unsigned int __cdecl F4RHI_FrameTimeFlags(void)`; each bit asks for one correction of code that is
// wrong above 60 frames a second. Without the DLL, without the export or with a bit clear the game does what it did.
// The function below is static: every file that includes this header gets its own copy and its own cached pointer (new
// code of one file cannot name new data of another). It is a plain read, callable from any thread.
//
// A file that includes this needs "__imp_GetModuleHandleA" and "__imp_GetProcAddress" in the symbols of its
// build/units/*.json entry (0x142c173c0 and 0x142c17498).
#ifndef F4RHI_FRAMETIME_H
#define F4RHI_FRAMETIME_H

// The two Windows functions are called through the game's import table entries, named as the linker names them, so
// this header does not clash with <windows.h> (whose declarations have other parameter types) in files that include it.
extern "C" {
extern void* (__stdcall* __imp_GetModuleHandleA)(const char*);
extern void* (__stdcall* __imp_GetProcAddress)(void*, const char*);
}

// The application timer's deltas of the current frame (BSTimer at 0x145b5b6c0): scaled by the time multiplier, and real.
namespace f4rhi_ft { extern float DAT_145b5b6d0; extern float DAT_145b5b6d4; }
#define F4RHI_AppDelta f4rhi_ft::DAT_145b5b6d0
#define F4RHI_RealDelta f4rhi_ft::DAT_145b5b6d4

enum F4RHI_FrameTimeBit
{
    F4RHI_FT_PRECISE_DELTA = 0x01,   // BSTimer::Update: performance-counter delta, 1 ms floor
    F4RHI_FT_CLOTH         = 0x02,   // cloth steps from an accumulator (no forced step every frame)
    F4RHI_FT_TIME_RAMP     = 0x04,   // global time multiplier ramp per time, not per frame
    F4RHI_FT_FACTORS       = 0x08,   // per-frame blend factors and counters in actor, camera and player code
    F4RHI_FT_INPUT         = 0x10,   // per-frame input scaling (lock-pick mouse, menu cursor)
    F4RHI_FT_STREAMING     = 0x20,   // per-frame streaming budgets scaled to the frame length
    F4RHI_FT_LOADSCREEN    = 0x40,   // loading screen at a fixed rate: bits 8-15 are then its frame interval in ms
    F4RHI_FT_LOADSLEEP_MASK = 0xff00 // bits 8-15: ms (sleep after each loading-screen frame, or the interval with 0x40)
};

static unsigned int F4RHI_FrameTime()
{
    typedef unsigned int __cdecl Flags_t(void);
    static Flags_t* s_pFlags = 0;
    static int s_iTries = 0;
    if (!s_pFlags)
    {
        // the renderer loads the DLL after the first frames' worth of start-up code: look again until it is there
        if (s_iTries >= 4096)
            return 0;
        ++s_iTries;
        void* hrhi = __imp_GetModuleHandleA("f4rhi.dll");
        if (!hrhi)
            return 0;
        s_iTries = 4096;
        s_pFlags = reinterpret_cast<Flags_t*>(__imp_GetProcAddress(hrhi, "F4RHI_FrameTimeFlags"));
        if (!s_pFlags)
            return 0;
    }
    return s_pFlags();
}

// Helpers for turning a constant that the game applies once a frame into its equivalent for a frame of `seconds`, with
// a 1/60 s frame as the reference (at 60 frames a second the result is the game's own). No C runtime calls: new code
// may only call what its file already calls.
#include <xmmintrin.h>

// The frame's length in 1/60 s frames, at most 4 (a 15 a second frame).
static float F4RHI_Frames(float seconds)
{
    float frames = seconds * 60.0f;
    if (!(frames > 0.0f))
        return 0.0f;
    return frames > 4.0f ? 4.0f : frames;
}

// base ^ exponent for base in [0, 1] and exponent in [0, 4]: what is left after `exponent` frames of a per-frame decay.
static float F4RHI_Pow(float base, float exponent)
{
    if (!(base > 0.0f))
        return 0.0f;
    if (base >= 1.0f || !(exponent > 0.0f))
        return 1.0f;
    if (base < 0.0001f)
        base = 0.0001f;
    // ln(base) = 16 ln(base^(1/16)); the root is in [0.56, 1], where the atanh series converges quickly
    float root = _mm_cvtss_f32(_mm_sqrt_ss(_mm_sqrt_ss(_mm_sqrt_ss(_mm_sqrt_ss(_mm_set_ss(base))))));
    float y = (root - 1.0f) / (root + 1.0f);
    float y2 = y * y;
    float ln = 32.0f * y * (1.0f + y2 * (1.0f / 3.0f + y2 * (1.0f / 5.0f + y2 * (1.0f / 7.0f))));
    // exp(v) = exp(v / 64)^64; v / 64 is in [-0.6, 0] (in [-0.05, 0] for the factors the game uses)
    float x = ln * exponent * (1.0f / 64.0f);
    float e = 1.0f + x * (1.0f + x * (0.5f + x * (1.0f / 6.0f + x * (1.0f / 24.0f))));
    e *= e; e *= e; e *= e; e *= e; e *= e; e *= e;
    return e;
}

// A blend `x += (target - x) * perFrame` as the factor for a frame of `seconds`.
static float F4RHI_Blend(float perFrame, float seconds)
{
    return 1.0f - F4RHI_Pow(1.0f - perFrame, F4RHI_Frames(seconds));
}

#endif

// src/f4staging/f4blk_141b10000_3_f2.cpp: Fallout 4 staging unit (functions of one address window and flag set, until the unit map moves them
// into their original files: standards Q8).
#include "f4_common.h"
#include "f4rhi_frametime.h"   // F4RHI: F4RHI_FrameTime() (f4rhi.dll, switch F4RHI_FRAMETIME); 0 without the DLL, and the changes below are then inactive


// @f4 0x141b138d0
namespace f4m_141b138d0 {
extern float DAT_1438457d0;     // global time multiplier

class BSTimer
{
public:
    void Update(unsigned int auiTime);

    int64_t iHighPrecisionInitTime;     // 0x00
    float fClamp;                       // 0x08
    float fClampRemainder;              // 0x0c
    float fDelta;                       // 0x10
    float fRealTimeDelta;               // 0x14
    uint64_t uiLastTime;                // 0x18
    uint64_t uiFirstTime;               // 0x20
    uint64_t uiDisabledLastTime;        // 0x28
    uint64_t uiDisabledFirstTime;       // 0x30
    unsigned int uiDisableCounter;      // 0x38
    bool bUseGlobalTimeMultiplierTarget;// 0x3c
};

// F4RHI: frame time. The delta below is in whole milliseconds and never under 8, so above 125 frames a second every timer
// runs ahead of the clock. When f4rhi.dll exports F4RHI_FrameTimeFlags and bit 0 of its answer is set, the delta of an
// enabled, unclamped timer is taken from the performance counter instead (seconds since this timer's previous update,
// kept between 1 and 166 ms). Without the DLL, without the export or with the bit clear nothing changes. The bit is
// bit 0 of the switch F4RHI_FRAMETIME (F4RHI_FT_PRECISE_DELTA), set in the play configuration. See
// docs/port/CHANGES.md 3.12; dev notes frame_time.md.
extern "C" __declspec(dllimport) void* __stdcall GetModuleHandleA(const char*);
extern "C" __declspec(dllimport) void* __stdcall GetProcAddress(void*, const char*);
extern "C" __declspec(dllimport) int __stdcall QueryPerformanceCounter(long long* count);
extern "C" long long DAT_145b5b6b0;   // performance counter ticks a second (what the callers divide by)
extern "C" long long _InterlockedCompareExchange64(long long volatile*, long long, long long);
#pragma intrinsic(_InterlockedCompareExchange64)
typedef unsigned int __cdecl F4RHI_FrameTimeFlags_t(void);

static F4RHI_FrameTimeFlags_t* F4RHI_FrameTimeFlagsExport()
{
    // the first timers are updated before the renderer loads the DLL: look again until the module is there
    static F4RHI_FrameTimeFlags_t* s_pFlags = 0;
    static int s_iTries = 0;
    if (!s_pFlags && s_iTries < 4096)
    {
        ++s_iTries;
        if (void* hrhi = GetModuleHandleA("f4rhi.dll"))
        {
            s_pFlags = reinterpret_cast<F4RHI_FrameTimeFlags_t*>(GetProcAddress(hrhi, "F4RHI_FrameTimeFlags"));
            s_iTries = 4096;
        }
    }
    return s_pFlags;
}

// The counter value at each timer's previous update. BSTimer has no room for it, so it is kept here by timer address (the
// game's long-lived timers are few: the application's, the menus', one more global and some held in objects; one
// that finds no free entry keeps the millisecond delta).
struct F4TimerCount
{
    volatile long long timer;
    long long last;
};
static F4TimerCount s_f4TimerCounts[32];

// Notes the counter for this timer; true with the seconds since its previous update when there was one.
static bool F4RHI_PreciseDelta(const void* timer, float* seconds)
{
    long long now = 0;
    QueryPerformanceCounter(&now);
    const long long key = reinterpret_cast<long long>(timer);
    for (int i = 0; i < 32; ++i)
    {
        F4TimerCount& entry = s_f4TimerCounts[i];
        long long owner = entry.timer;
        if (owner == 0)
        {
            owner = _InterlockedCompareExchange64(&entry.timer, key, 0);
            if (owner == 0)
            {
                entry.last = now;
                return false;
            }
        }
        if (owner == key)
        {
            const long long ticks = now - entry.last;
            entry.last = now;
            if (ticks <= 0 || DAT_145b5b6b0 <= 0)
                return false;
            *seconds = static_cast<float>(static_cast<double>(ticks) / static_cast<double>(DAT_145b5b6b0));
            return true;
        }
    }
    return false;
}

// src: PC_PDB_2019 0x141b138d0
void BSTimer::Update(unsigned int auiTime)
{
    // F4RHI: the counter is noted on every update (also of a disabled or clamped timer) so that the first precise delta
    // after such a stretch is one frame long
    float fPrecise = 0.0f;
    bool bPrecise = false;
    if (F4RHI_FrameTimeFlags_t* pFlags = F4RHI_FrameTimeFlagsExport())
        bPrecise = F4RHI_PreciseDelta(this, &fPrecise) && (pFlags() & 1) != 0;
    uint64_t uiCurrentTime = auiTime - uiFirstTime;
    if (uiDisableCounter == 0)
    {
    if (fClamp != 0.0f)
    {
        float fTime = fClamp + fClampRemainder;
        unsigned int uiMS = (unsigned int)(int64_t)fTime;
        fDelta = fClamp * 0.001f;
        fClampRemainder = fTime - (float)uiMS;
        uiCurrentTime = uiLastTime + uiMS;
    }
    else
    {
        uint64_t uiDiff = uiCurrentTime - uiLastTime;
        if (uiDiff > 0xa6)
            uiDiff = 0xa6;
        else if (uiDiff < 8)
            uiDiff = 8;
        fDelta = (float)uiDiff * 0.001f;
        // F4RHI: the precise delta in place of the millisecond one (bit 0 of F4RHI_FrameTimeFlags; see above)
        if (bPrecise)
            fDelta = fPrecise > 0.166f ? 0.166f : (fPrecise < 0.001f ? 0.001f : fPrecise);
    }
    uiLastTime = uiCurrentTime;
    fRealTimeDelta = fDelta;
    fDelta = fDelta * DAT_1438457d0;
    }
    else
    {
        fDelta = 0.0f;
        fRealTimeDelta = 0.0f;
    }
}
}   // namespace f4m_141b138d0

// @f4 0x141b139a0
namespace f4m_141b139a0 {
struct Timer_141b139a0
{
    char pad00[0x10];
    float scale;                // 0x10
    char pad14[0x3c - 0x14];
    uint8_t active;             // 0x3c

    void FUN_141b139a0(float newRate, bool rescale);
};

extern float DAT_1438457d0;     // current rate
extern float DAT_1438457d4;     // requested rate

void Timer_141b139a0::FUN_141b139a0(float newRate, bool rescale)
{
    if (active)
    {
        DAT_1438457d4 = newRate;
        if (rescale)
        {
            float current = DAT_1438457d0;
            float ratio = current > 0.0f ? newRate / current : 0.0f;
            scale = ratio * scale;
            DAT_1438457d0 = DAT_1438457d4;
        }
    }
    else
    {
        DAT_1438457d4 = newRate;
        float current = DAT_1438457d0;
        if (newRate != current)
        {
            scale = scale / current;
            DAT_1438457d0 = newRate;
            scale = newRate * scale;
        }
    }
}
}   // namespace f4m_141b139a0

// @f4 0x141b13a20
namespace f4m_141b13a20 {
extern float DAT_1438457d0; // Current global time multiplier.
extern float DAT_1438457d4; // Target global time multiplier.
extern float DAT_145b5b6d4; // F4RHI (for the ramp below): the application timer's unscaled delta of the frame before (this runs ahead of its update).

class BSTimer
{
public:
    static void UpdateGlobalTimeMultiplier();
};

// src: PC_PDB_2019 0x141b13a20
void BSTimer::UpdateGlobalTimeMultiplier()
{
    float current = DAT_1438457d0;
    const float target = DAT_1438457d4;
    if (current != target) {
        const float scaledStep = current * 0.02f;
        float step = scaledStep < 0.02f ? 0.02f : scaledStep;
        // F4RHI: the step is per frame, so slow-motion ramps (VATS, kill cameras, sgtm) end sooner the higher the frame
        // rate. With F4RHI_FT_TIME_RAMP it is the step of a 1/60 s frame scaled to the real length of the last frame
        // (at most ten such frames at once; a stopped timer, delta 0, keeps the per-frame step).
        if ((F4RHI_FrameTime() & F4RHI_FT_TIME_RAMP) != 0 && DAT_145b5b6d4 > 0.0f) {
            const float frames = DAT_145b5b6d4 * 60.0f;
            step *= frames > 10.0f ? 10.0f : frames;
        }
        if (current < target) {
            current += step;
            if (current < target) {
                DAT_1438457d0 = current;
            } else {
                DAT_1438457d0 = target;
            }
        } else {
            current -= step;
            if (current > target) {
                DAT_1438457d0 = current;
            } else {
                DAT_1438457d0 = target;
            }
        }
    }
}
}   // namespace f4m_141b13a20

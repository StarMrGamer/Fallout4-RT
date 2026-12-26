// F4RHI: motion-vector corrections on the game's side (docs/port/CHANGES.md 3.10; dev notes motion_vectors.md, section 5).
//
// f4rhi.dll exports `unsigned int __cdecl F4RHI_MvFlags(void)`; each bit asks for one correction of what the game puts
// into the "previous frame" inputs of its G-buffer shaders. Without the DLL, without the export or with a bit clear the
// game does what it did. Same pattern as f4rhi_frametime.h: the function is static (a copy and a cached pointer per
// file that includes this), a plain read, callable from any thread.
//
// A file that includes this needs "__imp_GetModuleHandleA" and "__imp_GetProcAddress" in the symbols of its
// build/units/*.json entry (0x142c173c0 and 0x142c17498); the wind helper also needs the renderer's frame counter
// (0x146541f88) declared by the including file and passed in.
#ifndef F4RHI_MV_H
#define F4RHI_MV_H

extern "C" {
extern void* (__stdcall* __imp_GetModuleHandleA)(const char*);
extern void* (__stdcall* __imp_GetProcAddress)(void*, const char*);
}

enum F4RHI_MvBit
{
    F4RHI_MV_WIND    = 0x01,   // trees and grass: the previous wind time is last frame's, not "the last draw's"
    F4RHI_MV_LOD     = 0x02,   // instanced distant objects: previous world = world (it was never written)
    F4RHI_MV_CLEAR   = 0x04,   // the motion target is cleared when the G-buffer is bound (the game restores it)
};

static unsigned int F4RHI_Mv()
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
        s_pFlags = reinterpret_cast<Flags_t*>(__imp_GetProcAddress(hrhi, "F4RHI_MvFlags"));
        if (!s_pFlags)
            return 0;
    }
    return s_pFlags();
}

// The wind clock of the frame before this one. The game keeps "previous wind time" per tree node and per grass
// property and overwrites it at every draw, so the second shape of a tree, a second pass in the same frame or a tree
// that was not drawn for a while get a previous time that is not last frame's (equal to now: no wind motion; or old:
// one large step). The clock is global, so its previous-frame value is too: this keeps the value the clock had when the
// renderer's frame counter last changed. `frame` is DAT_146541f88 (incremented in BSGraphics::Renderer::Begin), `now`
// the unscaled wind time of this draw. Statics are per including file; a race between two threads registering passes
// at a frame boundary costs at most one draw one frame of wind motion.
static float F4RHI_MvPreviousWind(unsigned int frame, float now)
{
    static unsigned int s_uiFrame = 0xffffffffu;
    static float s_fNow = 0.0f, s_fPrevious = 0.0f;
    static bool s_bSeen = false;
    if (frame != s_uiFrame)
    {
        // not the frame after the last one seen (first use, or nothing with wind was drawn in between): no motion
        s_fPrevious = (s_bSeen && frame - s_uiFrame == 1u) ? s_fNow : now;
        s_fNow = now;
        s_uiFrame = frame;
        s_bSeen = true;
    }
    return s_fPrevious;
}

#endif

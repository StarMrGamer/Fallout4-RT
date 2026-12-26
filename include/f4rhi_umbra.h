// F4RHI: the Umbra visibility query, timed and shortened (docs/port/umbra_query.md; rhi/hitch/umbra_query.inl).
//
// f4rhi.dll exports `int __cdecl F4RHI_Umbra(int what, int arg)`. Without the DLL, without the export or with none of
// the F4RHI_UMBRA_* switches set every call returns 0 and the game does what it did: four tiles, the launch after the
// frame's job lists were woken, the shadow-caster query whenever sun shadows are on.
//
//   kF4UmbraEarly          Main::OnIdle (0x140d38e60): 1, launch the view query before the job-list thread is woken
//   kF4UmbraWantJobs       LaunchQuery (0x1427ae2f0): the number of tiles wanted, 5 to 8; 0, the game's 4
//   kF4UmbraLaunch         LaunchQuery, just before the tiles are submitted; arg: the number of tiles of this launch
//   kF4UmbraJobs           the number of tiles of the launch that is out (0: 4), for the tile's own call (0x1427b5a90)
//                          and for DoQuery's merge
//   kF4UmbraSliceBegin/End a tile's job, on a job thread; arg: its index
//   kF4UmbraEnter/Exit     DoQuery (0x1427ae4b0), around the whole of it
//   kF4UmbraSkipShadow     DoQuery: 1, leave the sun's shadow-caster query out this frame (nothing reads its lists)
//   kF4UmbraWaitBegin/End  DoQuery, around the wait for the view query's tiles
//   kF4UmbraShadow*        DoQuery, around the shadow (and the rain) part and around its wait for the four other tiles
//
// Same pattern as f4rhi_dlss_hdr.h: static (a copy and a cached pointer per including file); the module is looked for
// again until it is there (a job thread may ask before the renderer has loaded it), the export once. A file that
// includes this needs "__imp_GetModuleHandleA" and "__imp_GetProcAddress" in the symbols of its build/units/*.json entry
// (0x142c173c0 and 0x142c17498).
#ifndef F4RHI_UMBRA_H
#define F4RHI_UMBRA_H

extern "C" {
extern void* (__stdcall* __imp_GetModuleHandleA)(const char*);
extern void* (__stdcall* __imp_GetProcAddress)(void*, const char*);
}

enum
{
    kF4UmbraEarly = 0,
    kF4UmbraWantJobs,
    kF4UmbraLaunch,
    kF4UmbraJobs,
    kF4UmbraSliceBegin,
    kF4UmbraSliceEnd,
    kF4UmbraEnter,
    kF4UmbraSkipShadow,
    kF4UmbraWaitBegin,
    kF4UmbraWaitEnd,
    kF4UmbraShadowBegin,
    kF4UmbraShadowWaitBegin,
    kF4UmbraShadowWaitEnd,
    kF4UmbraShadowEnd,
    kF4UmbraExit,
    kF4UmbraMaxJobs = 8
};

static inline int F4RHI_Umbra(int aiWhat, int aiArg)
{
    typedef int __cdecl Umbra_t(int what, int arg);
    static Umbra_t* s_pUmbra = 0;
    static int s_iTries = 0;
    if (!s_pUmbra && s_iTries < 4096)
    {
        ++s_iTries;
        if (void* hrhi = __imp_GetModuleHandleA("f4rhi.dll"))
        {
            s_pUmbra = reinterpret_cast<Umbra_t*>(__imp_GetProcAddress(hrhi, "F4RHI_Umbra"));
            s_iTries = 4096;
        }
    }
    return s_pUmbra ? s_pUmbra(aiWhat, aiArg) : 0;
}

// The number of tiles of the view query that is out: the game's 4 unless the launch said otherwise.
static inline int F4RHI_UmbraJobs()
{
    const int iJobs = F4RHI_Umbra(kF4UmbraJobs, 0);
    return iJobs > 4 && iJobs <= kF4UmbraMaxJobs ? iJobs : 4;
}

#endif

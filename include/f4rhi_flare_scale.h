// F4RHI: the lens flare's visibility test under a render scale (F4RHI_FLARESCALE, rhi\dlss\menu_scale.inl,
// docs/port/dlss_hdr.md section 9 item 8).
//
// f4rhi.dll exports `int __cdecl F4RHI_FlareScale(void* renderTargetManager, float* ratios)`: 1 and the two current
// dynamic-resolution ratios when the switch is on and the scene is drawn into the top-left ratio x ratio of its
// targets; the caller (BSImagespaceShaderLensFlareVisibility::Render 0x14281a180) then multiplies the screen positions
// it hands the visibility shader by them. Without the DLL, without the export or with the switch off: 0, nothing changes.
//
// Same pattern as f4rhi_dlss_hdr.h: static (a copy and a cached pointer per including file). A file that includes this
// needs "__imp_GetModuleHandleA" and "__imp_GetProcAddress" in the symbols of its build/units/*.json entry
// (0x142c173c0 and 0x142c17498). The game's own objects are named by their addresses, which the build resolves.
#ifndef F4RHI_FLARE_SCALE_H
#define F4RHI_FLARE_SCALE_H

extern "C" {
extern void* (__stdcall* __imp_GetModuleHandleA)(const char*);
extern void* (__stdcall* __imp_GetProcAddress)(void*, const char*);
}

namespace f4rhi_fs {
extern char DAT_14384fd30;       // BSGraphics::RenderTargetManager
}

static int F4RHI_FlareScaleRatios(float* apRatios)
{
    typedef int __cdecl FlareScale_t(void* renderTargetManager, float* ratios);
    static FlareScale_t* s_pFlareScale = 0;
    static bool s_bLooked = false;
    if (!s_bLooked)
    {
        // the renderer has loaded the DLL long before the first world frame
        if (void* hrhi = __imp_GetModuleHandleA("f4rhi.dll"))
            s_pFlareScale = reinterpret_cast<FlareScale_t*>(__imp_GetProcAddress(hrhi, "F4RHI_FlareScale"));
        s_bLooked = true;
    }
    return s_pFlareScale ? s_pFlareScale(&f4rhi_fs::DAT_14384fd30, apRatios) : 0;
}

#endif

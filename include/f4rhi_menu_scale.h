// F4RHI: the render scale kept while the Pip-Boy is open (F4RHI_PIPBOYSCALE, rhi\dlss\menu_scale.inl,
// docs/port/dlss_hdr.md "Pip-Boy and the effects after DLSS").
//
// f4rhi.dll exports `int __cdecl F4RHI_PipboyScale(int stage, void* renderTargetManager)`.
//
//   F4RHI_PipboyScaleStage(0)   FUN_141d31b90 (the dynamic-resolution step, once a world frame), asked only when the
//                               Pip-Boy's count (+0xfb4) is not zero: 1 = do not force the ratios to 1.0
//   F4RHI_PipboyScaleStage(1)   start of Interface3D::Renderer::RenderPrepassesAndMenus (0x140ae8110) of a renderer whose
//                               screen has targets of its own (omsize 0: targets 60 / 61): with the Pip-Boy open under a
//                               render scale the ratios become 1 and "use the dynamic viewport" is cleared
//   F4RHI_PipboyScaleStage(2)   end of that function: put back
//
// Stages 1 and 2 write the dynamic screen triangle's texture coordinates again when the DLL changed the ratios
// (ImageSpaceManager::UpdateDynamicGeometry), as include\f4rhi_dlss_hdr.h does.
// Without the DLL, without the export or with the switch off every stage returns 0 and the game does what it did.
//
// Same pattern as f4rhi_dlss_hdr.h: static (a copy and a cached pointer per including file). A file that includes this
// needs "__imp_GetModuleHandleA" and "__imp_GetProcAddress" in the symbols of its build/units/*.json entry
// (0x142c173c0 and 0x142c17498). The game's own objects are named by their addresses, which the build resolves.
#ifndef F4RHI_MENU_SCALE_H
#define F4RHI_MENU_SCALE_H

extern "C" {
extern void* (__stdcall* __imp_GetModuleHandleA)(const char*);
extern void* (__stdcall* __imp_GetProcAddress)(void*, const char*);
}

namespace f4rhi_ms {
extern char DAT_14384fd30;       // BSGraphics::RenderTargetManager
extern void* DAT_1467220e8;      // ImageSpaceManager*
void FUN_1427da9b0(void* apImageSpaceManager);   // ImageSpaceManager::UpdateDynamicGeometry
}

static int F4RHI_PipboyScaleStage(int aiStage)
{
    typedef int __cdecl PipboyScale_t(int stage, void* renderTargetManager);
    static PipboyScale_t* s_pPipboyScale = 0;
    static bool s_bLooked = false;
    if (!s_bLooked)
    {
        // the renderer has loaded the DLL long before the first world frame
        if (void* hrhi = __imp_GetModuleHandleA("f4rhi.dll"))
            s_pPipboyScale = reinterpret_cast<PipboyScale_t*>(__imp_GetProcAddress(hrhi, "F4RHI_PipboyScale"));
        s_bLooked = true;
    }
    if (!s_pPipboyScale)
        return 0;
    const int iResult = s_pPipboyScale(aiStage, &f4rhi_ms::DAT_14384fd30);
    if (iResult && aiStage != 0 && f4rhi_ms::DAT_1467220e8)
        f4rhi_ms::FUN_1427da9b0(f4rhi_ms::DAT_1467220e8);
    return iResult;
}

#endif

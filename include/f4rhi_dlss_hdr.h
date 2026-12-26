// F4RHI: DLSS before the image-space effects (docs/port/dlss_hdr.md).
//
// f4rhi.dll exports `int __cdecl F4RHI_DlssHdr(int stage, void* rendererData, void* renderTargetManager, float* offsets)`.
// With F4RHI_DLSS_HDR=1 it upscales the linear scene colour (render target 1) in place at stage 0 and holds the engine's
// dynamic-resolution ratios at 1 between stages 1 and 2, so that everything drawn between them works on the whole target.
// Without the DLL, without the export or with the switch off every stage returns 0 and the game does what it did.
//
//   F4RHI_DlssHdrStage(0)   end of DrawWorld::Render_PreUI (0x142857480): the scene colour is complete
//   F4RHI_DlssHdrStage(1)   before image-space effects read target 1: DrawWorld::Imagespace (0x142857110) and the pause
//                           menu's blur in Main::DrawGamePause (0x140d3e270)
//   F4RHI_DlssHdrStage(2)   after them
//
// Stages 1 and 2 also write the dynamic screen triangle's texture coordinates again when the DLL changed the ratios
// (ImageSpaceManager::UpdateDynamicGeometry, the call Render_PreUI makes once a frame), because effects that take that
// triangle read the ratios through it.
//
// Same pattern as f4rhi_mv.h: static (a copy and a cached pointer per including file). A file that includes this needs
// "__imp_GetModuleHandleA" and "__imp_GetProcAddress" in the symbols of its build/units/*.json entry (0x142c173c0 and
// 0x142c17498). The game's own objects are named by their addresses, which the build resolves.
#ifndef F4RHI_DLSS_HDR_H
#define F4RHI_DLSS_HDR_H

extern "C" {
extern void* (__stdcall* __imp_GetModuleHandleA)(const char*);
extern void* (__stdcall* __imp_GetProcAddress)(void*, const char*);
}

namespace f4rhi_hdr {
extern void* DAT_14609bf80;      // BSGraphics::RendererData*
extern char DAT_14384fd30;       // BSGraphics::RenderTargetManager
extern float DAT_146541ef4;      // BSGraphics::State fOffsetX, followed by fOffsetY (0x146541ef8)
extern void* DAT_1467220e8;      // ImageSpaceManager*
void FUN_1427da9b0(void* apImageSpaceManager);   // ImageSpaceManager::UpdateDynamicGeometry
}

static int F4RHI_DlssHdrStage(int aiStage)
{
    typedef int __cdecl DlssHdr_t(int stage, void* rendererData, void* renderTargetManager, float* offsets);
    static DlssHdr_t* s_pDlssHdr = 0;
    static bool s_bLooked = false;
    if (!s_bLooked)
    {
        // the renderer has loaded the DLL long before the first world frame
        if (void* hrhi = __imp_GetModuleHandleA("f4rhi.dll"))
            s_pDlssHdr = reinterpret_cast<DlssHdr_t*>(__imp_GetProcAddress(hrhi, "F4RHI_DlssHdr"));
        s_bLooked = true;
    }
    if (!s_pDlssHdr)
        return 0;
    const int iResult = s_pDlssHdr(aiStage, f4rhi_hdr::DAT_14609bf80, &f4rhi_hdr::DAT_14384fd30, &f4rhi_hdr::DAT_146541ef4);
    if (iResult && aiStage != 0 && f4rhi_hdr::DAT_1467220e8)
        f4rhi_hdr::FUN_1427da9b0(f4rhi_hdr::DAT_1467220e8);
    return iResult;
}

#endif

#include "f4_common.h"

class BSFaceGenManager;
class BSInputDeviceManager;
class BSInputEventQueue;
class BSInputEventReceiver;
class BSSystemUtility;
class GameUIModel;
class LoadingMenu;
class PipboyCompanionService;
class PipboyInventoryData;
class UI;
namespace BSGraphics {
class Context;
class Renderer;
}
namespace JobListManager {
class ServingThread;
}
namespace BSSystemFileStreamer { void EnableBulkLoading(bool); }
namespace BSMusicManager { void Update(); }
namespace BSGraphics {
class Renderer {
public:
    void Begin(unsigned int);
    void End();
    void SetContext(::BSGraphics::Context *);
};
}
namespace JobListManager {
class ServingThread {
private:
    void DisplayLoadingScreen();
};
}
class BSFaceGenManager {
public:
    void UpdatePendingCustomizationTextures();
};
class BSInputDeviceManager {
public:
    void PollInputDevices(float);
};
class BSInputEventQueue {
public:
    void StartInputProcessing(::BSInputEventReceiver &);
};
class BSSystemUtility {
public:
    static ::BSSystemUtility & QInstance();
    bool GetUserSignedIn() const;
};
class GameUIModel {
public:
    void UpdateSaveLoadMessage();
};
class LoadingMenu {
public:
    static void Render();
};
class PipboyCompanionService {
public:
    static void Update();
    void SendDataUpdate();
};
class PipboyInventoryData {
public:
    void RepopulateItemCards(bool);
};
class UI {
public:
    void ProcessMessages();
    void AdvanceMenus();
};

extern uint8_t * DAT_1458d0880;
extern uint8_t * DAT_1458d0898;
extern uint8_t * DAT_1458d0ad8;
extern int64_t DAT_1458d0af0;
extern uint8_t * DAT_145a5f668;
extern uint8_t * DAT_145a5fa60;
extern uint8_t * DAT_145a5fe10;
extern uint8_t * DAT_145a62f40;
extern uint8_t * DAT_145a67210;
extern float DAT_145b5b6d4;
extern uint8_t DAT_1461e0900;
extern __declspec(thread) uint32_t DAT_146a8c9c0;

uint8_t FUN_141d0b390(uint8_t *);
uint8_t FUN_141d0b3b0(uint8_t *);

uint8_t FUN_14292c6c0(uint8_t *);

// F4RHI: the loading screen is drawn and presented by this thread with the renderer lock held, and it takes the lock again
// at once, so loading work on other threads that needs the lock waits on presents. Bits 8 to 15 of F4RHI_FrameTimeFlags
// (f4rhi.dll) are a number of milliseconds to sleep after each loading-screen frame with the lock released; 0, no DLL or
// no such export: no sleep, as before. The bits come from the switch F4RHI_FRAMETIME; the play configuration asks for
// 8 ms. See docs/port/CHANGES.md 3.12; dev notes frame_time.md. (The function returns the pacing bits, 0xff40.)
extern "C" __declspec(dllimport) void* __stdcall GetModuleHandleA(const char*);
extern "C" __declspec(dllimport) void* __stdcall GetProcAddress(void*, const char*);
extern "C" __declspec(dllimport) void __stdcall Sleep(unsigned long);
typedef unsigned int __cdecl F4RHI_FrameTimeFlags_t(void);
static unsigned int F4RHI_LoadingScreenYield()
{
    static F4RHI_FrameTimeFlags_t* s_pFlags = 0;
    static bool s_bLooked = false;
    if (!s_bLooked)
    {
        if (void* hrhi = GetModuleHandleA("f4rhi.dll"))
            s_pFlags = reinterpret_cast<F4RHI_FrameTimeFlags_t*>(GetProcAddress(hrhi, "F4RHI_FrameTimeFlags"));
        s_bLooked = true;
    }
    return s_pFlags ? s_pFlags() & 0xff40 : 0;
}

// F4RHI: with bit 6 (0x40) the loading screen runs at a fixed rate instead: bits 8 to 15 are its frame interval in
// milliseconds (0: 16), and after each frame this thread sleeps, lock released, for what is left of the interval, and
// for at least half of it. So the loading screen draws at most 1000/interval times a second whatever the present costs,
// and the renderer lock is free for at least half of the time even when the present waits for the display.
extern "C" __declspec(dllimport) int __stdcall QueryPerformanceCounter(long long* count);
extern long long DAT_145b5b6b0;   // performance counter ticks a second
static unsigned int F4RHI_LoadingScreenWait(unsigned int flags, long long frameStart)
{
    unsigned int ms = (flags >> 8) & 0xff;
    if (!(flags & 0x40))
        return ms;
    if (!ms)
        ms = 16;
    long long now = 0;
    QueryPerformanceCounter(&now);
    long long spent = DAT_145b5b6b0 > 0 ? (now - frameStart) * 1000 / DAT_145b5b6b0 : 0;
    if (spent < 0)
        spent = 0;
    unsigned int least = (ms + 1) / 2;
    return spent >= (long long)(ms - least) ? least : ms - (unsigned int)spent;
}

// F4RHI: the loading screen at the output size while the world renders below it (F4RHI_LOADSCALE, f4rhi.dll,
// rhi\dlss\load_scale.inl). With DLSS upscaling the DLL holds the engine's dynamic-resolution ratios under 1; a world
// frame is scaled up inside DrawWorld, a loading screen is not, and was drawn into the top-left part of the back buffer.
// Stage 1, before LoadingMenu::Render: the DLL makes the ratios 1 and clears "use the dynamic viewport"; stage 2, after
// it and before the present: it puts them back. When a stage changed the ratios the dynamic screen triangle's texture
// coordinates are written again (ImageSpaceManager::UpdateDynamicGeometry, which reads the ratios), as
// include\f4rhi_dlss_hdr.h does for its stages. No DLL, no such export or the switch off: the stages answer 0 and
// nothing changes. Called with the renderer lock held, on this thread only.
namespace f4rhi_ls {
extern char DAT_14384fd30;       // BSGraphics::RenderTargetManager
extern void* DAT_1467220e8;      // ImageSpaceManager*
void FUN_1427da9b0(void* apImageSpaceManager);   // ImageSpaceManager::UpdateDynamicGeometry
}
typedef int __cdecl F4RHI_LoadScale_t(int stage, void* renderTargetManager);
static void F4RHI_LoadScaleStage(int aiStage)
{
    static F4RHI_LoadScale_t* s_pLoadScale = 0;
    static bool s_bLooked = false;
    if (!s_bLooked)
    {
        if (void* hrhi = GetModuleHandleA("f4rhi.dll"))
            s_pLoadScale = reinterpret_cast<F4RHI_LoadScale_t*>(GetProcAddress(hrhi, "F4RHI_LoadScale"));
        s_bLooked = true;
    }
    if (!s_pLoadScale)
        return;
    if (s_pLoadScale(aiStage, &f4rhi_ls::DAT_14384fd30) && f4rhi_ls::DAT_1467220e8)
        f4rhi_ls::FUN_1427da9b0(f4rhi_ls::DAT_1467220e8);
}

class MemoryContextScope {
public:
    MemoryContextScope(uint32_t auiContext) : uiPrevious(DAT_146a8c9c0) { DAT_146a8c9c0 = auiContext; }
    ~MemoryContextScope() { DAT_146a8c9c0 = uiPrevious; }
    uint32_t uiPrevious;
};
// src: PC_PDB_2019 0x140cbfe30
void JobListManager::ServingThread::DisplayLoadingScreen()
{
    uint8_t *self = (uint8_t *)this;
    int v2;
    bool v4;
    uint8_t *v5;

    MemoryContextScope ctx0(0x45);
    ::BSSystemFileStreamer::EnableBulkLoading(true);
    v2 = *(int *)(self + 0x68);
    while ((v2 == 2 && (v5 = ((uint8_t *)&(::BSSystemUtility::QInstance())), v5[0xbd] == (uint8_t)0x0))) {
        // F4RHI: the loading-screen pacing asked for by f4rhi.dll (F4RHI_LoadingScreenYield above); 0 without the DLL,
        // and the loop is then the original
        const unsigned int uiPacing = F4RHI_LoadingScreenYield();
        long long iFrameStart = 0;
        if (uiPacing & 0x40)
            QueryPerformanceCounter(&iFrameStart);
        v5 = ((uint8_t *)&(::BSSystemUtility::QInstance()));
        FUN_14292c6c0(v5);
        v5 = ((uint8_t *)&(::BSSystemUtility::QInstance()));
        if (((v5[0xe4] == (uint8_t)0x0) || (v4 = ((::BSSystemUtility *)(v5))->GetUserSignedIn(), v4)) && (::PipboyCompanionService::Update(), DAT_145a5fe10 != (uint8_t *)0x0)) {
            ((::PipboyCompanionService *)(DAT_145a5fe10))->SendDataUpdate();
        }
        ((::GameUIModel *)(DAT_145a62f40))->UpdateSaveLoadMessage();
        ((::BSInputEventQueue *)(DAT_145a5fa60))->StartInputProcessing(*(::BSInputEventReceiver *)(DAT_1458d0ad8));
        ((::BSInputEventQueue *)(DAT_145a5fa60))->StartInputProcessing(*(::BSInputEventReceiver *)(DAT_145a67210));
        ((::BSInputEventQueue *)(DAT_145a5fa60))->StartInputProcessing(*(::BSInputEventReceiver *)(DAT_1458d0898));
        ((::PipboyInventoryData *)((uint8_t *)(DAT_1458d0af0 + 0x358)))->RepopulateItemCards(true);
        ((::UI *)((uint8_t *)DAT_1458d0898))->ProcessMessages();
        ((::UI *)((uint8_t *)DAT_1458d0898))->AdvanceMenus();
        FUN_141d0b390(&DAT_1461e0900);
        ((::BSGraphics::Renderer *)((uint8_t *)&DAT_1461e0900))->Begin(0);
        ((::BSGraphics::Renderer *)((uint8_t *)&DAT_1461e0900))->SetContext((::BSGraphics::Context *)((uint8_t *)0x0));
        F4RHI_LoadScaleStage(1);   // F4RHI
        ::LoadingMenu::Render();
        F4RHI_LoadScaleStage(2);   // F4RHI
        if (DAT_1458d0880 != (uint8_t *)0x0) {
            FUN_141d0b3b0(&DAT_1461e0900);
            ((::BSFaceGenManager *)(DAT_1458d0880))->UpdatePendingCustomizationTextures();
            FUN_141d0b390(&DAT_1461e0900);
        }
        ((::BSGraphics::Renderer *)((uint8_t *)&DAT_1461e0900))->End();
        FUN_141d0b3b0(&DAT_1461e0900);
        // F4RHI: the renderer lock was released by the call above; sleep here so that loading threads get it
        if (unsigned int uiYield = F4RHI_LoadingScreenWait(uiPacing, iFrameStart))
            Sleep(uiYield);
        ::BSMusicManager::Update();
        ((::BSInputDeviceManager *)(DAT_145a5f668))->PollInputDevices(DAT_145b5b6d4);
        v2 = *(int *)(self + 0x68);
    }
    ::BSSystemFileStreamer::EnableBulkLoading(false);
    return;
}

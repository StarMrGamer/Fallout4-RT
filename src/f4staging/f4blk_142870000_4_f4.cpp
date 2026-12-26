// src/f4staging/f4blk_142870000_4_f4.cpp: Fallout 4 staging unit (functions of one address window and flag set, until the unit map moves them
// into their original files: standards Q8).
#include "f4_common.h"
#include "Setting.h"

// @f4 0x142874940
namespace f4m_142874940 {
// Gamebryo's NiTArray (vtable, base, max, size, used count, grow-by).  src: PC_PDB_2019 (class name)
template <class T>
class NiTPrimitiveArray {
public:
    virtual ~NiTPrimitiveArray();

    T GetAt(unsigned int uiIndex) const { return m_pBase[uiIndex]; }

    T* m_pBase;
    unsigned short m_usMaxSize;
    unsigned short m_usSize;
    unsigned short m_usESize;
    unsigned short m_usGrowBy;
};

// The Direct3D 11 interfaces this unit calls through (vtable order of d3d11.h).
struct IUnknown {
    virtual long QueryInterface(const void* riid, void** ppvObject) = 0;
    virtual unsigned long AddRef() = 0;
    virtual unsigned long Release() = 0;
};

struct ID3D11Resource : IUnknown {
};

struct ID3D11View : IUnknown {
    virtual void GetDevice(void** ppDevice) = 0;
    virtual long GetPrivateData(const void* guid, unsigned int* pDataSize, void* pData) = 0;
    virtual long SetPrivateData(const void* guid, unsigned int DataSize, const void* pData) = 0;
    virtual long SetPrivateDataInterface(const void* guid, const IUnknown* pData) = 0;
    virtual void GetResource(ID3D11Resource** ppResource) = 0;
};

// NVAPI (nvapi.h declarations, only what this unit uses)
struct NVDX_ObjectHandle__;
typedef NVDX_ObjectHandle__* NVDX_ObjectHandle;

struct NV_GET_CURRENT_SLI_STATE {
    unsigned int version;
    unsigned int maxNumAFRGroups;
    unsigned int numAFRGroups;
    unsigned int currentAFRIndex;
    unsigned int nextFrameAFRIndex;
    unsigned int previousFrameAFRIndex;
    unsigned int bIsCurAFRGroupNew;
};

extern "C" {
int NvAPI_D3D_GetCurrentSLIState(IUnknown* pDevice, NV_GET_CURRENT_SLI_STATE* pSliState);
int NvAPI_D3D_GetObjectHandleForResource(IUnknown* pDevice, IUnknown* pResource, NVDX_ObjectHandle* pHandle);
int NvAPI_D3D_BeginResourceRendering(IUnknown* pDeviceOrContext, NVDX_ObjectHandle obj, unsigned int Flags);
int NvAPI_D3D_EndResourceRendering(IUnknown* pDeviceOrContext, NVDX_ObjectHandle obj, unsigned int Flags);
}

namespace BSGraphics {
    // A depth-stencil target's platform objects (48 bytes).  Reasoned layout.
    struct DepthStencilTarget {
        ID3D11View* pView;
        uint8_t unk08[0x30 - 0x08];
    };

    // src: PC_PDB_2019 (class name)
    class RenderTargetManager;
}

extern BSGraphics::RenderTargetManager DAT_14384fd30;   // the render-target manager
// RenderTargetManager::GetPlatformTargetFromDepthStencilTarget (bound in the shared symbol map)
uint32_t FUN_141d33110(BSGraphics::RenderTargetManager* apManager, uint32_t auiTarget);
extern BSGraphics::DepthStencilTarget DAT_1461e1378[];  // the renderer's depth-stencil targets
extern IUnknown* DAT_1461e0958;                         // the D3D device
extern bool DAT_1461e2ec8;                              // NVIDIA SLI is available
extern uint32_t DAT_146732944;                               // anti-aliasing mode
extern bool DAT_1438c9bc0;                              // reset the temporal history this frame
extern uint32_t DAT_146541efc;                               // temporal frame parity

class BSTriShape;

// src: PC_PDB_2019 (class name)
class ImageSpaceTexture;

// An ImageSpaceTexture target getter (bound in the shared symbol map)
uint32_t FUN_1428cda60(ImageSpaceTexture* texture);

// src: PC_PDB_2019 (class name)
class ImageSpaceEffectParam {
public:
    virtual ~ImageSpaceEffectParam();
};

// src: PC_PDB_2019 (class name)
class ImageSpaceShaderParam : public ImageSpaceEffectParam {
};

// src: PC_PDB_2019 (class name).  Virtual slot names past Render are reasoned.
class ImageSpaceEffect {
public:
    virtual ~ImageSpaceEffect();
    virtual void Render(BSTriShape* apGeometry, ImageSpaceEffectParam* apParam);
    virtual void Setup(void* apManager, ImageSpaceEffectParam* apParam);
    virtual void Shutdown();
    virtual void Unk04();
    virtual void BorrowTextures(ImageSpaceEffectParam* apParam);
    virtual void ReturnTextures();
    virtual void Unk07();
    virtual void Unk08();
    virtual void SetRenderStates(ImageSpaceEffectParam* apParam);
    virtual void SetShaderParam(ImageSpaceShaderParam* apParam);
    virtual void RestoreShaderParam(ImageSpaceShaderParam* apParam);

    void AcquireRenderTargets();
    void ReleaseRenderTargets();
    void ApplyEffectTextures(int aiIndex);

    uint8_t unk08[0x10 - 0x08];
    NiTPrimitiveArray<ImageSpaceEffect*> kEffects;
    NiTPrimitiveArray<ImageSpaceShaderParam*> kEffectParams;
    NiTPrimitiveArray<ImageSpaceTexture*> kTextures;
    uint8_t unk58[0x88 - 0x58];
    NiTPrimitiveArray<uint32_t*> kEffectInputs;      // per pass: the texture indices it reads
    uint8_t unkA0[0xb0 - 0xa0];
};

// src: PC_PDB_2019 (class layout)
class ImageSpaceEffectTemporalAA : public ImageSpaceEffect {
public:
    virtual void Render(BSTriShape* apGeometry, ImageSpaceEffectParam* apParam);

    float PreviousInvTexSizeX;
    float PreviousInvTexSizeY;
    float PreviousDynamicWidthRatio;
    float PreviousDynamicHeightRatio;
};

// Files this thread's allocations under a memory context until the end of the scope.
class ScopedMemoryContext {
public:
    explicit ScopedMemoryContext(uint32_t auiContext) : uiPrevious(DAT_146a8c9c0) { DAT_146a8c9c0 = auiContext; }
    ~ScopedMemoryContext() { DAT_146a8c9c0 = uiPrevious; }

private:
    uint32_t uiPrevious;
};

// F4RHI: DLSS in place of this pass. The bridge DLL (rhi\f4rhi.cpp, F4RHI_DlssGame) gets the effect's source and destination
// target ids and the frame's jitter; it is called after the game's own pass and writes over the destination (switch
// F4RHI_DLSS; the play configuration's value is `quality`). The game's temporal anti-aliasing is the one pass that has
// the frame's colour, depth, motion and jitter together. Without the DLL, without the export or with the switch off
// the game's own output stands.
extern "C" __declspec(dllimport) void* __stdcall GetModuleHandleA(const char*);
extern "C" __declspec(dllimport) void* __stdcall GetProcAddress(void*, const char*);
extern void* DAT_14609bf80;   // BSGraphics::RendererData*
extern float DAT_146541ef4;   // BSGraphics::State fOffsetX
extern float DAT_146541ef8;   // BSGraphics::State fOffsetY
typedef int __cdecl F4RHI_DlssGame_t(void* rendererData, void* renderTargetManager, unsigned sourceId, unsigned destId, float offsetX, float offsetY);
static int F4RHI_DlssGame(unsigned sourceId, unsigned destId)
{
    static F4RHI_DlssGame_t* s_pDlss = 0;
    static bool s_bLooked = false;
    if (!s_bLooked)
    {
        if (void* hrhi = GetModuleHandleA("f4rhi.dll"))
            s_pDlss = reinterpret_cast<F4RHI_DlssGame_t*>(GetProcAddress(hrhi, "F4RHI_DlssGame"));
        s_bLooked = true;
    }
    return s_pDlss ? s_pDlss(DAT_14609bf80, &DAT_14384fd30, sourceId, destId, DAT_146541ef4, DAT_146541ef8) : 0;
}
// src: PC_PDB_2019 0x142874940
void ImageSpaceEffectTemporalAA::Render(BSTriShape* apGeometry, ImageSpaceEffectParam* apParam)
{
    {
    ScopedMemoryContext context(31);

    BorrowTextures(apParam);
    AcquireRenderTargets();
    // F4RHI: the game's own pass still runs (its state changes are what the next passes expect); DLSS then replaces its output
    const unsigned f4rhiSource = FUN_1428cda60(kTextures.GetAt(1)), f4rhiDest = FUN_1428cda60(kTextures.GetAt(0));

    // Each anti-aliasing mode has its own pair of passes; a history reset uses the last pair.
    uint32_t uiTechnique;
    switch (DAT_146732944) {
    case 0:
        uiTechnique = 0;
        break;
    case 1:
        uiTechnique = 2;
        break;
    case 2:
        uiTechnique = 2;
        break;
    case 3:
    case 4:
        uiTechnique = 4;
        break;
    default:
        uiTechnique = 0;
        break;
    }
    if (DAT_1438c9bc0 == true) {
        uiTechnique = 4;
    }
    const uint32_t uiPass = DAT_146541efc + uiTechnique;

    ApplyEffectTextures(uiPass);
    SetRenderStates(apParam);
    ImageSpaceShaderParam* param = kEffectParams.m_pBase[uiPass];
    SetShaderParam(param);
    ImageSpaceEffect* shader = kEffects.m_pBase[uiPass];

    // Under SLI, tell the driver the depth target is rendered this frame.
    NVDX_ObjectHandle hDepth = nullptr;
    ID3D11Resource* pDepthResource = nullptr;
    if (DAT_1461e2ec8) {
        NV_GET_CURRENT_SLI_STATE sliState;
        sliState.version = 0x1001c;
        NvAPI_D3D_GetCurrentSLIState(DAT_1461e0958, &sliState);
        if (sliState.numAFRGroups > 1) {
            const uint32_t uiTarget = FUN_1428cda60(kTextures.GetAt(*kEffectInputs.GetAt(uiPass)));
            const uint32_t uiPlatform = FUN_141d33110(&DAT_14384fd30, uiTarget);
            DAT_1461e1378[uiPlatform].pView->GetResource(&pDepthResource);
            NvAPI_D3D_GetObjectHandleForResource(DAT_1461e0958, pDepthResource, &hDepth);
            NvAPI_D3D_BeginResourceRendering(DAT_1461e0958, hDepth, 1);
        }
    }

    shader->Render(apGeometry, param);

    if (hDepth) {
        NvAPI_D3D_EndResourceRendering(DAT_1461e0958, hDepth, 0);
        pDepthResource->Release();
    }

    RestoreShaderParam(param);
    ReleaseRenderTargets();
    ReturnTextures();
    F4RHI_DlssGame(f4rhiSource, f4rhiDest);   // F4RHI: see above; nothing without f4rhi.dll

    }
    DAT_1438c9bc0 = false;
}
}   // namespace f4m_142874940

// @f4 0x142874c80
namespace f4m_142874c80 {
// src: PC_PDB_2019 0x142874c80
// ImageSpaceEffectBokehDepthOfField::ImageSpaceEffectBokehDepthOfField: four texture slots and five options.

template <class T>
class NiTMallocInterface
{
public:
    static T* Allocate(unsigned int uiNumElements);
};

template <class T, class TAlloc>
class NiTArray
{
public:
    NiTArray(unsigned int uiMaxSize = 0, unsigned int uiGrowBy = 1)
    {
        m_usMaxSize = (unsigned short)uiMaxSize;
        m_usGrowBy = (unsigned short)uiGrowBy;
        m_usSize = 0;
        m_usESize = 0;
        if (m_usMaxSize > 0)
            m_pBase = TAlloc::Allocate(m_usMaxSize);
        else
            m_pBase = 0;
    }
    virtual ~NiTArray();

    void SetSize(unsigned int uiMaxSize);

    T* m_pBase;
    unsigned short m_usMaxSize;
    unsigned short m_usSize;
    unsigned short m_usESize;
    unsigned short m_usGrowBy;
};

template <class T>
class NiTPrimitiveArray : public NiTArray<T, NiTMallocInterface<T> >
{
public:
    NiTPrimitiveArray(unsigned int uiMaxSize = 0, unsigned int uiGrowBy = 1)
        : NiTArray<T, NiTMallocInterface<T> >(uiMaxSize, uiGrowBy)
    {
    }
};

class ImageSpaceTexture;

class ImageSpaceEffect
{
public:
    ImageSpaceEffect();
    virtual ~ImageSpaceEffect();

    char pad08[0x38];
    NiTArray<ImageSpaceTexture*, NiTMallocInterface<ImageSpaceTexture*> > m_kTextures;
    char pad58[0xb0 - 0x58];
};

class ImageSpaceEffectOption : public ImageSpaceEffect
{
public:
    NiTPrimitiveArray<bool> m_kOptions;
};

class ImageSpaceEffectBokehDepthOfField : public ImageSpaceEffectOption
{
public:
    ImageSpaceEffectBokehDepthOfField();
    virtual ~ImageSpaceEffectBokehDepthOfField();
};

ImageSpaceEffectBokehDepthOfField::ImageSpaceEffectBokehDepthOfField()
{
    m_kTextures.SetSize(4);
    m_kOptions.SetSize(5);
}
}   // namespace f4m_142874c80

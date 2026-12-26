// src/f4staging/f4blk_141bb0000_0_f4.cpp: Fallout 4 staging unit (functions of one address window and flag set, until the unit map moves them
// into their original files: standards Q8).
#include "f4_common.h"
#include <intrin.h>

// @f4 0x141bb0ca0
namespace f4m_141bb0ca0 {
class NiRefObject
{
public:
    virtual ~NiRefObject();
    virtual void DeleteThis();

    void DecRefCount()
    {
        long lCount = _InterlockedDecrement(&m_uiRefCount);
        CheckDelete(lCount);
    }

    void CheckDelete(const long& lCount)
    {
        if (lCount == 0)
            DeleteThis();
    }

    volatile long m_uiRefCount;
};

template <class T>
class NiPointer
{
public:
    ~NiPointer()
    {
        if (m_pObject)
            m_pObject->DecRefCount();
    }

    T* m_pObject;
};

class NiAVObject : public NiRefObject
{
public:
    virtual ~NiAVObject();

    char avObjectState[0x110];
};

class NiProperty : public NiRefObject
{
};

class BSGeometry : public NiAVObject
{
public:
    virtual ~BSGeometry();

    float kModelBound[4];
    NiPointer<NiProperty> spProperties[2];
    NiPointer<NiRefObject> spSkinInstance;
};

// F4RHI: the bridge DLL's caster feed hears of every geometry made and destroyed (export F4RHI_GeometryLife, switch
// F4RHI_CASTERS, on in the play configuration; docs/port/CHANGES.md 3.3; dev notes main_thread_cost.md section 9.11), so
// that its ray tracing scene knows shadow casters no view has registered. The export is looked for now and then until the
// DLL is there (geometry is made before the renderer loads it), then no more; without the DLL, with a DLL without the
// export, or with the switch off, nothing happens and the constructors and the destructor are the original ones.
extern "C" __declspec(dllimport) void* __stdcall GetModuleHandleA(const char*);
extern "C" __declspec(dllimport) void* __stdcall GetProcAddress(void*, const char*);
typedef void __cdecl F4RHI_GeometryLife_t(void* geometry, int born);
static void F4RHI_GeometryLife(void* geometry, int born)
{
    static F4RHI_GeometryLife_t* volatile s_pLife = 0;
    static volatile long s_lTries = 0;
    F4RHI_GeometryLife_t* pLife = s_pLife;
    if (!pLife)
    {
        long lTries = s_lTries;
        if (lTries < 0)
            return;
        s_lTries = lTries < 0x100000 ? lTries + 1 : -1;
        if (lTries & 0xff)
            return;
        void* hrhi = GetModuleHandleA("f4rhi.dll");
        if (!hrhi)
            return;
        pLife = reinterpret_cast<F4RHI_GeometryLife_t*>(GetProcAddress(hrhi, "F4RHI_GeometryLife"));
        if (!pLife)
        {
            s_lTries = -1;
            return;
        }
        s_pLife = pLife;
    }
    pLife(geometry, born);
}
// src: PC_PDB_2019 0x141bb0ca0
BSGeometry::~BSGeometry()
{
    F4RHI_GeometryLife(this, 0);   // F4RHI: destroyed (see above)
}
}   // namespace f4m_141bb0ca0

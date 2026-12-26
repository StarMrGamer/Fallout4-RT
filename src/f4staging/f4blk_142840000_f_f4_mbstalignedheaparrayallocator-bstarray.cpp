// src/f4staging/f4blk_142840000_f_f4_mbstalignedheaparrayallocator-bstarray.cpp: Fallout 4 staging unit (functions of one address window and flag set, until the unit map moves them
// into their original files: standards Q8).
#define BSTALIGNEDHEAPARRAYALLOCATOR_SPECIAL_MEMBERS
#define BSTARRAY_SPECIAL_MEMBERS
#include "f4_common.h"
#include "BSTAlignedHeapArrayAllocator_16.h"
#include "BSTArray_inst.h"
#include "NiPointer.h"
#include "NiPoint3.h"

// @f4 0x14284f350
#pragma push_macro("BSTALIGNEDHEAPARRAYALLOCATOR_SPECIAL_MEMBERS")
#pragma push_macro("BSTARRAY_SPECIAL_MEMBERS")
namespace f4m_14284f350 {
#define BSTARRAY_SPECIAL_MEMBERS
#define BSTALIGNEDHEAPARRAYALLOCATOR_SPECIAL_MEMBERS

class NiCamera;
class NiAccumulator;
class NiBound {
public:
    NiPoint3 center;
    float radius;
};
class NiFrustumPlanes;
class BSCompoundFrustum {
public:
    void PrethreadOpList();
};
class BSShaderAccumulator;
class BSCullingProcess;
class ShadowSceneNode;
class NiNode;
class NiAVObject;

struct NiAVObjectVirtuals {
    void *slots0[4];
    NiNode *(*IsNode)(NiAVObject *);
    void *slots1[1];
    void *(*IsSwitchNode)(NiAVObject *);
};
class NiAVObject {
public:
    NiAVObjectVirtuals *pVirtuals;
    char objectData[0xa8];
    NiBound WorldBound;
    char properties[0x48];
    unsigned __int64 uiFlags;
    NiNode *IsNode() { return pVirtuals->IsNode(this); }
    void *IsSwitchNode() { return pVirtuals->IsSwitchNode(this); }
    bool QAppCulled() const { return (uiFlags & 1) != 0; }
    bool QFlag14() const { return ((uiFlags >> 14) & 1) != 0; }
    bool QCastsShadow() const { return !((uiFlags >> 40) & 1); }
    const NiBound &QWorldBound() const { return WorldBound; }
};
class NiNode : public NiAVObject {
public:
    char nodeData[0x18];
    NiAVObject **pChildren;
    unsigned short usCapacity;
    unsigned short usCount;
    unsigned short GetArrayCount() const { return usCount; }
    NiAVObject *GetAt(unsigned int auiIndex) const { return pChildren[auiIndex]; }
};

template <class T> struct BSTArrayIterator {
    T *pItem;
    BSTArrayIterator(T *apItem) : pItem(apItem) {}
    T &operator*() const { return *pItem; }
    T *operator->() const { return pItem; }
    BSTArrayIterator &operator++() {
        ++pItem;
        return *this;
    }
    bool operator!=(const BSTArrayIterator &arOther) const { return pItem != arOther.pItem; }
};

struct CullingQueueState {
    void *firstBlock;
    void **nextBlockLink;
    void *lastBlock;
    void *writeCursor;
    void *writeEnd;
    void *readCursor;
    unsigned count;
};
struct SmallRecordQueue : CullingQueueState {
    void FUN_14064ac70();
    ~SmallRecordQueue() { FUN_14064ac70(); }
};
struct LargeRecordQueue : CullingQueueState {
    void FUN_14064ad60();
    ~LargeRecordQueue() { FUN_14064ad60(); }
};
struct CullingBatch {
    LargeRecordQueue queue;
    void *current;
};
class BSCullingGroup {
public:
    unsigned char cullingData[0x60];
    SmallRecordQueue smallRecords;
    CullingBatch firstPrimary;
    CullingBatch secondPrimary;
    CullingBatch secondary;
    void *firstPending;
    void *lastPending;
    bool bState;
    bool bActive;
    bool bSkipShadow;
    void StartAdding(const NiCamera *apCamera);
    void SetCompoundFrustum(BSCompoundFrustum *apCompoundFrustum);
    void Add(NiAVObject *apObj, const NiBound &aBound, unsigned int aFlags);
    void Process(bool abFirstStageOnly);
    void AccumulatePasses(BSShaderAccumulator *apAccumulator) const;
    void Cleanup(bool abCleanP1, bool abCleanP2);
    ~BSCullingGroup() { Cleanup(true, true); }
};
typedef BSTArray<BSCullingGroup, BSTAlignedHeapArrayAllocator<16>::BSTAlignedHeapArrayAllocator_Allocator> GroupStorage;
extern void FUN_142859320(GroupStorage *self, unsigned int aiStartIndex, unsigned int aiCount);
struct CullingGroupArray : GroupStorage {
    typedef BSTArrayIterator<BSCullingGroup> iterator;
    iterator begin() {
        BSCullingGroup *pfirst = static_cast<BSCullingGroup *>(pBuffer);
        if (!size)
            pfirst = 0;
        return pfirst;
    }
    iterator end() {
        BSCullingGroup *plast;
        if (!size)
            plast = 0;
        else
            plast = static_cast<BSCullingGroup *>(pBuffer) + size;
        return plast;
    }
    void DestructItems(unsigned aiStartIndex, unsigned aiCount) {
        BSCullingGroup *pnext = static_cast<BSCullingGroup *>(pBuffer) + aiStartIndex;
        for (unsigned i = 0; i < aiCount; ++i, ++pnext)
            pnext->~BSCullingGroup();
    }
    void Clear() {
        if (pBuffer) {
            DestructItems(0, size);
            size = 0;
        }
    }
    unsigned AddDefault() {
        unsigned uiIndex = AddUninitialized(BSTAlignedHeapArrayAllocator<16>::AllocatorFunctor(this),
                                             iAllocSize, sizeof(BSCullingGroup));
        if (uiIndex != 0xffffffff)
            FUN_142859320(this, uiIndex, 1);
        return uiIndex;
    }
    BSCullingGroup &operator[](unsigned auiIndex) { return static_cast<BSCullingGroup *>(pBuffer)[auiIndex]; }
};

struct ObjectArray : BSTArray<NiAVObject *, BSTArrayHeapAllocator> {
    typedef BSTArrayIterator<NiAVObject *> iterator;
    bool empty() const { return !size; }
    iterator begin() {
        return empty() ? 0 : static_cast<NiAVObject **>(data);
    }
    iterator end() {
        return empty() ? 0 : static_cast<NiAVObject **>(data) + size;
    }
};
struct BSPortalGraph {
    char graphData[0x58];
    ObjectArray AlwaysRenderArray;
};
struct BSPortalGraphEntry {
    char entryData[0x10];
    BSPortalGraph *pPortalGraph;
    char entryData2[0x50];
    BSCompoundFrustum CompoundFrustum;
    BSCompoundFrustum *QCompoundFrustum() { return &CompoundFrustum; }
};
class BSCullingProcess {
public:
    void SetAccumulator(NiAccumulator *apAccumulator);
};
class BSGeometryListCullingProcess : public BSCullingProcess {
public:
    void ClearCollectedGeometry();
    char cullingData[0x18];
    const NiCamera *pCamera;
    char cullingData2[0x130];
    BSPortalGraphEntry *pPortalGraphEntry;
    char cullingData3[0x30];
    BSCompoundFrustum *pCompoundFrustum;
};

class FirstPersonAccumulator;
struct FirstPersonAccumulatorVirtuals {
    void *slots0[4];
    FirstPersonAccumulator *(*GetActive)(FirstPersonAccumulator *);
    void *slots1[40];
    void (*SetEnabled)(FirstPersonAccumulator *, bool);
};
class FirstPersonAccumulator {
public:
    FirstPersonAccumulatorVirtuals *pVirtuals;
    FirstPersonAccumulator *GetActive() { return pVirtuals->GetActive(this); }
    void SetEnabled(bool abEnabled) { pVirtuals->SetEnabled(this, abEnabled); }
};
class BSShaderAccumulator {
public:
    char accumulatorData[0x10];
    const NiCamera *pCamera;
};
struct CameraHolder {
    char holderData[0x18];
    const NiCamera *pCamera;
};
class ShadowSceneNode {
public:
    char nodeData[0x180];
    unsigned short usPreCulledCount;
    void PreOnVisible(BSCullingProcess &arCuller);
};
namespace BSGraphics {
class State {
public:
    void SetCameraData(const NiCamera *apCamera, bool aAddJitter, float aDepthNear, float aDepthFar);
};
}
typedef BSTArray<NiPointer<NiAVObject>, BSTArrayHeapAllocator> SceneArray;

namespace BSPreCulledObjects { bool QEnabled(); }
namespace DrawWorld {
    void Add1stPersonGeomToCuller();
    // The room and portal array reaches this call through its aligned storage base.
    void FUN_14284df50(BSCullingProcess *, BSCullingGroup &, BSCullingGroup &, BSCullingGroup &, GroupStorage &, bool);
}
namespace CullingJob {
    void BeginBatch();
    void AddGroupToBatch(BSCullingGroup *, bool, bool, BSShaderAccumulator *, const NiCamera *, const NiFrustumPlanes *);
}
class BSShaderUtil {
public:
    static void AccumulateSceneArray(NiCamera *, const SceneArray &, BSCullingProcess &, bool);
};
extern bool FUN_141ccb850();
// The two synchronization calls have distinct targets.
extern void FUN_141ccb880();
extern void FUN_141ccb8a0();

extern bool DAT_146721c19;
extern BSGeometryListCullingProcess *DAT_1467232d0;
extern BSGeometryListCullingProcess *DAT_1467232d8;
extern FirstPersonAccumulator *DAT_146723200;
extern BSShaderAccumulator *DAT_146723350;
extern BSShaderAccumulator *DAT_146723358;
extern NiCamera *DAT_146723240;
extern BSGraphics::State DAT_146541ef0;
extern const NiCamera *DAT_146721ae0;
extern CameraHolder *DAT_146723250;
extern ShadowSceneNode *DAT_146721b70;
extern BSCullingGroup DAT_1467233c0[4];
extern CullingGroupArray DAT_1467233a8;
extern void (*DAT_146723288)();
extern bool DAT_1438c9388;
extern SceneArray DAT_146723980;
extern SceneArray DAT_146723998;
extern SceneArray DAT_1467239b0;

static inline bool InRange(const NiNode *apNode, unsigned auiIndex) { return apNode && auiIndex < apNode->GetArrayCount(); }

// F4RHI: feedback occlusion culling (rhi\native\f4cull.h; docs/port/CHANGES.md 3.1; dev notes native_culling.md, "C3 as built"). Between
// BSCullingGroup::Process and AccumulatePasses the bridge DLL is shown every culler of the group (bounds, geometries and
// the 5 flag bytes an entry); it clears the "visible" byte of geometries it has proven hidden behind the last frames'
// depth, the passes are accumulated, and F4RHI_CullEnd sets the cleared bytes again: the sun's cascades and the other
// shadow lights go through the same culler arrays later in the frame and must not see the main view's answer.
// Without the DLL, without the exports, or with F4RHI_CULL off (the opening call answers 0) nothing here runs.
extern "C" __declspec(dllimport) void* __stdcall GetModuleHandleA(const char*);
extern "C" __declspec(dllimport) void* __stdcall GetProcAddress(void*, const char*);
struct F4CullBatch {   // rhi\native\f4cull.h
    unsigned view;
    unsigned count;
    const float *spheres;
    void *const *objects;
    unsigned char *flags;
    unsigned flagStride;
    unsigned first;
    const float *eye;
};
static_assert(sizeof(F4CullBatch) == 0x30, "F4CullBatch is shared with f4rhi.dll");
// One BSCuller as the queues hold it (src/f4global/f4g_141ccbdd0.cpp), and the pages of the two kinds of queue.
struct F4CullWork {
    unsigned char planes[0x60];
    float spheres[2048];
    void *objects[512];
    unsigned char flags[512 * 5];
    void *pCompoundFrustum;
    unsigned count;
    unsigned char mode[4];
};
static_assert(sizeof(F4CullWork) == 0x3a70, "BSCuller");
struct F4CullWorkPage {
    F4CullWork work;
    F4CullWorkPage *next;
};
struct F4CullGroupPage {
    unsigned char groups[16][0x40];   // 16 x { LargeRecordQueue, current }
    F4CullGroupPage *next;
};
typedef unsigned __cdecl F4RHI_CullBatch_t(const F4CullBatch *);
typedef void __cdecl F4RHI_CullEnd_t(void);
static F4RHI_CullBatch_t *s_pF4CullBatch = 0;
static F4RHI_CullEnd_t *s_pF4CullEnd = 0;

// Opens the frame with the world camera's position. True: the DLL takes this frame's cullers.
static bool F4RHI_CullOpen(const NiCamera *apCamera)
{
    static bool s_bLooked = false;
    if (!s_bLooked) {
        if (void *hrhi = GetModuleHandleA("f4rhi.dll")) {
            s_pF4CullBatch = reinterpret_cast<F4RHI_CullBatch_t *>(GetProcAddress(hrhi, "F4RHI_CullBatch"));
            s_pF4CullEnd = reinterpret_cast<F4RHI_CullEnd_t *>(GetProcAddress(hrhi, "F4RHI_CullEnd"));
        }
        s_bLooked = true;
    }
    if (!s_pF4CullBatch || !s_pF4CullEnd || !apCamera)
        return false;
    F4CullBatch batch = { 0, 0, 0, 0, 0, 5, 1, reinterpret_cast<const float *>(apCamera) + 0xa0 / 4 };   // NiAVObject world translation
    return s_pF4CullBatch(&batch) != 0;
}
// The cullers of one queue, walked as FUN_141ccebf0 walks them (one culler a page).
static unsigned F4RHI_CullQueue(const CullingQueueState &arQueue)
{
    F4CullWork *pwork = static_cast<F4CullWork *>(arQueue.readCursor);
    F4CullWork *pend = static_cast<F4CullWork *>(arQueue.writeEnd);
    F4CullWorkPage *ppage = static_cast<F4CullWorkPage *>(arQueue.firstBlock);
    F4CullWorkPage *plast = static_cast<F4CullWorkPage *>(arQueue.lastBlock);
    if (pwork == pend || !ppage)
        return 0;
    if (plast && pend >= &plast->work + 1 && plast->next)
        pend = &plast->next->work;
    unsigned hidden = 0;
    while (pwork != pend) {
        if (pwork->count && pwork->count <= 512) {
            F4CullBatch batch = { 0, pwork->count, pwork->spheres, pwork->objects, pwork->flags, 5, 0, 0 };
            hidden += s_pF4CullBatch(&batch);
        }
        ++pwork;
        if (pwork >= &ppage->work + 1) {
            ppage = ppage->next;
            if (!ppage)
                break;
            pwork = &ppage->work;
        }
    }
    return hidden;
}
// AccumulatePasses for a group of the world view, with the DLL's answer applied for its duration only. The three
// lists are the ones AccumulatePasses (0x141ccd520) reads: +0x118, +0xd8 and the sub-groups of +0x60 (16 a page).
static void F4RHI_CullAccumulate(BSCullingGroup &arGroup, BSShaderAccumulator *apAccumulator, bool abCull)
{
    unsigned hidden = 0;
    if (abCull) {
        hidden = F4RHI_CullQueue(arGroup.secondary.queue) + F4RHI_CullQueue(arGroup.secondPrimary.queue);
        const CullingQueueState &sub = arGroup.smallRecords;
        unsigned char *pitem = static_cast<unsigned char *>(sub.readCursor);
        unsigned char *pend = static_cast<unsigned char *>(sub.writeEnd);
        F4CullGroupPage *ppage = static_cast<F4CullGroupPage *>(sub.firstBlock);
        F4CullGroupPage *plast = static_cast<F4CullGroupPage *>(sub.lastBlock);
        if (pitem != pend && ppage) {
            if (plast && pend >= plast->groups[0] + sizeof(plast->groups) && plast->next)
                pend = plast->next->groups[0];
            while (pitem != pend) {
                hidden += F4RHI_CullQueue(*reinterpret_cast<const CullingQueueState *>(pitem));
                pitem += 0x40;
                if (pitem >= ppage->groups[0] + sizeof(ppage->groups)) {
                    ppage = ppage->next;
                    if (!ppage)
                        break;
                    pitem = ppage->groups[0];
                }
            }
        }
    }
    arGroup.AccumulatePasses(apAccumulator);
    if (hidden)
        s_pF4CullEnd();
}

namespace DrawWorld {
// src: PC_PDB_2019 0x14284f350
void MainAccum() {
    DAT_146721c19 = false;
    DAT_1467232d0->ClearCollectedGeometry();
    DAT_1467232d8->ClearCollectedGeometry();
    DAT_146723200->SetEnabled(true);
    BSPortalGraphEntry *pentry = DAT_1467232d0->pPortalGraphEntry;
    DAT_146723350->pCamera = DAT_146723240;
    DAT_146541ef0.SetCameraData(DAT_146723240, false, 0.0f, 1.0f);
    DAT_146721ae0 = DAT_146723240;
    DAT_146723250->pCamera = DAT_146723240;
    DAT_146721b70->PreOnVisible(*DAT_1467232d0);
    bool bpreCulled = BSPreCulledObjects::QEnabled() && DAT_146721b70->usPreCulledCount > 0;

    DAT_1467233c0[3].StartAdding(DAT_146723240);
    BSCompoundFrustum *pfrustum = pentry->QCompoundFrustum();
    DAT_1467233c0[3].bActive = true;
    DAT_1467233c0[3].SetCompoundFrustum(pfrustum);
    DAT_1467233c0[0].StartAdding(DAT_146723240);
    DAT_1467233c0[0].bActive = true;
    DAT_1467233c0[0].SetCompoundFrustum(pfrustum);
    DAT_1467233c0[0].bSkipShadow = bpreCulled;
    DAT_1467233c0[1].StartAdding(DAT_146723240);
    DAT_1467233c0[1].bActive = true;
    DAT_1467233c0[1].SetCompoundFrustum(pfrustum);
    DAT_1467233a8.Clear();
    FUN_14284df50(DAT_1467232d0, DAT_1467233c0[0], DAT_1467233c0[1], DAT_1467233c0[3], DAT_1467233a8, BSPreCulledObjects::QEnabled());
    DAT_146723288();

    if (!BSPreCulledObjects::QEnabled() || bpreCulled) {
        BSPortalGraph *pgraph = pentry->pPortalGraph;
        BSCullingGroup &group = DAT_1467233a8[DAT_1467233a8.AddDefault()];
        group.StartAdding(DAT_1467232d0->pCamera);
        group.bActive = true;
        group.SetCompoundFrustum(0);
        for (NiAVObject *&object : pgraph->AlwaysRenderArray) {
            if (object->QAppCulled())
                continue;
            NiNode *pnode = object->IsNode();
            if (pnode && !(pnode->QFlag14() && pnode->IsSwitchNode())) {
                unsigned i = 0;
                while (InRange(pnode, i)) {
                    NiAVObject *pchild = pnode->GetAt(i);
                    if (pchild && !pchild->QAppCulled()) {
                        if (pchild->QCastsShadow())
                            DAT_1467233c0[0].Add(pchild, pchild->QWorldBound(), 0);
                        else if (!bpreCulled)
                            DAT_1467233c0[1].Add(pchild, pchild->QWorldBound(), 0);
                    }
                    ++i;
                }
            } else {
                group.Add(object, object->QWorldBound(), 0);
            }
        }
    }

    bool bbatch = FUN_141ccb850();
    if (bbatch) {
        CullingJob::BeginBatch();
        if (BSPreCulledObjects::QEnabled())
            CullingJob::AddGroupToBatch(&DAT_1467233c0[3], false, false, DAT_146723350, 0, 0);
        else
            CullingJob::AddGroupToBatch(&DAT_1467233c0[0], false, false, DAT_146723350, 0, 0);
        CullingJob::AddGroupToBatch(&DAT_1467233c0[1], false, false, DAT_146723350, 0, 0);
        if (!BSPreCulledObjects::QEnabled()) {
            for (CullingGroupArray::iterator pgroup = DAT_1467233a8.begin(), pend = DAT_1467233a8.end(); pgroup != pend; ++pgroup)
                CullingJob::AddGroupToBatch(&*pgroup, false, false, DAT_146723350, 0, 0);
        }
        if (DAT_1438c9388) {
            FirstPersonAccumulator *pactive = DAT_146723200->GetActive();
            if (pactive) {
                pactive->SetEnabled(false);
                Add1stPersonGeomToCuller();
                CullingJob::AddGroupToBatch(&DAT_1467233c0[2], false, false, DAT_146723358, 0, 0);
            }
        }
        FUN_141ccb880();
    } else {
        // F4RHI: the world view's groups go through F4RHI_CullAccumulate (occlusion culling by the bridge DLL; plain
        // AccumulatePasses when it is off). Not the first-person group below, and not the job-batched path above.
        const bool bf4Cull = F4RHI_CullOpen(DAT_146723240);
        if (BSPreCulledObjects::QEnabled()) {
            DAT_1467233c0[3].Process(false);
            F4RHI_CullAccumulate(DAT_1467233c0[3], DAT_146723350, bf4Cull);   // F4RHI: AccumulatePasses, see above
            DAT_1467233c0[3].bActive = false;
        } else {
            DAT_1467233c0[0].Process(false);
            F4RHI_CullAccumulate(DAT_1467233c0[0], DAT_146723350, bf4Cull);   // F4RHI: AccumulatePasses, see above
        }
        DAT_1467233c0[0].bActive = false;
        DAT_1467233c0[1].Process(false);
        F4RHI_CullAccumulate(DAT_1467233c0[1], DAT_146723350, bf4Cull);   // F4RHI: AccumulatePasses, see above
        DAT_1467233c0[1].Cleanup(true, true);
        for (CullingGroupArray::iterator pgroup = DAT_1467233a8.begin(), pend = DAT_1467233a8.end(); pgroup != pend; ++pgroup) {
            if (!BSPreCulledObjects::QEnabled()) {
                pgroup->Process(false);
                F4RHI_CullAccumulate(*pgroup, DAT_146723350, bf4Cull);   // F4RHI: AccumulatePasses, see above
                pgroup->bActive = false;
                pgroup->Cleanup(true, true);
            } else {
                pgroup->bActive = false;
            }
        }
        DAT_1467233a8.Clear();
    }

    DAT_1467232d0->SetAccumulator(0);
    DAT_1467232d8->SetAccumulator(0);
    if (pfrustum)
        pfrustum->PrethreadOpList();
    DAT_1467232d0->pCamera = DAT_146723240;
    DAT_1467232d0->pCompoundFrustum = pfrustum;
    DAT_1467232d8->pCamera = DAT_146723240;
    DAT_1467232d8->pCompoundFrustum = pfrustum;
    BSShaderUtil::AccumulateSceneArray(DAT_146723240, DAT_146723980, *DAT_1467232d0, false);
    BSShaderUtil::AccumulateSceneArray(DAT_146723240, DAT_146723998, *DAT_1467232d8, false);
    DAT_1467232d0->pCompoundFrustum = 0;
    BSShaderUtil::AccumulateSceneArray(DAT_146723240, DAT_1467239b0, *DAT_1467232d0, false);

    if (bbatch) {
        FUN_141ccb8a0();
        DAT_1467233c0[3].bActive = false;
        DAT_1467233c0[0].bActive = false;
        DAT_1467233c0[1].Cleanup(true, true);
        for (CullingGroupArray::iterator pgroup = DAT_1467233a8.begin(), pend = DAT_1467233a8.end(); pgroup != pend; ++pgroup) {
            pgroup->bActive = false;
            pgroup->Cleanup(true, true);
        }
        DAT_1467233a8.Clear();
        DAT_1467233c0[2].Cleanup(true, true);
        DAT_146723200->SetEnabled(true);
    } else if (DAT_1438c9388) {
        FirstPersonAccumulator *paccumulator = DAT_146723200;
        FirstPersonAccumulator *pactive = paccumulator->GetActive();
        paccumulator->SetEnabled(false);
        if (pactive) {
            Add1stPersonGeomToCuller();
            DAT_1467233c0[2].Process(false);
            DAT_1467233c0[2].AccumulatePasses(DAT_146723358);
            DAT_1467233c0[2].Cleanup(true, true);
        }
        paccumulator->SetEnabled(true);
    }
}
} // namespace DrawWorld
}   // namespace f4m_14284f350
#pragma pop_macro("BSTALIGNEDHEAPARRAYALLOCATOR_SPECIAL_MEMBERS")
#pragma pop_macro("BSTARRAY_SPECIAL_MEMBERS")

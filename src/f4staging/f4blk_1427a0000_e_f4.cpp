// src/f4staging/f4blk_1427a0000_e_f4.cpp: Fallout 4 staging unit (functions of one address window and flag set, until the unit map moves them
// into their original files: standards Q8).
#include "f4_common.h"
#include "f4rhi_umbra.h"   // F4RHI: F4RHI_Umbra() (f4rhi.dll, switches F4RHI_UMBRA_*); answers 0 without the DLL


// @f4 0x1427ae2f0
namespace f4m_1427ae2f0 {
typedef uint64_t vfunc_t(...);

class NiCamera;
namespace BSJobs {
class JobList;
}
namespace BSPrecomputedVisibility {
class MultiCellVisibilityData;
}
namespace BSPreCulledObjects { bool QEnabled(); }
namespace BSJobs {
class JobList {
public:
    void Submit(BSJobs::JobList *, bool);
};
}
namespace BSPrecomputedVisibility {
class MultiCellVisibilityData {
public:
    void LaunchQuery(NiCamera * apCamera);
};
}

extern uint8_t DAT_1427afe60;
extern char DAT_1438c41d0;
extern __declspec(thread) uint32_t DAT_146a8c9c0;
void FUN_141b503d0(uint8_t *, vfunc_t *, uint8_t *, char *);

void FUN_1427b2d30(uint8_t *, uint8_t *, uint8_t *);
void FUN_1427b2f10(uint8_t *, uint8_t *, uint8_t *);
void FUN_1427b33a0(uint8_t *);
void FUN_1427b3500(uint8_t *);

int FUN_1428a43f0(uint64_t);

class MemoryContextScope {
public:
    MemoryContextScope(uint32_t auiContext) : uiPrevious(DAT_146a8c9c0) { DAT_146a8c9c0 = auiContext; }
    ~MemoryContextScope() { DAT_146a8c9c0 = uiPrevious; }
    uint32_t uiPrevious;
};
// F4RHI: the view query in more than the game's four tiles (F4RHI_UMBRA_JOBS; docs/port/umbra_query.md). The game keeps
// four BackgroundQuery slots of 0x19220 bytes at self+0x108, made by `new BackgroundQuery[4]` in the constructor
// (0x1427ad730). For N tiles a second array is made the same way (the element count in the eight bytes before the first
// slot, as the vector deleting destructor 0x1427b4500 reads it; each slot constructed by 0x1427b3990 and numbered) and
// put in its place; the four original slots are not freed. Called only from LaunchQuery, which runs with no query out.
extern "C" {
void* FUN_1427b3990(void* apQuery);                                                              // BackgroundQuery::BackgroundQuery
void* FUN_141b0efd0(void* apManager, uint64_t aSize, unsigned int auiAlignment, bool abAligned);  // MemoryManager::Allocate
void FUN_141b0f450(void* apManager, void* apInitFence);                                           // MemoryManager::UpdateInitState
extern char DAT_1438cc980[];
extern int DAT_1438cce00;
}

// The number of tiles this launch uses: 4, or what the bridge DLL wants once the slots for it exist.
static int F4RHI_UmbraTiles(uint8_t* self)
{
    static uint8_t* s_pSlots = 0;   // the array made here
    static int s_iSlots = 0;        // and its length
    const int iWant = F4RHI_Umbra(kF4UmbraWantJobs, 0);
    if (iWant <= 4 || iWant > kF4UmbraMaxJobs)
        return 4;
    if (*(uint8_t**)(self + 0x108) != s_pSlots || s_iSlots < iWant)
    {
        if (DAT_1438cce00 != 2)
            FUN_141b0f450(DAT_1438cc980, &DAT_1438cce00);
        uint8_t* pBlock = (uint8_t*)FUN_141b0efd0(DAT_1438cc980, (uint64_t)iWant * 0x19220 + 8, 0, false);
        if (!pBlock)
            return 4;
        *(uint64_t*)pBlock = (uint64_t)iWant;
        uint8_t* pSlots = pBlock + 8;
        for (int i = 0; i < iWant; ++i)
        {
            FUN_1427b3990(pSlots + (int64_t)i * 0x19220);
            *(uint32_t*)(pSlots + (int64_t)i * 0x19220 + 0x19214) = (uint32_t)i;
        }
        *(uint8_t**)(self + 0x108) = pSlots;
        s_pSlots = pSlots;
        s_iSlots = iWant;
    }
    // the list's thread count (BSJobs::JobListLocal::UsedThreads, 4 from its constructor): one a tile, the six primary
    // job threads at most
    uint8_t* pLocal = *(uint8_t**)*(uint8_t**)(self + 0x48);
    *(uint32_t*)(pLocal + 0xc4) = iWant < 6 ? (uint32_t)iWant : 6;
    return iWant;
}

// src: PC_PDB_2019 0x1427ae2f0
void BSPrecomputedVisibility::MultiCellVisibilityData::LaunchQuery(NiCamera * apCamera)
{
    uint8_t *self = (uint8_t *)this;
    uint8_t * a1 = (uint8_t *)apCamera;
    uint8_t *v2;
    bool v3;
    int v4;
    int64_t v5;
    int64_t v7;

    MemoryContextScope ctx0(0x27);
    v3 = BSPreCulledObjects::QEnabled();
    if (((v3) && (a1 != (uint8_t *)0x0)) && (DAT_1438c41d0 != '\0')) {
        if (*(int *)(self + 0x80) == 1) {
            v2 = *(uint8_t **)(**(int64_t **)(self + 0x70) + 8);
            *(uint8_t **)(self + 0xd8) = v2;
            if (v2 != (uint8_t *)0x0) {
                FUN_1427b33a0(v2);
                v7 = 0;
                const int tiles = F4RHI_UmbraTiles(self);   // F4RHI: 4 unless F4RHI_UMBRA_JOBS
                v5 = tiles;
                do {
                    FUN_1427b2d30 ((uint8_t *)(*(int64_t *)(self + 0x108) + v7),a1, *(uint8_t **)(self + 0xd8));
                    FUN_141b503d0(*(uint8_t **)(self + 0x48),(vfunc_t *)&DAT_1427afe60, (uint8_t *)(*(int64_t *)(self + 0x108) + v7),(char *)0x0);
                    v7 = v7 + 0x19220;
                    v5 = v5 + -1;
                } while (v5 != 0);
                F4RHI_Umbra(kF4UmbraLaunch, tiles);   // F4RHI: the tiles of this launch, and its time
                ((BSJobs::JobList *)(*(uint8_t **)(self + 0x48)))->Submit((BSJobs::JobList *)((uint8_t *)0x0), false);
                *(uint32_t *)(self + 0x100) = 1;
            }
        }
        else if ((*(int64_t *)(self + 0xe0) != 0) && (v4 = FUN_1428a43f0(*(uint64_t *)(*(int64_t *)(self + 0xe0) + 8)), 0 < v4)) {
            FUN_1427b3500(*(uint8_t **)(*(int64_t *)(self + 0xe0) + 8));
            v7 = 0;
            const int tiles = F4RHI_UmbraTiles(self);   // F4RHI: 4 unless F4RHI_UMBRA_JOBS
            v5 = tiles;
            do {
                FUN_1427b2f10 ((uint8_t *)(*(int64_t *)(self + 0x108) + v7),a1, *(uint8_t **)(*(int64_t *)(self + 0xe0) + 8));
                FUN_141b503d0(*(uint8_t **)(self + 0x48),(vfunc_t *)&DAT_1427afe60, (uint8_t *)(*(int64_t *)(self + 0x108) + v7),(char *)0x0);
                v7 = v7 + 0x19220;
                v5 = v5 + -1;
            } while (v5 != 0);
            F4RHI_Umbra(kF4UmbraLaunch, tiles);   // F4RHI: the tiles of this launch, and its time
            ((BSJobs::JobList *)(*(uint8_t **)(self + 0x48)))->Submit((BSJobs::JobList *)((uint8_t *)0x0), false);
            *(uint32_t *)(self + 0x100) = 2;
        }
    }
    return;
}
}   // namespace f4m_1427ae2f0

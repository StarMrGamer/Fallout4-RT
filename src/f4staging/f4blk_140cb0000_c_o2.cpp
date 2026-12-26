// src/f4staging/f4blk_140cb0000_c_o2.cpp: Fallout 4 staging unit (functions of one address window and flag set, until the unit map moves them
// into their original files: standards Q8).
#include "f4_common.h"
#include "BSSpinLock.h"
#include <stdint.h>

// @f4 0x140cbc160
namespace f4m_140cbc160 {
extern unsigned char* DAT_1458cd0a0;
void FUN_14000eea0(void* apList, void* apObject, unsigned int auiValue);

bool FUN_140cbc160(unsigned int* apValue, void** appObject)
{
	if (*appObject)
		FUN_14000eea0(DAT_1458cd0a0 + 0x200, *appObject, *apValue);
	return false;
}
}   // namespace f4m_140cbc160

// @f4 0x140cbc1b0
namespace f4m_140cbc1b0 {
// An entry with a 3-bit state in bits 28-30 of its (volatile) flags word.
struct Entry140cbc1b0 {
    char pad00[0xc];
    volatile uint32_t flags;  // 0C
};

struct EntryManager140cbc1b0 {
    char pad000[0x100];
    char pending[1];  // 100
};

extern EntryManager140cbc1b0* DAT_1458cd0a0;
// Queue an entry on the manager's pending list.
void FUN_14000e040(void* list, Entry140cbc1b0* entry);

// Visitor: queue entries in state 1 or 2; always continue.
bool FUN_140cbc1b0(void* context, Entry140cbc1b0** item)
{
    EntryManager140cbc1b0* manager = DAT_1458cd0a0;
    Entry140cbc1b0* entry = *item;
    uint32_t state = entry->flags & 0x70000000;
    if (state == 0x10000000 || state == 0x20000000)
    {
        FUN_14000e040(manager->pending, entry);
        entry->flags;
    }
    return true;
}
}   // namespace f4m_140cbc1b0

// @f4 0x140cbc220
namespace f4m_140cbc220 {
extern int DAT_145a6bd80;
extern int DAT_145a6bd84;

int FUN_140cbc220()
{
    if ((DAT_145a6bd84 & 1) == 0)
    {
        DAT_145a6bd84 = DAT_145a6bd84 | 1;
        DAT_145a6bd80 = 6;
        return 6;
    }
    else
    {
        return DAT_145a6bd80;
    }
}
}   // namespace f4m_140cbc220

// @f4 0x140cbce70
namespace f4m_140cbce70 {
struct FUN_140cbce70_State
{
    uint8_t unk00[0x68];
    int32_t mode; // 0x68
};

extern FUN_140cbce70_State* DAT_145a6bd88;

// Reasoned: whether the current mode is the given one (0 means any mode).
char FUN_140cbce70(int32_t mode)
{
    FUN_140cbce70_State* state = DAT_145a6bd88;
    if (state)
    {
        if (mode == 0)
            return state->mode != mode;
        return state->mode == mode;
    }
    return false;
}
}   // namespace f4m_140cbce70

// @f4 0x140cbcea0
namespace f4m_140cbcea0 {
extern "C" __declspec(dllimport) int __stdcall SetEvent(void* handle);
extern "C" __declspec(dllimport) uint32_t __stdcall WaitForSingleObjectEx(void* handle, uint32_t milliseconds, int alertable);
extern "C" __declspec(dllimport) uint32_t __stdcall GetCurrentThreadId();

struct JobListState {
    char pad_00[0x58];
    void* wakeEvent;
    void* idleEvent;
    uint32_t state;
};

struct MenuManager {
    char pad_00[0x1d8];
    BSSpinLock messageLock;
};

extern JobListState* DAT_145a6bd88;
extern MenuManager* DAT_1458d0898;

// F4RHI: the loading screen stays up until the ray tracing scene of the new place is built (F4RHI_LOADHOLD, f4rhi.dll;
// docs/port/CHANGES.md 3.12; dev notes hitches.md). Before the loading-screen thread is told to stop, F4RHI_LoadReady is asked every 8 ms until it
// answers 1; that thread goes on drawing and presenting meanwhile, and the DLL builds at each of its presents. The DLL
// answers 1 at once when the switch is off and has a time limit of its own; the count here ends the wait whatever it
// says (16 s). No DLL or no such export: nothing, as before. The UI message lock is not held here (released above).
extern "C" __declspec(dllimport) void* __stdcall GetModuleHandleA(const char*);
extern "C" __declspec(dllimport) void* __stdcall GetProcAddress(void*, const char*);
extern "C" __declspec(dllimport) void __stdcall Sleep(unsigned long);
typedef int __cdecl F4RHI_LoadReady_t(void);
static void F4RHI_LoadHold()
{
    static F4RHI_LoadReady_t* s_pReady = 0;
    static bool s_bLooked = false;
    if (!s_bLooked)
    {
        if (void* hrhi = GetModuleHandleA("f4rhi.dll"))
            s_pReady = reinterpret_cast<F4RHI_LoadReady_t*>(GetProcAddress(hrhi, "F4RHI_LoadReady"));
        s_bLooked = true;
    }
    if (!s_pReady)
        return;
    for (int i = 0; i < 2000 && !s_pReady(); ++i)
        Sleep(8);
}

void FUN_140cbcea0(bool loading)
{
    if (loading) {
        JobListState* jobs = DAT_145a6bd88;
        if (jobs->state == 0) {
            jobs->state = 2;
            SetEvent(jobs->wakeEvent);
        }
        return;
    }

    MenuManager* menus = DAT_1458d0898;
    bool held = menus->messageLock.owningThread == GetCurrentThreadId();
    if (held) {
        DAT_1458d0898->messageLock.Unlock();
    }
    JobListState* jobs = DAT_145a6bd88;
    if (jobs->state == 2) {
        F4RHI_LoadHold();   // F4RHI: see above (returns at once without f4rhi.dll or with F4RHI_LOADHOLD off)
        jobs->state = 0;
        WaitForSingleObjectEx(jobs->idleEvent, 0xffffffff, 0);
    }
    if (held) {
        DAT_1458d0898->messageLock.Lock();
    }
}
}   // namespace f4m_140cbcea0

// @f4 0x140cbcf70
namespace f4m_140cbcf70 {
extern char* DAT_145a6bd88;
extern void* DAT_142c17500;

// src: reasoned name (a short helper written out from its behaviour; its real name is not known yet).
void FUN_140cbcf70()
{
    char* value1 = DAT_145a6bd88;
    if (value1 != 0) {
        uint32_t value2 = *reinterpret_cast<uint32_t*>((value1 + 0x68));
        if (value2 == 0) {
            *reinterpret_cast<uint32_t*>((value1 + 0x68)) = 1;
            char* value3 = *reinterpret_cast<char**>((value1 + 0x58));
            reinterpret_cast<void (*)(char*)>(DAT_142c17500)(value3);
        }
        return;
    }
}
}   // namespace f4m_140cbcf70

// @f4 0x140cbcfa0
namespace f4m_140cbcfa0 {
extern char* DAT_145a6bd88;
extern void* DAT_142c172a0;

// src: reasoned name (a short helper written out from its behaviour; its real name is not known yet).
void FUN_140cbcfa0(char* arg0, uint32_t arg1)
{
    char* value1 = DAT_145a6bd88;
    if (value1 != 0) {
        uint32_t value2 = *reinterpret_cast<uint32_t*>((value1 + 0x68));
        if (value2 == 1) {
            *reinterpret_cast<uint32_t*>((value1 + 0x68)) = 0;
            char* value3 = *reinterpret_cast<char**>((value1 + 0x60));
            uint32_t value4 = arg1 | 0xffffffff;
            reinterpret_cast<void (*)(char*, uint32_t, uint32_t)>(DAT_142c172a0)(value3, value4, 0);
        }
        return;
    }
}
}   // namespace f4m_140cbcfa0

// @f4 0x140cbcfe0
namespace f4m_140cbcfe0 {
uint64_t FUN_141b50560(uint64_t);
uint64_t FUN_1403ac480(uint32_t);
uint64_t FUN_140f0c4b0();
uint64_t FUN_1403c95c0();

extern uint32_t DAT_145a6bcd8;
extern uint64_t DAT_145a6bd40;
extern uint32_t DAT_145a6bce0;
extern uint32_t DAT_145a6bcd4;
extern uint32_t DAT_145a6bcd0;

uint64_t FUN_140cbcfe0()
{
    const uint32_t value1 = DAT_145a6bcd8;
    const uint64_t value2 = DAT_145a6bd40;
    const uint64_t value3 = *reinterpret_cast<const uint64_t*>(value2 + (static_cast<uint64_t>(value1) * 8));
    FUN_141b50560(value3);
    const uint32_t value5 = DAT_145a6bce0;
    const uint64_t value6 = DAT_145a6bd40;
    const uint64_t value7 = *reinterpret_cast<const uint64_t*>(value6 + (static_cast<uint64_t>(value5) * 8));
    FUN_141b50560(value7);
    const uint32_t value9 = DAT_145a6bcd4;
    const uint64_t value10 = DAT_145a6bd40;
    const uint64_t value11 = *reinterpret_cast<const uint64_t*>(value10 + (static_cast<uint64_t>(value9) * 8));
    FUN_141b50560(value11);
    const uint32_t value13 = DAT_145a6bcd0;
    const uint64_t value14 = DAT_145a6bd40;
    const uint64_t value15 = *reinterpret_cast<const uint64_t*>(value14 + (static_cast<uint64_t>(value13) * 8));
    FUN_141b50560(value15);
    FUN_1403ac480(0);
    FUN_140f0c4b0();
    return FUN_1403c95c0();
}
}   // namespace f4m_140cbcfe0

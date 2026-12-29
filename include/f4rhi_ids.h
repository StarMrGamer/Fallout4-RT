// F4RHI: the pre-culled objects' 3D by ID, for loops over a whole ID list that already hold the map's lock
// (BSPreCulledObjects, DAT_1467222a0). Get3DForID 0x14280a5e0 counts a reference up and down for every ID and waits for
// memory two or three times (the table's entry, the object's flags and bound). Here the entries and objects of the next IDs
// are asked for ahead of time and no reference is counted: the map holds one, and nobody can change it while we hold the
// lock. The answer is looked up when it is used, so it is the same as the game's. F4RHI_IDLOOKUP=0: the game's way.
#pragma once
#include <intrin.h>
#include <xmmintrin.h>

extern "C" __declspec(dllimport) void* __stdcall GetModuleHandleA(const char*);
extern "C" __declspec(dllimport) void* __stdcall GetProcAddress(void*, const char*);

namespace F4RHI_IDs
{
struct Entry { unsigned int id; unsigned int pad; void* object; Entry* next; };            // 0x18: next is null in a free entry
struct Table { unsigned int pad00, capacity, free, good; Entry* sentinel; unsigned __int64 pad18; Entry* entries; };      // DAT_1438c78a8
static_assert(sizeof(Entry) == 0x18 && sizeof(Table) == 0x28, "layout");

static bool On()   // (read again every time: "env F4RHI_IDLOOKUP 0" in the F4RHI_CONSOLE list compares both)
{
    typedef unsigned long __stdcall GetEnv_t(const char*, char*, unsigned long);
    static GetEnv_t* s_pGetEnv = 0;
    if (!s_pGetEnv)
        s_pGetEnv = reinterpret_cast<GetEnv_t*>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetEnvironmentVariableA"));
    char acValue[8] = { 0 };
    return !(s_pGetEnv && s_pGetEnv("F4RHI_IDLOOKUP", acValue, sizeof acValue) && acValue[0] == '0');
}

static __forceinline void* Find(const Table& table, unsigned int id, unsigned int hash)   // as Get3DForID
{
    if (!table.entries)
        return 0;
    const Entry* e = &table.entries[hash & (table.capacity - 1)];
    if (e->next)
        for (; e && e != table.sentinel; e = e->next)
            if (e->id == id)
                return e->object;
    return 0;
}

// Calls visit(id, object or null) for every ID of the list in its order; an ID with a group stands for all groups to `last`.
template <class Object, class Visit>
static __forceinline void ForEach(const unsigned int* ids, unsigned int count, const unsigned char& last, const Table& table,
                                  const unsigned int* crc, Visit visit)
{
    enum { kRing = 32, kObject = 10, kUse = 20 };   // how many IDs later the object is asked for, and used
    unsigned int aId[kRing], aHash[kRing], put = 0, got = 0;
    unsigned int n = 0, group = 0;   // group: the next one of ID n, 0 when it has not been looked at
    for (;;)
    {
        bool more = n < count;
        if (more)
        {
            unsigned int id = ids[n];
            const unsigned int g = id >> 24;
            if (!g || g == 0xfd)
                ++n;
            else
            {
                if (!group)
                    group = 1;
                if (group == 0xfd)
                    ++group;
                if (group > last || group > 0xff) { ++n; group = 0; continue; }
                id = (id & 0xffffff) | (group << 24);
                if (++group > last || group > 0xff) { ++n; group = 0; }
            }
            unsigned int c = crc[id & 0xff];
            c = crc[(c ^ (id >> 8)) & 0xff] ^ (c >> 8);
            c = crc[(c ^ (id >> 16)) & 0xff] ^ (c >> 8);
            c = crc[(c ^ (id >> 24)) & 0xff] ^ (c >> 8);
            aId[put % kRing] = id;
            aHash[put % kRing] = c;
            ++put;
            if (table.entries)
                _mm_prefetch(reinterpret_cast<const char*>(&table.entries[c & (table.capacity - 1)]), _MM_HINT_T0);
            if (put > kObject)
            {
                const unsigned int k = (put - 1 - kObject) % kRing;
                if (const char* object = static_cast<const char*>(Find(table, aId[k], aHash[k])))
                {
                    _mm_prefetch(object, _MM_HINT_T0);           // its virtual table
                    _mm_prefetch(object + 0xb0, _MM_HINT_T0);    // the world bound
                    _mm_prefetch(object + 0x108, _MM_HINT_T0);   // the flags
                }
            }
            if (put - got <= kUse)
                continue;
        }
        else if (got == put)
            return;
        const unsigned int k = got++ % kRing;
        visit(aId[k], static_cast<Object*>(Find(table, aId[k], aHash[k])));
    }
}
}

// Native mode: buffers and textures placed in heaps of the layer's own (F4RHI_PLACED=1; off in the code, the play configuration uses 2).
//
// A committed resource (one heap each, made and zeroed by the system) costs about 0.2 to 0.5 ms to create and as much
// to destroy; a load creates thousands (every texture, every structured buffer) and a cell going away destroys them on
// the presenting thread (Device::Collect). Here a small buffer or texture that is created WITH its contents is placed
// in a 64 MB heap instead: creation and destruction are then a few microseconds (rhi\native_loadbench.cpp measures
// both). Everything else stays committed: resources created without data (Direct3D 11 hands those out zeroed, and
// reused heap memory is not), render targets and depth buffers (which need their own kind of heap on some hardware
// and a clear before use when placed), multisampled and shared textures, anything above 8 MB.
//
// Memory is handed out in units of 64 KB (what Direct3D 12 aligns such resources to anyway), in size classes of four
// steps per power of two, so at most a quarter of an allocation is unused; a freed range goes to its class's list and
// is given to the next resource of that class. Heaps are not released while the device lives.
//
// The Direct3D 12 resource must be gone before its range is used again: the object that owns the range (Hold) keeps
// the resource, and it is the Hold that goes to the device's graveyard when the Direct3D 11 object dies (Res::placed).
#pragma once
#include "n11_core.h"
#include "../options/options.h"   // f4opt::Env: F4RHI_PLACED may come from f4rhi.ini

namespace n11 {

struct PlacedPool {
    enum { kUnit = 65536, kHeapUnits = 1024, kMaxUnits = 128, kBuffers = 0, kTextures = 1 };   // heaps of 64 MB; nothing above 8 MB is placed
    struct Heap { ComPtr<ID3D12Heap> heap; UINT used = 0; };
    struct Kind { std::vector<Heap> heaps; std::vector<UINT64> freed[kMaxUnits + 1]; };   // freed[units]: heap index << 32 | first unit
    Kind kinds[2]; std::mutex lock; ID3D12Device* device = nullptr; int on = -1;
    std::atomic<UINT64> placedNow{ 0 }, placedEver{ 0 }, unitsNow{ 0 }, heapsMade{ 0 };

    bool On()
    {
        if (on < 0) { char e[8]; on = f4opt::Env("F4RHI_PLACED", e, sizeof e) && e[0] == '1' ? 1 : 0; if (on) Log("native: small buffers and textures created with data are placed in 64 MB heaps (F4RHI_PLACED)"); }
        return on == 1;
    }
    // 1..8 as they are, then four steps per power of two: 10, 12, 14, 16, 20, 24, 28, 32, 40 ...
    static UINT ClassUnits(UINT units) { if (units <= 8) return units; UINT bits = 0; for (UINT v = units - 1; v; v >>= 1) ++bits; const UINT step = 1u << (bits - 3); return (units + step - 1) & ~(step - 1); }

    struct Hold final : IUnknown {
        std::atomic<ULONG> refs{ 1 }; PlacedPool* pool; ComPtr<ID3D12Resource> res; UINT kind, units; UINT64 where;
        Hold(PlacedPool* p, UINT k, UINT u, UINT64 w) : pool(p), kind(k), units(u), where(w) {}
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override { if (!out) return E_POINTER; if (riid == __uuidof(IUnknown)) { *out = this; AddRef(); return S_OK; } *out = nullptr; return E_NOINTERFACE; }
        ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
        ULONG STDMETHODCALLTYPE Release() override { ULONG r = --refs; if (!r) { res.Reset(); pool->Free(kind, units, where); delete this; } return r; }   // the resource first, then its memory
    };
    void Free(UINT kind, UINT units, UINT64 where) { std::lock_guard<std::mutex> hold(lock); kinds[kind].freed[units].push_back(where); --placedNow; unitsNow -= units; }

    // S_OK: `res` is a placed resource and `placed` owns its range. S_FALSE: not placed (off, too large, an alignment
    // other than 64 KB, no heap to be had): the caller creates a committed resource as before. Otherwise the error of
    // CreatePlacedResource.
    HRESULT Create(UINT kind, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource>& res, ComPtr<IUnknown>& placed)
    {
        if (!On()) return S_FALSE;
        UINT64 bytes;
        if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) bytes = desc.Width;
        else { const D3D12_RESOURCE_ALLOCATION_INFO info = device->GetResourceAllocationInfo(0, 1, &desc); if (info.SizeInBytes == ~0ull || info.Alignment > kUnit) return S_FALSE; bytes = info.SizeInBytes; }
        if (!bytes || bytes > (UINT64)kMaxUnits * kUnit) return S_FALSE;
        const UINT units = ClassUnits((UINT)((bytes + kUnit - 1) / kUnit)); UINT64 where = ~0ull; ID3D12Heap* heap = nullptr;
        {
            std::lock_guard<std::mutex> hold(lock); Kind& k = kinds[kind];
            if (!k.freed[units].empty()) { where = k.freed[units].back(); k.freed[units].pop_back(); }
            else {
                if (k.heaps.empty() || k.heaps.back().used + units > kHeapUnits) {
                    D3D12_HEAP_DESC h = {}; h.SizeInBytes = (UINT64)kHeapUnits * kUnit; h.Properties.Type = D3D12_HEAP_TYPE_DEFAULT; h.Alignment = kUnit;
                    h.Flags = kind == kBuffers ? D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS : D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
                    Heap made; HRESULT hr = device->CreateHeap(&h, IID_PPV_ARGS(&made.heap));
                    if (FAILED(hr)) { static std::atomic<int> said{ 0 }; if (said++ < 4) Log("native: a 64 MB heap for placed resources could not be made (0x%08lx): committed resources are used", hr); return S_FALSE; }
                    k.heaps.push_back(std::move(made)); ++heapsMade;
                }
                where = ((UINT64)(k.heaps.size() - 1) << 32) | k.heaps.back().used; k.heaps.back().used += units;
            }
            heap = k.heaps[(size_t)(where >> 32)].heap.Get(); ++placedNow; ++placedEver; unitsNow += units;
        }
        Hold* h = new Hold(this, kind, units, where);
        HRESULT hr = device->CreatePlacedResource(heap, (where & 0xffffffffull) * kUnit, &desc, state, nullptr, IID_PPV_ARGS(&h->res));
        if (FAILED(hr)) { h->Release(); return hr; }   // (gives the range back)
        res = h->res; placed.Attach(h); LoadAdd(kLsPlaced); return S_OK;
    }
};

}   // namespace n11

// Watches the states of textures for the test programs, where Direct3D 12's own debug layer is not installed: a card that forgives a
// texture in the wrong state (NVIDIA's mostly do) says nothing about one that does not. Stands between the program and one device and one command list
// by replacing entries of their function tables, and remembers each texture's state from its making on.
//   - a transition must begin at the state the texture is in;
//   - at a dispatch, what was bound for reading since the last one must be readable by compute shaders, what was bound for writing
//     writable (the passes write their descriptors anew for every dispatch; what is bound once and kept is looked at once);
//   - both ends of a copy must be in the copy's states.
// Only textures; only whole ones (the passes' have one level).
#pragma once
#include <d3d12.h>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>
namespace statewatch {
inline std::map<ID3D12Resource*, UINT>& States() { static std::map<ID3D12Resource*, UINT> m; return m; }
inline std::vector<std::pair<ID3D12Resource*, bool>>& Bound() { static std::vector<std::pair<ID3D12Resource*, bool>> v; return v; }   // true: for writing
inline int& Bad() { static int n = 0; return n; }
inline UINT& Seen() { static UINT n = 0; return n; }
inline void Say(const char* what, ID3D12Resource* r, UINT is, UINT wants)
{
    if (++Bad() <= 10) { const D3D12_RESOURCE_DESC d = r->GetDesc(); printf("    states: %s: a %ux%u texture of format %d is in state 0x%x, 0x%x is wanted\n", what, (UINT)d.Width, d.Height, (int)d.Format, is, wants); }
}
inline void Is(const char* what, ID3D12Resource* r, UINT wants) { auto at = States().find(r); if (at == States().end()) return; ++Seen(); if (wants ? (at->second & wants) != wants : at->second != 0) Say(what, r, at->second, wants); }
typedef HRESULT (STDMETHODCALLTYPE* CreateFn)(ID3D12Device*, const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void**);
typedef void (STDMETHODCALLTYPE* SrvFn)(ID3D12Device*, ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
typedef void (STDMETHODCALLTYPE* UavFn)(ID3D12Device*, ID3D12Resource*, ID3D12Resource*, const D3D12_UNORDERED_ACCESS_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE);
typedef void (STDMETHODCALLTYPE* DispatchFn)(ID3D12GraphicsCommandList*, UINT, UINT, UINT);
typedef void (STDMETHODCALLTYPE* CopyFn)(ID3D12GraphicsCommandList*, const D3D12_TEXTURE_COPY_LOCATION*, UINT, UINT, UINT, const D3D12_TEXTURE_COPY_LOCATION*, const D3D12_BOX*);
typedef void (STDMETHODCALLTYPE* BarrierFn)(ID3D12GraphicsCommandList*, UINT, const D3D12_RESOURCE_BARRIER*);
inline CreateFn oldCreate; inline SrvFn oldSrv; inline UavFn oldUav; inline DispatchFn oldDispatch; inline CopyFn oldCopy; inline BarrierFn oldBarrier;
inline HRESULT STDMETHODCALLTYPE Create(ID3D12Device* d, const D3D12_HEAP_PROPERTIES* h, D3D12_HEAP_FLAGS f, const D3D12_RESOURCE_DESC* r, D3D12_RESOURCE_STATES s, const D3D12_CLEAR_VALUE* c, REFIID id, void** out)
{
    const HRESULT hr = oldCreate(d, h, f, r, s, c, id, out); if (SUCCEEDED(hr) && out && *out) { if (r->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D) States()[(ID3D12Resource*)*out] = s; else States().erase((ID3D12Resource*)*out); } return hr;   // (an address may come again)
}
inline void STDMETHODCALLTYPE Srv(ID3D12Device* d, ID3D12Resource* r, const D3D12_SHADER_RESOURCE_VIEW_DESC* v, D3D12_CPU_DESCRIPTOR_HANDLE h) { if (r) Bound().push_back({ r, false }); oldSrv(d, r, v, h); }
inline void STDMETHODCALLTYPE Uav(ID3D12Device* d, ID3D12Resource* r, ID3D12Resource* n, const D3D12_UNORDERED_ACCESS_VIEW_DESC* v, D3D12_CPU_DESCRIPTOR_HANDLE h) { if (r) Bound().push_back({ r, true }); oldUav(d, r, n, v, h); }
inline void STDMETHODCALLTYPE Dispatch(ID3D12GraphicsCommandList* l, UINT x, UINT y, UINT z)
{
    for (auto& b : Bound()) Is(b.second ? "a dispatch writes" : "a dispatch reads", b.first, b.second ? D3D12_RESOURCE_STATE_UNORDERED_ACCESS : D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE); Bound().clear(); oldDispatch(l, x, y, z);
}
inline void STDMETHODCALLTYPE Copy(ID3D12GraphicsCommandList* l, const D3D12_TEXTURE_COPY_LOCATION* to, UINT x, UINT y, UINT z, const D3D12_TEXTURE_COPY_LOCATION* from, const D3D12_BOX* b)
{
    Is("a copy writes", to->pResource, D3D12_RESOURCE_STATE_COPY_DEST); Is("a copy reads", from->pResource, D3D12_RESOURCE_STATE_COPY_SOURCE); oldCopy(l, to, x, y, z, from, b);
}
inline void STDMETHODCALLTYPE Barrier(ID3D12GraphicsCommandList* l, UINT n, const D3D12_RESOURCE_BARRIER* b)
{
    for (UINT i = 0; i < n; ++i) if (b[i].Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
        auto at = States().find(b[i].Transition.pResource); if (at == States().end()) continue; ++Seen();
        if (at->second != (UINT)b[i].Transition.StateBefore) Say("a transition begins", b[i].Transition.pResource, at->second, b[i].Transition.StateBefore);
        if (b[i].Transition.StateBefore == b[i].Transition.StateAfter) Say("a transition goes nowhere", b[i].Transition.pResource, at->second, b[i].Transition.StateAfter);
        at->second = b[i].Transition.StateAfter; }
    oldBarrier(l, n, b);
}
inline void* Swap(void* object, int entry, void* mine)   // in the table itself: the object keeps the entries of its newer interfaces
{
    void** at = *(void***)object + entry; void* was = *at; DWORD old; if (was == mine || !VirtualProtect(at, sizeof *at, PAGE_READWRITE, &old)) return was; *at = mine; VirtualProtect(at, sizeof *at, old, &old); return was;
}
inline void Watch(ID3D12Device* d)   // right after its making
{
    oldSrv = (SrvFn)Swap(d, 18, (void*)&Srv); oldUav = (UavFn)Swap(d, 19, (void*)&Uav); oldCreate = (CreateFn)Swap(d, 27, (void*)&Create);
}
inline void Watch(ID3D12GraphicsCommandList* l)
{
    oldDispatch = (DispatchFn)Swap(l, 14, (void*)&Dispatch); oldCopy = (CopyFn)Swap(l, 16, (void*)&Copy); oldBarrier = (BarrierFn)Swap(l, 26, (void*)&Barrier);
}
}

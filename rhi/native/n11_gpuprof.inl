// Native mode: GPU time per pass, the context's side (n11_gpuprof.h). Included at the end of n11_draw.h.
// Every function here is called only when Context::prof is set (the immediate context, F4RHI_GPUPROF).

namespace n11 {

// The pass changes to `k`: a timestamp in the open list (which the caller has opened).
inline void Context::ProfSet(const GpuProf::Key& k, const ResourceCore* core, const ResourceCore* depthCore)
{
    GpuProf& p = *prof;
    p.buckets[p.cur].draws += statDraws - p.lastDraws; p.lastDraws = statDraws;
    p.curKey = k; p.cur = p.Find(k, core, depthCore);
    if (k.kind == GpuProf::kDraw && viewportCount) { p.buckets[p.cur].vpW = (UINT)viewports[0].Width; p.buckets[p.cur].vpH = (UINT)viewports[0].Height; }
    p.Stamp(rec->list.Get(), p.cur);
}
// Before a draw. count: its vertices or indices (~0u: a run of draw packets, an indirect draw).
__declspec(noinline) inline void Context::ProfDraw(UINT count)
{
    GpuProf& p = *prof; GpuProf::Key k = {}; k.kind = GpuProf::kDraw; k.stage = p.stage; k.count = rtCount;
    const ResourceCore* core = nullptr; for (UINT i = 0; i < rtCount && !core; ++i) if (rtv[i]) core = rtv[i]->core;
    const ResourceCore* depthCore = dsv ? dsv->core : nullptr; if (!core) core = depthCore;
    k.target = core; k.depth = depthCore;
    if (p.mode >= 2 && count <= 6 && stage[kPS].shader) k.shader = stage[kPS].shader->key ? stage[kPS].shader->key : stage[kPS].shader->id;
    if (!memcmp(&k, &p.curKey, sizeof k)) return;
    if (FAILED(Open())) return;
    ProfSet(k, core, depthCore);
}
__declspec(noinline) inline void Context::ProfCompute()
{
    GpuProf& p = *prof; const StageState& st = stage[kCS]; if (!st.shader) return;
    GpuProf::Key k = {}; k.kind = GpuProf::kCompute; k.stage = p.stage; k.shader = st.shader->key ? st.shader->key : st.shader->id;
    const ResourceCore* core = nullptr; for (UnorderedAccessView* u : csUav) if (u) { if (!core) core = u->core; ++k.count; }
    k.target = core;
    if (!memcmp(&k, &p.curKey, sizeof k)) return;
    if (FAILED(Open())) return;
    ProfSet(k, core, nullptr);
}
// Before a clear of, or a copy into, a texture.
__declspec(noinline) inline void Context::ProfTexture(UINT kind, const ResourceCore* core)
{
    GpuProf& p = *prof; GpuProf::Key k = {}; k.kind = kind; k.stage = p.stage; k.target = core; k.count = 1;
    if (!memcmp(&k, &p.curKey, sizeof k) || !rec || !rec->list) return;
    ProfSet(k, core, nullptr);
}
// Before a list of this context is closed. Lists recorded on worker threads for it (chunks) run next and belong to the
// pass that is current; otherwise what follows on the queue until this context's next list is not this context's work.
inline void Context::ProfListEnd()
{
    GpuProf& p = *prof; if (!rec || !rec->list || !geoChunks.empty()) return;
    GpuProf::Key k = {}; k.kind = GpuProf::kGap; k.stage = p.stage;
    p.Stamp(rec->list.Get(), p.Find(k, nullptr, nullptr));
}
// A list was opened: the pass that was current goes on.
inline void Context::ProfListStart() { prof->Stamp(rec->list.Get(), prof->cur); }
// Present, with a list open: the frame's timestamps are resolved by this list, finished frames are added up, and the
// pass is "present" until the next frame's first draw.
inline void Context::ProfFrame()
{
    GpuProf& p = *prof; ID3D12GraphicsCommandList* list = rec->list.Get();
    p.Collect(dev->fence->GetCompletedValue());
    if (p.at >= 0) {
        GpuProf::Batch& b = p.ring[p.at];
        if (b.count) {
            list->EndQuery(p.heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, (UINT)p.at * GpuProf::kSlots + b.count);   // the end of the frame's last interval
            list->ResolveQueryData(p.heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, (UINT)p.at * GpuProf::kSlots, b.count + 1, p.read.Get(), (UINT64)p.at * GpuProf::kSlots * 8);
            b.fence = dev->fenceValue + 2; b.pending = true;   // this list is signalled with the next value, or the one after when an upload list runs ahead of it
        }
    }
    p.at = -1; for (int i = 0; i < GpuProf::kRing; ++i) if (!p.ring[i].pending) { p.at = i; p.ring[i].count = 0; break; }
    if (p.at < 0) ++p.skipped;
    if (++p.frames >= p.every) p.Report();
    GpuProf::Key k = {}; k.kind = GpuProf::kPresent; k.stage = p.stage;
    ProfSet(k, nullptr, nullptr);
}

}   // namespace n11

// GPU time of named stretches of command lists, from timestamp queries, read back a few frames late and never waited
// for (check R9; docs\port\rt_scale.md). Header only; used by rhi\f4rhi.cpp around the ray tracing passes and by
// rhi\rt\test\rt_test.cpp.
//
//     timer.Init(device, queue);
//     per command list:   timer.Begin(list, "scene build"); ... timer.End(list, "scene build");
//                         timer.Mark(list, "prep");          // the time since the list's previous query goes to "prep"
//                         timer.Resolve(list);               // before Close: the queries recorded since the last Resolve go to the read-back buffer
//                         timer.Submitted(fenceValue);       // after ExecuteCommandLists and the Signal that follows it
//     once a frame:       timer.Collect(fence->GetCompletedValue());   // adds what the GPU has finished to the sums
//     now and then:       timer.Report(text, size, frames);  // "name 0.12, name 0.34 ..." in ms a frame, and starts the sums again
//
// A batch is the queries between two Resolves (64 at most; more are dropped). 16 batches can be outstanding; when the
// GPU is further behind than that, new queries are dropped until one comes back: nothing ever blocks.
// One thread at a time (the thread that records the lists).
#pragma once
#include <d3d12.h>
#include <wrl/client.h>
#include <cstring>
#include <cstdio>

namespace rtp {

class GpuTimer {
public:
    bool Init(ID3D12Device* device, ID3D12CommandQueue* queue)
    {
        if (ok_) return true;
        D3D12_QUERY_HEAP_DESC qh = {}; qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP; qh.Count = kBatches * kPerBatch;
        D3D12_HEAP_PROPERTIES hp = {}; hp.Type = D3D12_HEAP_TYPE_READBACK;
        D3D12_RESOURCE_DESC d = {}; d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER; d.Width = (UINT64)kBatches * kPerBatch * 8; d.Height = 1; d.DepthOrArraySize = 1; d.MipLevels = 1; d.SampleDesc.Count = 1; d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        if (FAILED(queue->GetTimestampFrequency(&frequency_)) || !frequency_) return false;
        if (FAILED(device->CreateQueryHeap(&qh, IID_PPV_ARGS(&heap_)))) return false;
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback_)))) return false;
        { void* p = nullptr; if (FAILED(readback_->Map(0, nullptr, &p))) return false; at_ = static_cast<const UINT64*>(p); }
        ok_ = true; return true;
    }
    bool Ready() const { return ok_; }
    void Begin(ID3D12GraphicsCommandList* list, const char* name) { Query(list, name, kBegin); }
    void End(ID3D12GraphicsCommandList* list, const char* name) { Query(list, name, kEnd); }
    void Mark(ID3D12GraphicsCommandList* list, const char* name) { Query(list, name, kMark); }
    void Resolve(ID3D12GraphicsCommandList* list)
    {
        if (!ok_ || open_ < 0) return;
        Batch& b = batch_[open_];
        if (b.count) { list->ResolveQueryData(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, (UINT)open_ * kPerBatch, b.count, readback_.Get(), (UINT64)open_ * kPerBatch * 8); b.state = kResolved; }
        else b.state = kFree;
        open_ = -1;
    }
    void Submitted(UINT64 fenceValue) { for (Batch& b : batch_) if (b.state == kResolved) { b.state = kSubmitted; b.fence = fenceValue; } }
    void Collect(UINT64 completed)
    {
        if (!ok_) return;
        for (int i = 0; i < kBatches; ++i) {
            Batch& b = batch_[i]; if (b.state != kSubmitted || b.fence > completed) continue;
            const UINT64* t = at_ + (size_t)i * kPerBatch;
            for (UINT k = 0; k < b.count; ++k) {
                const Entry& e = b.entry[k]; UINT64 from = 0; bool have = false;
                if (e.kind == kMark) { if (k) { from = t[k - 1]; have = true; } }
                else if (e.kind == kEnd) { for (UINT j = k; j-- > 0;) if (b.entry[j].kind == kBegin && !strcmp(b.entry[j].name, e.name)) { from = t[j]; have = true; break; } }
                if (have && t[k] >= from) Add(e.name, (double)(t[k] - from) * 1000.0 / (double)frequency_);
            }
            b.state = kFree; b.count = 0; ++collected_;
        }
    }
    // The sums since the last Report as "name ms, name ms, ..." (ms a frame over `frames` frames; names in the order
    // first seen), the total in *total, and the sums start again. Returns the number of names.
    int Report(char* text, size_t size, long frames, double* total = nullptr)
    {
        size_t at = 0; double sum = 0; if (size) text[0] = 0; if (frames < 1) frames = 1;
        for (int i = 0; i < names_; ++i) { const double ms = sum_[i] / frames; sum += ms;
            if (at < size) { const int n = snprintf(text + at, size - at, "%s%s %.3f", i ? ", " : "", name_[i], ms); if (n > 0) at += (size_t)n; }
            sum_[i] = 0; }
        if (total) *total = sum;
        const int n = names_; dropped_ = 0; return n;
    }
    double Ms(const char* name) const { for (int i = 0; i < names_; ++i) if (!strcmp(name_[i], name)) return sum_[i]; return 0; }   // the sum so far, not divided
    void Clear() { for (int i = 0; i < names_; ++i) sum_[i] = 0; }
    long Dropped() const { return dropped_; }       // queries not taken since the last Report (GPU too far behind, or more than 64 in a batch)
    long Collected() const { return collected_; }   // batches read back so far

private:
    enum { kBatches = 16, kPerBatch = 64, kNames = 48, kNameLen = 32 };
    enum { kBegin, kEnd, kMark };
    enum { kFree, kOpen, kResolved, kSubmitted };
    struct Entry { char name[kNameLen]; int kind; };
    struct Batch { int state = kFree; UINT count = 0; UINT64 fence = 0; Entry entry[kPerBatch]; };
    static void Copy(char* to, const char* from) { int i = 0; for (; i < kNameLen - 1 && from[i]; ++i) to[i] = from[i]; to[i] = 0; }
    void Query(ID3D12GraphicsCommandList* list, const char* name, int kind)
    {
        if (!ok_) return;
        if (open_ < 0) { for (int i = 0; i < kBatches; ++i) if (batch_[i].state == kFree) { open_ = i; batch_[i].state = kOpen; batch_[i].count = 0; break; } }
        if (open_ < 0) { ++dropped_; return; }
        Batch& b = batch_[open_]; if (b.count >= kPerBatch) { ++dropped_; return; }
        Entry& e = b.entry[b.count]; Copy(e.name, name); e.kind = kind;
        list->EndQuery(heap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, (UINT)open_ * kPerBatch + b.count); ++b.count;
    }
    void Add(const char* name, double ms)
    {
        for (int i = 0; i < names_; ++i) if (!strcmp(name_[i], name)) { sum_[i] += ms; return; }
        if (names_ < kNames) { Copy(name_[names_], name); sum_[names_++] = ms; }
    }
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap_; Microsoft::WRL::ComPtr<ID3D12Resource> readback_;
    const UINT64* at_ = nullptr; UINT64 frequency_ = 0; bool ok_ = false; int open_ = -1; long dropped_ = 0, collected_ = 0;
    Batch batch_[kBatches]; char name_[kNames][kNameLen] = {}; double sum_[kNames] = {}; int names_ = 0;
};

}

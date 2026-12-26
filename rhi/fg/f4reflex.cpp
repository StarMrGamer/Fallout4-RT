// Reflex low latency through NvAPI on a Direct3D 12 device. Interface and reasoning: f4reflex.h, docs\port\frame_generation.md section 11.
//
// NvAPI (R620 headers, MIT licence) is not in this repository: rhi\build.ps1 and rhi\fg\test\build.ps1 add its folder
// to the include path, link amd64\nvapi64.lib and define F4REFLEX_NVAPI when it is found. The library is a small loader:
// nvapi64.dll itself comes with the display driver and is loaded by NvAPI_Initialize, so nothing is loaded until Init runs.
#include "f4reflex.h"
#include <windows.h>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#ifdef F4REFLEX_NVAPI
#pragma warning(push, 0)
#include <dxgi.h>
#include "nvapi.h"
#pragma warning(pop)
#endif

namespace f4reflex {
namespace {

enum { kPc, kInput, kGame, kRender, kSim, kSubmit, kPresent, kDriver, kQueue, kGpu, kGpuActive, kFrame, kAi, kToPresent, kFields };

struct State {
    InitDesc d; bool up = false; int mode = 0; double limit = 0;
    std::atomic<unsigned long long> frame{ 0 }, failures{ 0 };
    std::mutex statLock; unsigned long long lastReport = 0; double sum[kFields] = {}; unsigned count[kFields] = {}; double pcMax = 0;
    double sleepSum = 0; unsigned sleepCount = 0;
};
State& s = *new State;   // never destroyed: used from threads that may outlive the module's static objects

void Log(const char* format, ...)
{
    if (!s.d.log) return;
    char line[1024]; va_list a; va_start(a, format); vsnprintf(line, sizeof line, format, a); va_end(a); s.d.log(line);
}

#ifdef F4REFLEX_NVAPI
double Now() { static LARGE_INTEGER f = {}; if (!f.QuadPart) QueryPerformanceFrequency(&f); LARGE_INTEGER c; QueryPerformanceCounter(&c); return (double)c.QuadPart / (double)f.QuadPart; }
bool Ok(NvAPI_Status r, const char* what)
{
    if (r == NVAPI_OK) return true;
    if (s.failures++ < 8) { NvAPI_ShortString text = {}; NvAPI_GetErrorMessage(r, text); Log("reflex: %s failed: %d (%s)", what, (int)r, text); }
    return false;
}
bool Apply()
{
    NV_SET_SLEEP_MODE_PARAMS p = {}; p.version = NV_SET_SLEEP_MODE_PARAMS_VER;
    p.bLowLatencyMode = s.mode >= 1; p.bLowLatencyBoost = s.mode >= 2; p.bUseMarkersToOptimize = s.d.markersOptimize;
    p.minimumIntervalUs = s.limit > 0 ? (NvU32)(1e6 / s.limit + 0.5) : 0;
    const bool ok = Ok(NvAPI_D3D_SetSleepMode(s.d.device, &p), "NvAPI_D3D_SetSleepMode");
    Log("reflex: sleep mode: low latency %d, boost %d, frame interval at least %u us (%.1f a second; 0: no limit), markers used to optimise %d: %s",
        (int)p.bLowLatencyMode, (int)p.bLowLatencyBoost, (unsigned)p.minimumIntervalUs, s.limit, (int)p.bUseMarkersToOptimize, ok ? "accepted" : "refused");
    return ok;
}
void Add(int field, unsigned long long from, unsigned long long to) { if (from && to >= from && to - from < 2000000ull) { s.sum[field] += (double)(to - from) / 1000.0; ++s.count[field]; } }   // microseconds; two seconds and more is a hitch or a stale stamp
#endif

}   // namespace

#ifdef F4REFLEX_NVAPI

bool Init(const InitDesc& desc)
{
    if (s.up) return true;
    s.d = desc; if (!desc.device) return false;
    NvAPI_Status r = NvAPI_Initialize();
    if (r != NVAPI_OK) { NvAPI_ShortString text = {}; NvAPI_GetErrorMessage(r, text); Log("reflex: NvAPI did not initialise: %d (%s); no NVIDIA driver here?", (int)r, text); return false; }
    { NvU32 version = 0; NvAPI_ShortString branch = {}; if (NvAPI_SYS_GetDriverAndBranchVersion(&version, branch) == NVAPI_OK) Log("reflex: NvAPI initialised, driver %u.%02u (%s)", version / 100, version % 100, branch); }
    s.mode = desc.mode < 0 ? 0 : desc.mode > 2 ? 2 : desc.mode; s.limit = desc.limitFps > 0 ? desc.limitFps : 0; s.failures = 0;
    s.d.device->AddRef(); if (s.d.queue) s.d.queue->AddRef();
    if (!Apply()) { if (s.d.queue) s.d.queue->Release(); s.d.device->Release(); s.d.device = nullptr; s.d.queue = nullptr; NvAPI_Unload(); return false; }
    { std::lock_guard<std::mutex> hold(s.statLock); s.lastReport = 0; for (int i = 0; i < kFields; ++i) { s.sum[i] = 0; s.count[i] = 0; } s.pcMax = 0; s.sleepSum = 0; s.sleepCount = 0; }
    s.up = true; return true;
}

void Shutdown()
{
    if (!s.up) return;
    s.up = false;
    NV_SET_SLEEP_MODE_PARAMS p = {}; p.version = NV_SET_SLEEP_MODE_PARAMS_VER; NvAPI_D3D_SetSleepMode(s.d.device, &p);   // the driver keeps the mode per device: leave it as found
    if (s.d.queue) s.d.queue->Release(); s.d.device->Release(); s.d.device = nullptr; s.d.queue = nullptr;
    NvAPI_Unload();
}

bool Active() { return s.up; }

void SetMode(int mode) { mode = mode < 0 ? 0 : mode > 2 ? 2 : mode; if (!s.up || mode == s.mode) return; s.mode = mode; Apply(); }

void SetLimit(double framesPerSecond)
{
    if (framesPerSecond < 0) framesPerSecond = 0;
    if (!s.up || (framesPerSecond > s.limit ? framesPerSecond - s.limit : s.limit - framesPerSecond) < 0.05) return;
    s.limit = framesPerSecond; Apply();
}

unsigned long long BeginFrame()
{
    if (!s.up) return 0;
    const double t = Now();
    Ok(NvAPI_D3D_Sleep(s.d.device), "NvAPI_D3D_Sleep");
    { const double ms = (Now() - t) * 1000.0; std::lock_guard<std::mutex> hold(s.statLock); s.sleepSum += ms; ++s.sleepCount; }
    const unsigned long long id = ++s.frame;
    MarkFrame(SimulationStart, id);
    return id;
}

unsigned long long FrameId() { return s.frame.load(std::memory_order_relaxed); }

void Mark(Marker marker) { MarkFrame(marker, s.frame.load(std::memory_order_relaxed)); }

void MarkFrame(Marker marker, unsigned long long frame)
{
    if (!s.up || !frame) return;
    NV_LATENCY_MARKER_PARAMS p = {}; p.version = NV_LATENCY_MARKER_PARAMS_VER; p.frameID = frame; p.markerType = (NV_LATENCY_MARKER_TYPE)marker;
    Ok(NvAPI_D3D_SetLatencyMarker(s.d.device, &p), "NvAPI_D3D_SetLatencyMarker");
}

void MarkAsync(Marker marker, unsigned long long frame, unsigned long long presentId)
{
    if (!s.up || !frame || !s.d.queue) return;
    NV_ASYNC_FRAME_MARKER_PARAMS p = {}; p.version = NV_ASYNC_FRAME_MARKER_PARAMS_VER; p.frameID = frame; p.markerType = (NV_LATENCY_MARKER_TYPE)marker; p.presentFrameID = presentId;
    Ok(NvAPI_D3D12_SetAsyncFrameMarker(s.d.queue, &p), "NvAPI_D3D12_SetAsyncFrameMarker");
}

bool NotifyOutOfBandQueue(int type) { return s.up && s.d.queue && Ok(NvAPI_D3D12_NotifyOutOfBandCommandQueue(s.d.queue, (NV_OUT_OF_BAND_CQ_TYPE)type), "NvAPI_D3D12_NotifyOutOfBandCommandQueue"); }

void Poll()
{
    if (!s.up) return;
    static NV_LATENCY_RESULT_PARAMS r;   // 16 KB: not on the stack of whoever calls; one polling thread (see the header)
    memset(&r, 0, sizeof r); r.version = NV_LATENCY_RESULT_PARAMS_VER;
    if (!Ok(NvAPI_D3D_GetLatency(s.d.device, &r), "NvAPI_D3D_GetLatency")) return;
    std::lock_guard<std::mutex> hold(s.statLock);
    unsigned long long newest = s.lastReport;
    for (const auto& f : r.frameReport) {
        if (!f.frameID || f.frameID <= s.lastReport || !f.simStartTime || !f.gpuRenderEndTime) continue;
        if (f.frameID > newest) newest = f.frameID;
        const unsigned before = s.count[kPc];
        Add(kPc, f.simStartTime, f.gpuRenderEndTime); Add(kInput, f.inputSampleTime, f.gpuRenderEndTime);
        Add(kGame, f.simStartTime, f.osRenderQueueStartTime); Add(kRender, f.osRenderQueueStartTime, f.gpuRenderEndTime);
        Add(kToPresent, f.simStartTime, f.presentStartTime); Add(kSim, f.simStartTime, f.simEndTime); Add(kSubmit, f.renderSubmitStartTime, f.renderSubmitEndTime); Add(kPresent, f.presentStartTime, f.presentEndTime);
        Add(kDriver, f.driverStartTime, f.driverEndTime); Add(kQueue, f.osRenderQueueStartTime, f.osRenderQueueEndTime); Add(kGpu, f.gpuRenderStartTime, f.gpuRenderEndTime);
        s.sum[kGpuActive] += f.gpuActiveRenderTimeUs / 1000.0; ++s.count[kGpuActive];
        if (f.gpuFrameTimeUs && f.gpuFrameTimeUs < 2000000u) { s.sum[kFrame] += f.gpuFrameTimeUs / 1000.0; ++s.count[kFrame]; }
        s.sum[kAi] += f.aiFrameTimeUs / 1000.0; ++s.count[kAi];
        if (s.count[kPc] != before) { const double pc = (double)(f.gpuRenderEndTime - f.simStartTime) / 1000.0; if (pc > s.pcMax) s.pcMax = pc; }
    }
    s.lastReport = newest;
}

bool GetLatency(Latency* out, bool reset)
{
    if (!out) return false;
    *out = Latency(); if (!s.up) return false;
    std::lock_guard<std::mutex> hold(s.statLock);
    auto mean = [](int i) { return s.count[i] ? s.sum[i] / s.count[i] : 0.0; };
    out->frames = s.count[kPc]; out->pcMs = mean(kPc); out->inputMs = mean(kInput); out->gameMs = mean(kGame); out->renderMs = mean(kRender);
    out->simMs = mean(kSim); out->submitMs = mean(kSubmit); out->presentMs = mean(kPresent); out->driverMs = mean(kDriver); out->queueMs = mean(kQueue);
    out->gpuMs = mean(kGpu); out->gpuActiveMs = mean(kGpuActive); out->frameMs = mean(kFrame); out->aiMs = mean(kAi); out->toPresentMs = mean(kToPresent); out->pcMaxMs = s.pcMax;
    if (reset) { for (int i = 0; i < kFields; ++i) { s.sum[i] = 0; s.count[i] = 0; } s.pcMax = 0; }
    return out->frames != 0;
}

bool GetStatus(Status* out)
{
    if (!out) return false;
    *out = Status(); if (!s.up) return false;
    NV_GET_SLEEP_STATUS_PARAMS p = {}; p.version = NV_GET_SLEEP_STATUS_PARAMS_VER;
    if (!Ok(NvAPI_D3D_GetSleepStatus(s.d.device, &p), "NvAPI_D3D_GetSleepStatus")) return false;
    out->lowLatency = p.bLowLatencyMode != 0; out->fsVrr = p.bFsVrr != 0; out->vsyncOn = p.bCplVsyncOn != 0; out->useGameSleep = p.bUseGameSleep != 0;
    out->fullscreenIFlip = p.bFullscreenIFlip != 0; out->sleepIntervalUs = p.sleepIntervalUs; out->fgMultiplier = p.fgMultiplier;
    return true;
}

double SleepMs(bool reset)
{
    std::lock_guard<std::mutex> hold(s.statLock);
    const double ms = s.sleepCount ? s.sleepSum / s.sleepCount : 0; if (reset) { s.sleepSum = 0; s.sleepCount = 0; } return ms;
}

unsigned long long Failures() { return s.failures.load(); }

#else   // built without NvAPI

bool Init(const InitDesc& desc) { s.d = desc; Log("reflex: this build has no NvAPI (the SDK folder was not there when it was built); off"); return false; }
void Shutdown() {}
bool Active() { return false; }
void SetMode(int) {}
void SetLimit(double) {}
unsigned long long BeginFrame() { return 0; }
unsigned long long FrameId() { return 0; }
void Mark(Marker) {}
void MarkFrame(Marker, unsigned long long) {}
void MarkAsync(Marker, unsigned long long, unsigned long long) {}
bool NotifyOutOfBandQueue(int) { return false; }
void Poll() {}
bool GetLatency(Latency* out, bool) { if (out) *out = Latency(); return false; }
bool GetStatus(Status* out) { if (out) *out = Status(); return false; }
double SleepMs(bool) { return 0; }
unsigned long long Failures() { return 0; }

#endif

}   // namespace f4reflex

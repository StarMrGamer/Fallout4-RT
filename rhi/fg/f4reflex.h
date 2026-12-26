// NVIDIA Reflex low latency for the Direct3D 12 path, through NvAPI directly (no Streamline, no Reflex SDK).
// See docs\port\CHANGES.md 3.10; dev notes frame_generation.md, section 11 (stage 4), for the reasoning and the measurements.
//
// What the driver is given: once a frame, at the very start, a sleep point (NvAPI_D3D_Sleep: the driver holds the
// frame there as long as the graphics card would otherwise let it queue, and applies the frame-rate limit there too);
// and time markers through the frame, from which it reports where the time went (NvAPI_D3D_GetLatency).
// Nothing here knows about the game, rhi\native or f4fg; rhi\fg\test\fgtest.cpp uses it as it stands.
// Built without NvAPI (no F4REFLEX_NVAPI: the SDK was not found by the build script) every call does nothing and Init
// returns false.
#pragma once
#include <d3d12.h>

namespace f4reflex {

struct InitDesc {
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* queue = nullptr;          // the queue the swap chain presents on (async markers are given per queue)
    int mode = 1;                                 // 0: markers and statistics only, 1: low latency, 2: low latency with boost
    double limitFps = 0;                          // rendered frames a second the sleep point lets through; 0: no limit
    bool markersOptimize = false;                 // NV_SET_SLEEP_MODE_PARAMS::bUseMarkersToOptimize
    void (*log)(const char* line) = nullptr;
};

// The driver's marker types this module sends (the values are NvAPI's NV_LATENCY_MARKER_TYPE).
enum Marker { SimulationStart = 0, SimulationEnd = 1, RenderSubmitStart = 2, RenderSubmitEnd = 3, PresentStart = 4, PresentEnd = 5,
              InputSample = 6, OutOfBandPresentStart = 11, OutOfBandPresentEnd = 12 };

bool Init(const InitDesc& desc);                  // false: no NvAPI, not an NVIDIA device, or the driver refused the sleep mode (logged)
void Shutdown();
bool Active();

void SetMode(int mode);                           // as InitDesc::mode; may be called between frames
void SetLimit(double framesPerSecond);            // 0: none. Told to the driver only when it changes

// The start of a frame, before input is read: sleeps as the driver sees fit, then starts frame id + 1 and marks
// SimulationStart. Returns the new frame's id (0 when not active). Call from one thread only, once a frame.
unsigned long long BeginFrame();
unsigned long long FrameId();                     // the id BeginFrame gave last
void Mark(Marker marker);                         // for the current frame, from the thread that called BeginFrame
void MarkFrame(Marker marker, unsigned long long frame);
// From a thread that presents on its own (frame generation): NvAPI_D3D12_SetAsyncFrameMarker on the queue.
// `frame`: the id of the rendered frame the picture belongs to; `presentId`: a number that grows with every picture presented.
void MarkAsync(Marker marker, unsigned long long frame, unsigned long long presentId);
// NvAPI_D3D12_NotifyOutOfBandCommandQueue on the queue (type: NvAPI's NV_OUT_OF_BAND_CQ_TYPE; 1 = present, 3 = render and present).
// An experiment of the test only (section 11.3 of the document): the queue this module is given also carries the rendering.
bool NotifyOutOfBandQueue(int type);

// Averages over the driver's frame reports that arrived since the last call with reset = true. Poll() fetches the
// reports (the driver keeps 64 frames; call it at least every 60 frames, from any one thread).
struct Latency {
    unsigned frames = 0;                          // reports the averages are over; 0: nothing yet (the driver starts after about 90 frames)
    double pcMs = 0;                              // simulation start to the end of the frame's work on the graphics card ("PC latency" without the display)
    double inputMs = 0;                           // the same from the input sample marker (0: no such marker reached the driver)
    double gameMs = 0;                            // simulation start to the frame entering the system's render queue
    double renderMs = 0;                          // entering the render queue to the end of its work on the card ("render latency")
    double simMs = 0, submitMs = 0, presentMs = 0, driverMs = 0, queueMs = 0, gpuMs = 0, gpuActiveMs = 0, frameMs = 0;
    double aiMs = 0;                              // the driver's "frame generation time" (0 unless the driver saw generated frames)
    double toPresentMs = 0;                       // simulation start to the present start marker: the frame's way through the program itself
    double pcMaxMs = 0;
};
void Poll();
bool GetLatency(Latency* out, bool reset);

struct Status { bool lowLatency = false, fsVrr = false, vsyncOn = false, useGameSleep = false, fullscreenIFlip = false; unsigned sleepIntervalUs = 0, fgMultiplier = 0; };
bool GetStatus(Status* out);
double SleepMs(bool reset);                       // average time BeginFrame spent in the driver's sleep since the last reset
unsigned long long Failures();                    // NvAPI calls that returned an error so far

}   // namespace f4reflex

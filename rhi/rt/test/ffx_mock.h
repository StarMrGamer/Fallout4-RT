// What the stand-in for AMD's Ray Regeneration library (ffx_mock.cpp) noticed, for the test programs: they take these two functions
// from the loader's DLL itself, which AMD's does not have (then there is nothing to report).
#pragma once
#include <windows.h>

struct FfxMockReport {
    unsigned calls, resets, width, height;      // of the context, so far; the size of its last call
    // of the last call whose numbers the graphics card has written
    double pixels, outside;                     // inside the depth bounds, and not (the sky)
    double compared;                            // pixels whose motion vector could be compared (a frame before, on the picture then)
    double motion, motionMean, motionFar, motionMost;   // mean length of the motion vectors; how far off they are from the matrices': mean (each at most 1), share off by more than a quarter pixel, the most; in pixels
    double depthFar;                            // share whose depth difference is off by more than 1 % of the depth
    double guides, albedos;                     // pixels with a depth, motion vector, normal, roughness, material or albedo outside its range
    double normals;                             // share of smooth surfaces whose normal is the one the depth gives (within 18 degrees)
    double signalBad[4], signalFree[4], signalFrames[4];   // by signal, in the order of the call's chain: values out of range; share of rays that met nothing; mean frames in the running mean
};
typedef int (*PfnFfxMockReport)(unsigned signals, FfxMockReport* out);        // the context with these signals; 0: there is none
typedef int (*PfnFfxMockComplaints)(char* text, int size);                     // breaches of AMD's rules since the last question, one a line; returns how many

// The graphics card is done with the frame when this is asked.
inline bool FfxMockAsk(unsigned signals, FfxMockReport& r)
{
    static const PfnFfxMockReport f = [] { const HMODULE m = GetModuleHandleA("amd_fidelityfx_loader_dx12.dll"); return m ? (PfnFfxMockReport)(void*)GetProcAddress(m, "ffxMockReport") : nullptr; }();
    r = {}; return f && f(signals, &r);
}
inline int FfxMockComplaints(char* text, int size)
{
    static const PfnFfxMockComplaints f = [] { const HMODULE m = GetModuleHandleA("amd_fidelityfx_loader_dx12.dll"); return m ? (PfnFfxMockComplaints)(void*)GetProcAddress(m, "ffxMockComplaints") : nullptr; }();
    if (size) text[0] = 0; return f ? f(text, size) : -1;
}

// f4cull_core: feedback occlusion culling on a Direct3D 12 device (docs/port/CHANGES.md 3.1; dev notes native_culling.md, "C3 as built").
// Knows nothing of the game or of the layer: f4rhi.dll drives it through rhi\cull\f4cull_glue.inl, the offline test
// (rhi\cull\test) drives the same code with a synthetic scene. One thread calls it (the game's main thread).
//
// A frame:
//   BeginFrame(eye)      takes finished read-backs (never waits for the graphics card), opens the frame's bound table
//   Batch(...)           per culler: copies the bounds, clears the "visible" byte of objects it can prove hidden
//   Restore()            sets the cleared bytes again (after the caller has used them)
//   Resolve(depth, ...)  records and submits a list of its own: depth pyramid, test of all the frame's bounds, copy
//                        of the answers into a read-back buffer of a ring
// An object is hidden in frame M only if: the newest read-back (of frame N < M, at most maxAge frames old) tested this
// very object with this very bound; that test and the `frames - 1` before it all said hidden; and the test's level
// covers the distance the camera moved between N and M plus `margin` (see cull_test.hlsl for what a level proves).
// New, moved and re-entering objects are visible.
#pragma once
#include <d3d12.h>
#include "../native/f4cull.h"

namespace f4cull {

enum { kLevels = 6, kRing = 4, kMaxObjects = 1 << 17 };

struct Config {
    int mode = 0;                 // 0 off; 1 hide; 2 count what would be hidden and hide nothing
    int frames = 3;               // consecutive hidden answers before an object is hidden
    float margin = 1.0f;          // world units added to the camera's measured move (moving occluders, start of a move)
    float levelBase = 1.0f;       // the camera move the first level covers; each further level covers twice as much
    float gapPixels = 0.5f;       // an edge that would open to more than this is taken as a hole
    float capPixels = 96.0f;      // no level looks farther than this around the bound's rectangle
    float silhouette = 0.05f;     // rule (c): no hiding where neighbouring depth pixels differ in view distance by more than this factor - 1 (0: off)
    float guardPixels = 1.0f;     // every bound's screen rectangle is widened by this (at least 1). More: an occluder may move that many pixels a frame before something behind it shows late
    int edge = 1;              // 0: rule (b) of cull_test.hlsl off (for measuring what it is worth)
    int maxAge = 3;               // a read-back older than this many frames hides nothing
    int delay = 1;                // an answer is not taken before it is this many frames old (2, 3: test of a slow read-back)
    unsigned typeMask = 0;        // with typeOffset: geometry types that may be hidden (bit n: type n)
    unsigned typeOffset = 0;      // objects are BSGeometry: byte at this offset is the type, pointer at skinOffset the
    unsigned skinOffset = 0;      //   skin instance (never hidden when set). 0: objects are opaque keys, all may be hidden
    int keepInterval = 0;         // > 0: KeepAlive() lists each hidden object when it becomes hidden and every so many frames
};

struct Stats {
    unsigned long long frames, resolves, noRing, noAnswer;      // frames begun; lists submitted; frames with no free ring entry; frames whose newest answer was missing or too old
    unsigned long long candidates, tested, hidden, wouldHide;   // in-frustum entries seen; bounds sent to the test; bytes cleared; (mode 2) bytes that would have been
    unsigned long long late, lateArea, lateAreaMax;             // objects hidden in a frame whose own test then said visible; their rectangles in pixels
    unsigned long long revealed;                                 // hidden last frame, drawn this frame though the last test still says hidden from where it was taken (the margin at work)
    unsigned long long moved, fresh, capped;                     // bound changed; first sight or re-entry; entries past kMaxObjects (not tested)
    unsigned long long ageSum, ageFrames;                        // read-back age in frames, summed over frames that had an answer
    unsigned long long level[2 + kLevels];                       // answers by level
    double batchMs, beginMs, resolveMs, gpuMs; unsigned long long gpuSamples;   // calling-thread time in Batch / BeginFrame / Resolve; GPU time of the list
    unsigned slots;
};

struct ResolveArgs {
    ID3D12Resource* depth;            // the frame's depth buffer
    DXGI_FORMAT viewFormat;           // R24_UNORM_X8_TYPELESS for D24S8, R32_FLOAT for D32
    D3D12_RESOURCE_STATES state;      // the state it is in and is returned in
    unsigned width, height;           // the rendered rectangle (top left)
    const float* worldToClip;         // 16 floats, row-major, for column vectors: clip = M * (world - posAdjust)
    float posAdjust[3];
    float depthOffset, depthScale;    // stored depth = depthOffset + depthScale * NDC depth (the game: 0.01, 0.99)
};

bool Init(ID3D12Device* device, ID3D12CommandQueue* queue, const Config& config, void (*log)(const char*));
void Shutdown();                      // waits for its lists
void BeginFrame(const float* eye);
unsigned Batch(const F4CullBatch* batch);
void Restore();
void Forget();                        // no frame for a while: nothing is hidden until a new answer is in
bool Resolve(const ResolveArgs& args);
bool FrameOpen();                     // a frame was begun and not yet resolved
void Wait();                          // test only: waits until every submitted list has finished
bool DebugReadPyramid(unsigned mip, float* out, unsigned* width, unsigned* height);   // test only: a level as 4 floats a texel (out null: the size only)
void GetStats(Stats* out, bool reset);
const Config& GetConfig();
void* const* KeepAlive(unsigned* count);   // objects hidden in this frame that are due (keepInterval); valid until the next BeginFrame

}

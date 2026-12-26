// NVIDIA's NRD denoisers (SIGMA for shadows, ReLAX for radiance) behind the ray tracing passes of this folder, on
// the project's own Direct3D 12 device: no NRI, no NRD integration layer. NRD says which compute shaders to run on
// which textures (its "dispatch descriptions"); this file makes the textures, pipelines and descriptors and runs them.
// Design, conventions, costs, how to build NRD: docs\port\rt_nrd.md. Checks R6, R10.
//
// Optional at build time. With F4RHI_NRD defined (rhi\build.ps1 -Nrd; needs the NRD SDK's headers and a built NRD
// library) the class works; without it everything compiles and Available() is false, Init fails with a message.
//
// One Denoiser serves several signals, each its own NRD denoiser with its own history:
//     rtnrd::Signal sig[] = { { rtnrd::SIGMA_SHADOW_TRANSLUCENCY, 1 },      // 0: the sun, full resolution
//                             { rtnrd::RELAX_DIFFUSE, 2 },                  // 1: indirect light, half resolution
//                             { rtnrd::SIGMA_SHADOW, 1 } };                 // 2: a local light's shadow
//     den.Init(device, width, height, sig, 3);
// A frame, between rtp::Passes::Begin and End (the passes' root signature and heap are bound again on return):
//     den.Begin(list, passes, camera);                       // NRD's guides: view depth, normal + roughness, motion
//     den.Shadow(list, passes, 0, shadowArgs, destination);  // -> rgb = share of light arriving
//     den.Radiance(list, passes, 1, radianceArgs, destination);
// Inputs must be in NON_PIXEL_SHADER_RESOURCE, destinations in UNORDERED_ACCESS; both are left so.
// rtp::Passes does all of this itself for its sun shadows and indirect light when Passes::nrd is set (rt_passes.h).
#pragma once
#include <d3d12.h>
#include <wrl/client.h>

namespace rtp { class Passes; }
namespace rtnrd {

enum Kind : UINT {
    SIGMA_SHADOW,               // one light's shadow, white (R8 inside NRD)
    SIGMA_SHADOW_TRANSLUCENCY,  // the same, coloured where the light came through glass
    RELAX_DIFFUSE,              // radiance on a diffuse lobe + hit distance
    RELAX_DIFFUSE_SPECULAR,     // two radiance textures, one a lobe (needs roughness in the guides: Camera::roughness)
    KIND_COUNT
};
struct Signal { Kind kind; UINT ratio; };   // ratio: the game's pixels a pixel of the signal, 1 or 2 (pixel q of the signal is the game's pixel q * ratio)

struct Camera {                    // the same matrices rtp::Constants carries
    float clipToWorld[16];         // row-major, column vectors: (ndc x, ndc y, depth with depthMin taken out, 1) -> scene space. Unjittered.
    float worldToPrevClip[16];     // this frame's scene space -> last frame's clip space
    UINT  frame = 0;               // goes up by one a frame; a signal that did not run in frame - 1 starts without history
    bool  reset = false;           // nothing of last frame is to be trusted (first frame, a cut, a new cell)
    float frameMs = 0;             // time since the last frame; 0: NRD measures it itself
    // The part of the game's textures that was drawn (the game under an upscaler draws into the top-left renderW x
    // renderH of full-size targets; rtp::Constants::size). 0: all of Init's size. It may not exceed Init's size (Begin
    // then returns false); NRD works on that corner only (its rectSize) and the motion vectors are fractions of it.
    // rtp::Passes starts every history afresh when it changes, NRD's with them (Camera::reset).
    UINT  renderW = 0, renderH = 0;
    // Where the signals were sampled within the pixel, in pixels of the drawn rectangle, each within -0.5..0.5: the
    // signal of pixel p belongs to the point the UNJITTERED matrices put at p + 0.5 + jitter (NRD's cameraJitter; last
    // frame's is remembered here). The traces of this folder rebuild each pixel's point with the jittered matrix
    // (rtp::Constants::clipToWorld: the point that was drawn at the pixel's centre), and rtp::Constants::jitter says a
    // point at unjittered position p is drawn at p + jitter: so this is MINUS rtp::Constants::jitter, and clipToWorld
    // above is that matrix with the jitter taken out (Denoiser::Unjitter). rtp::Passes does both. Measured against
    // not telling NRD and against the other sign: docs\port\integration_w3.md.
    float jitter[2] = { 0, 0 };
    UINT  shadingNormal = 0;               // bit 0: the guides of ratio 1, bit 1: those of ratio 2, take IN_NORMAL_ROUGHNESS from the game's normal target (bump-mapped) instead of rtp::Passes::Geo()
    ID3D12Resource* roughness = nullptr;   // optional, full resolution, linear roughness in r; null: every surface is fully rough
};
struct ShadowArgs {
    ID3D12Resource* trace = nullptr;   // RGBA16F at the signal's size: rgb = light through, a = penumbra (rt_nrd_pack.hlsli)
    float toLight[3] = { 0, 0, 0 };    // unit vector to the sun for a light at infinity; zeros for a local light
    UINT  frames = 5;                  // frames SIGMA's stabilisation spans (0..7; 0: spatial filter only)
    const char* label = nullptr;       // what the timing marks of this signal start with (default "nrd shadow")
};
struct RadianceArgs {
    ID3D12Resource* diffuse = nullptr;    // RGBA16F at the signal's size: rgb = radiance (without the surface's colour), a = hit distance in scene units (0: no hit)
    ID3D12Resource* specular = nullptr;   // the same for the specular lobe (RELAX_DIFFUSE_SPECULAR)
    UINT  frames = 30, fastFrames = 6;    // ReLAX's history and its fast history (most frames accumulated; at most 255)
    UINT  atrous = 5;                     // its filter iterations (2..8)
    float prepassBlur = 30;               // pixels (NRD's default); 0 switches ReLAX's pre-pass off
    bool  antiFirefly = false;
    const char* label = nullptr;          // as ShadowArgs::label (default "nrd radiance")
};

class Denoiser {
public:
    Denoiser(); ~Denoiser();
    Denoiser(const Denoiser&) = delete; Denoiser& operator=(const Denoiser&) = delete;
    static bool Available();            // this build has NRD
    static const char* Version();       // "4.18.1, normals R10G10B10A2, roughness linear" or "none"
    // width, height: the size of NRD's own textures (its pools, the guides, the signals' packed inputs and outputs): at
    // least the drawn rectangle (Camera::renderW), and no more is needed, whatever the size of the game's targets and of
    // the passes' textures (those are only read and written pixel by pixel). So under an upscaler give the RENDERED
    // size and call Init again when the rectangle changes (memory: docs\port\integration_w3.md).
    // false: see Error(). Waits for nothing: the caller must not have the old textures in flight when it calls this again.
    bool Init(ID3D12Device* device, UINT width, UINT height, const Signal* signals, UINT count);
    UINT Width() const; UINT Height() const;   // Init's
    const char* Error() const;
    bool Ready() const;
    float unitsPerMetre = 70.0f;        // the game's unit is 1.428 cm; NRD's defaults are in metres
    float denoisingRange = 400000.0f;   // scene units: beyond this view depth NRD leaves pixels alone
    float disocclusion = 0.01f;         // CommonSettings::disocclusionThreshold (0.01..0.02; relative depth difference)

    // Once a frame after rtp::Passes::Begin: writes the guides of every resolution in use and gives NRD the camera.
    bool Begin(ID3D12GraphicsCommandList4* list, rtp::Passes& passes, const Camera& camera);
    // dest: RGBA16F (any float4 format) at the signal's size; rgb = share of the light arriving, a = 1.
    bool Shadow(ID3D12GraphicsCommandList4* list, rtp::Passes& passes, UINT signal, const ShadowArgs& args, ID3D12Resource* dest);
    // dest: rgb = denoised radiance, a = frames of history. destSpecular only for RELAX_DIFFUSE_SPECULAR.
    bool Radiance(ID3D12GraphicsCommandList4* list, rtp::Passes& passes, UINT signal, const RadianceArgs& args, ID3D12Resource* dest, ID3D12Resource* destSpecular = nullptr);

    // For tests: the guides of a resolution (0 view depth, 1 normal + roughness, 2 motion), null when not in use.
    ID3D12Resource* Guide(UINT ratio, UINT which) const;
    UINT64 TextureBytes() const;        // what Init allocated (NRD's pools, the guides, the signals' textures)
    UINT Dispatches() const;            // NRD dispatches run since the last Begin

    // The camera NRD is given, worked out from the two matrices (exposed for the test): all row-major 4 x 4 for
    // column vectors. False when clipToWorld is not a perspective projection.
    struct Views { double worldToView[16], viewToClip[16], worldToViewPrev[16], viewToClipPrev[16]; double wScale; };
    static bool Decompose(const Camera& camera, Views& out);
    // rtp::Constants::clipToWorld (the projection's jitter in) to the matrix without it. jitter: rtp::Constants::jitter,
    // pixels of the w x h rendered rectangle, x right, y down, a point at unjittered position p drawn at p + jitter.
    static void Unjitter(const float* clipToWorld, const float* jitter, UINT w, UINT h, float* out);

private:
    struct Impl; Impl* p_;
};

}

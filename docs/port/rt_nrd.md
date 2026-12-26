# NVIDIA NRD behind the ray tracing passes (`F4RHI_RTDENOISE=nrd`)

Branch `w3-nrd`, 2026-12-24. Checks R6 (denoising) and R10 (indirect light) in `BASELINE_CHECKS.md`.

NRD (NVIDIA Real-time Denoisers, v4.18.1, commit 8f54396, sources at `<toolchain folder>\nrd`, NVIDIA RTX SDKs licence)
gives two things the passes of `rhi\rt` need more of than their own denoiser has: SIGMA, a shadow denoiser that
works from one ray a pixel and the distance to the occluder, and ReLAX, a radiance denoiser made for ReSTIR-style
signals. This document is the wrapper that puts them on the project's Direct3D 12 device, what was and was not
verified, what it measures against the passes' own denoiser, and what the lights branch (`w3-lights`) would call.

## 1. Where this stands

Everything below is at **3840x2160**, the project's baseline, on the RTX 5090.

| | state |
|---|---|
| **NRD itself** | **built**: `<toolchain folder>\nrd_build\NRD.lib` (4.5 MB, static) by `rhi\rt\nrd\build_nrd.ps1`, with MathLib v11 (MIT licence) at `<toolchain folder>\mathlib` |
| Wrapper `rhi\rt\rt_nrd.{h,cpp,hlsl}`, `rhi\rt\rt_nrd_pack.hlsli` | runs against the real library; all its checks pass (section 6) |
| `rtp::Passes` routes the sun shadows and the indirect light through it | run offline against the real library; falls back to the own denoiser on any failure |
| The drawn part smaller than the textures (the game under DLSS: 2560x1440 in the corner of 3840x2160 targets, jittered) | handled and tested (section 5, section 6) |
| `F4RHI_RTDENOISE=nrd` in `f4rhi.cpp` | the DLL builds and links NRD (`rhi\build.ps1 -Nrd`, 6.3 MB against 3.5 MB); 112 PASS with and without workers; **not run in the game** |
| Own denoiser against NRD (`rt_test.exe -nrd`) | real numbers, section 6; the verdict a signal, section 7 |
## 2. What NRD's build needs

`<toolchain folder>\nrd\CMakeLists.txt` fetches three things at configure time (`FetchContent`). One is needed:

| dependency | URL (as pinned by NRD's CMakeLists.txt) | needed? |
|---|---|---|
| **MathLib** v11 | `https://github.com/NVIDIA-RTX/MathLib/archive/refs/tags/v11.zip` | **Yes**, and it is at `<toolchain folder>\mathlib` (`ml.h`, `ml.hlsli`, `Guts\`; MIT licence). Every NRD shader includes `ml.hlsli`, NRD's C++ includes both. Header only: its own CMake file declares an interface library with one include folder, so nothing of it is compiled by itself |
| ShaderMake (commit d7550f0) | `https://github.com/NVIDIA-RTX/ShaderMake/archive/d7550f0fc69e724461eafbb0462467f2bec1b708.zip` | **No.** It only runs dxc over the permutations of `Shaders\Shaders.cfg` and packs the results. `build_nrd.ps1` calls the installed dxc directly (159 permutations of 31 shaders, 8 s) and writes its own headers and its own `ShaderMake/ShaderBlob.h` (the two declarations NRD's sources use) |
| NRI (commit 520ffb5) | `https://github.com/NVIDIA-RTX/NRI/archive/520ffb5fc3e3604e14f8d345eb9279fb7ad9f058.zip` | **No.** Only with `NRD_NRI=ON`; the wrapper drives NRD's dispatch descriptions itself |
| CMake 3.30 | (inside the Visual Studio Build Tools) | **No**, `build_nrd.ps1` uses cl, lib and dxc |

Neither folder is in the repository and nothing of them is copied into it.
## 3. Building

```
# once: NRD.lib (static, /MT, DXIL only) into <toolchain folder>\nrd_build (done on this machine)
powershell -File rhi\rt\nrd\build_nrd.ps1            # -List prints the shader permutations and stops

# the offline test against the real library (without NRD.lib this links the stand-in and says so)
powershell -File rhi\rt\test\build.ps1 -Nrd -Run     # the 44 checks, then rt_test.exe -nrd at 3840x2160 and at 2560x1440 inside 3840x2160

# the DLL with NRD in it
powershell -File rhi\build.ps1 -Nrd                  # stops with a message if NRD.lib is not there
```

- `rhi\build.ps1` **without** `-Nrd` builds the DLL as before: `rt_nrd.cpp` compiles to stubs,
  `rtnrd::Denoiser::Available()` is false, nothing of the SDK is read. Checked on this branch: DLL builds,
  `rhi\test_native.ps1` 112 PASS with and without workers, `rhi\rt\test\build.ps1 -Run` ALL PASSED (44 checks, now at 3840x2160).
- **Nothing to deploy.** NRD is linked statically into `f4rhi.dll`; there is no `NRD.dll`. The DLL grows from
  3.5 to 6.3 MB (the embedded shaders). Nothing of the SDK is copied into the repository; `<toolchain folder>\nrd` is only read.
- `build_nrd.ps1` writes only into `-Out` (`NRD.lib`, `gen\NRDConfig.hlsli` and a copy in `gen\Shaders`, `gen\ShaderMake\ShaderBlob.h`,
  `shaders\*.dxil.h`, objects). NRD's CMake would write `NRDConfig.hlsli` into the SDK's `Shaders` folder; here it
  is generated beside the build and put on the include path. `rhi\rt\nrd\prepare.ps1` (called by both build
  scripts) copies that file's encodings so that `rt_nrd.hlsl` packs normals the way the library unpacks them, and
  `rt_nrd.cpp` refuses a library whose encodings or version differ.
- Options are NRD's CMake defaults: normals `R10_G10_B10_A2_UNORM`, roughness linear, checkerboard and the optional
  inputs compiled in, no viewport offset, DXIL only.
- Two things had to be put right on the first real run: dxc's flag is `-Qstrip_reflect`, and NRD's `Resources\Version.h`
  includes `../Shaders/NRDConfig.hlsli` relative to an include folder, so the generated file is also written to
  `gen\Shaders` with `gen\Resources` on the include path. MathLib needed no flags of its own.

## 4. The wrapper (`rhi\rt\rt_nrd.h`), for whoever adds signals

One `rtnrd::Denoiser`, several **signals**. A signal is one NRD denoiser with its own history, at full or half
resolution. Signals are fixed at `Init`.

```cpp
#include "rt/rt_nrd.h"
rtnrd::Denoiser den;
const rtnrd::Signal sig[] = { { rtnrd::SIGMA_SHADOW_TRANSLUCENCY, 1 },   // 0: the sun (rtp::Passes uses it)
                              { rtnrd::RELAX_DIFFUSE, 2 },               // 1: indirect light, half resolution (rtp::Passes)
                              { rtnrd::SIGMA_SHADOW, 1 },                // 2: e.g. the local lights' visibility
                              { rtnrd::RELAX_DIFFUSE, 1 } };             // 3: e.g. ReSTIR DI's lit radiance
if (!rtnrd::Denoiser::Available() || !den.Init(device, width, height, sig, 4)) { /* den.Error(); use the own denoiser */ }
passes.nrd = &den; passes.nrdShadowSignal = 0; passes.nrdGiSignal = 1;
passes.settings.nrdShadow = passes.settings.nrdGi = true;              // rtp::Passes then runs signals 0 and 1 itself

// each frame, after passes.Begin (which has called den.Begin: the guides are written, NRD has the camera):
rtnrd::ShadowArgs s; s.trace = localShadowTrace; s.frames = 5; s.label = "lights nrd";   // toLight stays 0,0,0 for local lights
den.Shadow(list, passes, 2, s, localShadowDenoised);
rtnrd::RadianceArgs r; r.diffuse = restirRadiance; r.label = "restir nrd";
den.Radiance(list, passes, 3, r, restirDenoised);
```

| | |
|---|---|
| `static bool Available()`, `static const char* Version()` | whether this build has NRD; "4.18.1, normals R10G10B10A2, roughness linear" |
| `bool Init(device, width, height, signals, count)` | makes NRD's instances, pipelines, pools, guides, at the textures' size (the drawn part may be smaller: `Camera::renderW`, `renderH`, each frame). Call again on a size change, with nothing of the old size in flight. `Error()` says why it failed |
| `bool Begin(list, passes, camera)` | once a frame; `rtp::Passes::Begin` calls it when `passes.nrd` is set and one of `nrdShadow`, `nrdGi` is on. Without those, call it yourself after `passes.Begin` with the same matrices (`rtnrd::Camera`: `clipToWorld`, `worldToPrevClip`, `frame`, `reset`, `renderW`, `renderH` = `rtp::Constants::size`) |
| `bool Shadow(list, passes, signal, args, dest)` | `SIGMA_SHADOW` / `SIGMA_SHADOW_TRANSLUCENCY`. In: `args.trace`, RGBA16F at the signal's size, **rgb = light that gets through, a = penumbra radius**. Out: `dest` rgb = share of light arriving, a = 1 |
| `bool Radiance(list, passes, signal, args, dest, destSpecular)` | `RELAX_DIFFUSE` / `RELAX_DIFFUSE_SPECULAR`. In: `args.diffuse` (and `specular`), RGBA16F, **rgb = radiance without the surface's colour, a = hit distance in scene units**. Out: rgb = denoised radiance, a = frames of history NRD holds |
| `unitsPerMetre` (70), `denoisingRange` (400000), `disocclusion` (0.01) | set before `Begin` |
| `Guide(ratio, which)`, `TextureBytes()`, `Dispatches()`, `Decompose()` | for tests |

Rules:

- **States**: inputs in `NON_PIXEL_SHADER_RESOURCE`, destinations in `UNORDERED_ACCESS`; both are left so. On
  return the passes' heap, root signature and bindings are bound again (`rtp::Passes::Restore`), so `Custom`
  passes can follow directly.
- **Once a frame a signal.** A signal that did not run in the previous frame (`Camera::frame` less one), or a frame
  with `Camera::reset`, starts without history: switching a signal off and on is safe. A second call for the same
  signal in one frame restarts it.
- **A `false` return** means nothing was written to `dest`: fall back (the passes do: `Passes::NrdRan()` tells
  which of their two went through NRD). After a failed dispatch the denoiser is no longer `Ready()` until `Init`.
- **The shadow trace's texel**: include `rt_nrd_pack.hlsli`. `a = RtNrdPenumbraSun(distance, tanRadius)` for the
  sun, `RtNrdPenumbraLocal(distanceToOccluder, distanceToLight, lightDiameter)` for a lamp; distance = the
  **nearest** occluder along the one ray (`VisibilityT` in `rt_common.hlsli` returns it together with the light
  through; `kRtNoOccluder` when nothing was hit), **0 when the surface faces away from the light** (no ray), sky
  pixels anything. One ray a pixel: SIGMA is built for that. More rays: rgb the mean, a from the nearest hit.
- **One light a signal** is what SIGMA is made for. For many lights in one signal NRD's README (section "SIGMA",
  the "single-pass" recipe) gives the way and its limits: rgb = sum(L x visibility) / sum(L), a = the
  luminance-weighted mean penumbra radius, through `SIGMA_SHADOW_TRANSLUCENCY`, and multiply the unshadowed
  lighting by the result. That is the shape of a ReSTIR DI visibility signal. For a ReSTIR DI **radiance** signal
  use `RELAX_DIFFUSE`; NRD's README (the paragraphs on MIS / RIS / RESTIR under "NOISY INPUTS", lines 507 to 524
  of this version) sets rules worth reading first: the hit distance of the one chosen light sample must
  not be passed blindly, a hit distance of 0 from ReSTIR in disocclusions must be ignored, and the pre-pass
  (`prepassBlur`) stays on when lobes are picked probabilistically.
- **Roughness**: without `Camera::roughness` every surface is given as fully rough, which is right for diffuse
  signals. `RELAX_DIFFUSE_SPECULAR` needs a full-resolution texture with linear roughness in r.
- **Memory**, measured at 3840x2160: **489 MB** for the sun's `SIGMA_SHADOW_TRANSLUCENCY` at full resolution, the
  indirect light's `RELAX_DIFFUSE` at half, the guides of both resolutions and the signals' own textures. A
  full-resolution `RELAX_DIFFUSE` would add about four times the half-resolution one (NRD's README gives 161 MB at
  2560x1440, so about 360 MB at 3840x2160). The textures are made at the full size also when less is drawn. The
  wrapper does not alias NRD's transient pool with anything, and the passes' own denoiser keeps its textures.
- ReBLUR is not wired: ReLAX covers the same signals and is the one meant for ReSTIR. Adding it is a `Kind`, a
  settings struct and the four resource names in `Impl::Run`.

## 5. Conventions: what the game has, what NRD is given

| NRD input | from | conversion (`rt_nrd.hlsl`, entry `guides`) |
|---|---|---|
| `IN_VIEWZ` (R32F) | the game's depth (0..1, not reversed, world range starting at `depthMin` 0.01) and `clipToWorld` | `1 / (w of clipToWorld x (ndc, depth, 1))`, times the length of the matrix's w row: the distance along the view axis, **positive in front of the camera**, in game units. Sky = 1e7, beyond `denoisingRange`, so NRD skips it |
| `IN_NORMAL_ROUGHNESS` | the passes' geometry texture (scene-space normal; the game's target 27 is view space, `rt_prep` has already turned it) | `NRD_FrontEnd_PackNormalAndRoughness` of the SDK itself, in the encoding the library was built with (R10G10B10A2); roughness 1 unless a texture is given |
| `IN_MV` (RG16F) | the game's target 32, **unchanged** | `docs\render_targets.md`: value = previous UV minus current UV, y down, no jitter. That is NRD's 2D screen-space motion with `motionVectorScale = (1, 1, 0)`, `isMotionVectorInWorldSpace = false`; no sign flip, no scale. Under an upscaler the units are fractions of the drawn rectangle, which is what NRD wants with `rectSize` set to it (next paragraph) |
| matrices | `clipToWorld` and `worldToPrevClip` (row-major, column vectors) | `Denoiser::Decompose`: the world-to-clip matrix splits exactly into a view matrix (rows right, up, forward; left-handed, view depth = +z) and a projection `[sx 0 ox 0; 0 sy oy 0; 0 0 A B; 0 0 1 0]`, for this frame and the last. Stored column-major as NRD's `CommonSettings` wants. sx and sy come out positive (ReLAX assumes it). The matrices are the unjittered ones and `cameraJitter` is 0 (below) |
| `IN_PENUMBRA`, `IN_TRANSLUCENCY` | the shadow trace's texel | entry `sigma_in`: a -> penumbra; `SIGMA_FrontEnd_PackTranslucency(a, rgb)` |
| `IN_DIFF_RADIANCE_HITDIST` | the trace's texture as it is | rgb radiance, a hit distance: what `RELAX_FrontEnd_PackRadianceAndHitDist` would write. The indirect trace gives a miss the ray's length (60000 at most), not 0, when NRD denoises |
| scale | 70 game units a metre | NRD's relative thresholds need no scaling; `denoisingRange` 400000 units and the strand thickness are given in units |

**The drawn part smaller than the textures.** Under DLSS the game draws into the top-left corner of full-size
targets (quality at 3840x2160: 2560x1440) through a projection that shifts within the pixel each frame.
`rtp::Constants::size` is that rectangle and the passes already work in it. The wrapper follows:
`rtp::Passes::Begin` hands the size on (`rtnrd::Camera::renderW`, `renderH`), NRD gets `resourceSize` = the
textures and `rectSize` = the drawn part (at half resolution: half of each, rounded up), with last frame's
rectangle as `rectSizePrev`, so a change of the ratio keeps the history. The guide pass and the in / out passes
are dispatched over the rectangle only and take their NDC from it. Nothing outside the corner is read or written.
Offline, 2560x1440 inside 3840x2160 textures without jitter gave the shadow errors of a run with 2560x1440
textures to within 0.0001 on every line (the own denoiser's: identical).

**Jitter is not passed on, on purpose.** The traces rebuild each pixel's point on the ray through the pixel's
centre (unjittered `clipToWorld` and the depth), so the shadow or radiance of a pixel belongs to its centre whatever
the G-buffer's jitter was; only which surface a pixel on an edge shows changes from frame to frame. NRD's
`cameraJitter` describes signals sampled off-centre, and SIGMA shifts its history fetch by it. Measured with the
G-buffer jittered over eight steps (2560x1440 in 3840x2160), SIGMA's penumbra error after 64 still frames: 0.0182
with `cameraJitter` 0, 0.0212 and 0.0292 with the jitter passed in either sign; frame-to-frame change 0.0005
against 0.0009 and 0.0011. `rtnrd::Camera::jitter` exists for a caller whose signal really is sampled off-centre.
Output: SIGMA's is stored as a square root (`SIGMA_BackEnd_UnpackShadow`). **With translucency the wrapper takes
`yzw` alone, not `lerp(yzw, 1, x)`**: SIGMA filters its four channels alike, and `yzw` here already holds the light
through of every ray (1 for a ray that met nothing), so its filtered value is the mean light arriving. The `lerp`
would count unoccluded rays twice (a penumbra that is m lit would come out 2m - m²); the offline test showed
exactly that bias (penumbra error 0.12 against 0.016) before the change. ReLAX's output alpha is its history
length, kept as the destination's alpha.

Two changes to the traces, both only when NRD is in use (`RT_FLAG_OCCLUDER_DIST`, set by `rtp::Passes::Bind`), so
that the pictures without NRD are bit for bit what they were: the sun shadow ray finds the **nearest** occluder
instead of any (a little more traversal), and writes the penumbra radius to alpha; the indirect ray's miss writes
a far distance.

## 6. The offline test: `rt_test.exe -nrd`

`rhi\rt\test\build.ps1 -Nrd -Run`, RTX 5090, NRD 4.18.1, the scene and references of the existing test. It runs
twice: at **3840x2160**, and at **2560x1440 drawn into the corner of 3840x2160 textures with the G-buffer jittered**
over eight steps (`-size 2560 1440 -inside 3840 2160 -jitter`: the game under DLSS quality; the references are
unjittered). Both: ALL PASSED.

**A. The wrapper** (always counted): the camera split gives the camera's matrix back (relative difference 1e-5);
view axes and field of view; `IN_VIEWZ` equals the distance along the view axis at full and half resolution
(1.5e-5 relative, 915,009 pixels); sky beyond the range; `IN_MV` equals previous minus current UV worked out from
the matrices (1e-5 against a pixel of 2.6e-4) with a moving camera; `IN_NORMAL_ROUGHNESS` unpacks to the scene's
normals (99.9 % of floor and wall pixels within 0.01); ReLAX's history 11.6 frames after 13 still ones, 0 after a
frame the own denoiser took and after a reset; a denoiser that is not ready leaves the passes on their own.

**B. Own denoiser against NRD**, the same frames through both, against 256-ray references. One ray a pixel; sun
shadows through SIGMA (with translucency) at full resolution, 5 frames of stabilisation; indirect light through
ReLAX (diffuse) at half resolution, 30 frames, 4 filter iterations, **pre-pass off** (below). Errors: shadows, mean
absolute difference of the lit share; indirect light, sum of luma differences over the sum of the reference.

| | 3840x2160 own | 3840x2160 NRD | 1440p in 2160p, jittered: own | NRD |
|---|---|---|---|---|
| shadow error all / penumbra, frame 1 (raw: 0.0053 / 0.230) | 0.0016 / 0.0552 | **0.0007 / 0.0249** | 0.0019 / 0.0617 | **0.0009 / 0.0284** |
| frame 4 | 0.0008 / 0.0237 | 0.0006 / 0.0193 | 0.0012 / 0.0283 | 0.0009 / 0.0216 |
| frame 8 | 0.0007 / 0.0168 | 0.0005 / 0.0168 | 0.0010 / 0.0202 | 0.0008 / 0.0188 |
| frame 16 | 0.0006 / 0.0138 | 0.0005 / 0.0158 | 0.0009 / 0.0168 | 0.0008 / 0.0181 |
| frame 64 | 0.0006 / **0.0116** | 0.0005 / 0.0158 | 0.0009 / **0.0135** | 0.0008 / 0.0182 |
| change from frame 63 to 64 | 0.00007 | 0.00009 | 0.00065 | 0.00050 |
| penumbra widths at four heights (reference 1.66, 3.73, 5.84, 7.64) | 1.55, 3.54, 5.58, 7.34 | 1.97, 4.15, 6.45, 8.22 | 1.42, 3.50, 5.46, 7.31 | 1.99, 4.20, 6.40, 8.44 |
| glass colour (tint 0.25, 0.75, 0.90) | 0.250, 0.749, 0.899 | 0.252, 0.751, 0.900 | the same | the same |
| contrast kept in the card's holes | 1.002 | 0.992 | 1.002 | 0.992 |
| indirect light error, frame 1 / 8 / 64 (raw 0.92) | 0.125 / 0.039 / 0.039 | **0.049 / 0.033 / 0.031** | 0.126 / 0.041 / 0.041 | **0.053 / 0.036 / 0.033** |
| moving camera, 24 frames: penumbra error with / without history | **0.0108** / 0.0510 | 0.0145 / 0.0228 | **0.0132** / 0.0569 | 0.0170 / 0.0263 |
| moving camera: indirect error; frames of history | 0.037; 22.1 | **0.032**; 22.4 | 0.038; 22.1 | **0.034**; 22.3 |
| the bar jumps 70 units: darkness left where its shadow was, after 1 / 3 / 8 frames | 0.0174 / 0.0120 / 0.0072 | **0.0000 / 0.0000 / 0.0000** | 0.0189 / 0.0141 / 0.0071 | **0.0016 / 0.0022 / 0.0000** |
| light left where its shadow now is, after 1 / 3 / 8 frames | **0.0041 / 0.0021 / 0.0009** | 0.0095 / 0.0036 / 0.0019 | **0.0073 / 0.0054 / 0.0016** | 0.0142 / 0.0073 / 0.0028 |
| fast strafe: shadow error on the 0.5 % of pixels just uncovered / elsewhere | 0.0070 / 0.0007 | 0.0052 / 0.0006 | 0.0174 / 0.0008 | 0.0156 / 0.0007 |
| fast strafe: indirect error on uncovered pixels / elsewhere | 0.119 / 0.037 | **0.095 / 0.033** | 0.131 / 0.039 | **0.116 / 0.035** |

GPU time of the denoising, ms a frame (the traces are the same for both and not in these). The 3840x2160 figures
are from two runs of the same build that came out a factor of 1.6 apart for both columns; the ratio between the
columns held for the shadows, so read the ratio, not the third digit. A third run, made while another program (the
game) was drawing on the same card, took two to three times as long throughout: shadows 5.2 against 1.35 ms, the
same ratio again, but indirect light 1.6 (own) against 1.9 to 2.2 (NRD). So for the indirect light the two cost
about the same and which is ahead is within what this test can resolve.

| | 3840x2160 own | 3840x2160 NRD | 1440p in 2160p: own | NRD |
|---|---|---|---|---|
| sun shadows, full resolution (open box / interior) | 1.64 to 2.60 / 1.65 to 2.38 | **0.49 to 0.69 / 0.41** | 0.79 / 0.80 | **0.25 / 0.19** |
| indirect light, half resolution | 0.60 to 0.96 / 0.61 to 0.81 | **0.37 to 0.73 / 0.38** | 0.285 / 0.284 | **0.186 / 0.184** |
| NRD's guides (both resolutions; serve every signal) | | 0.08 to 0.10 | | 0.04 |
| all denoising | 2.2 to 3.6 | **0.9 to 1.5** | 1.08 | **0.41 to 0.48** |

SIGMA's own figure includes the wrapper's in and out passes (0.2 ms of it at 3840x2160). SIGMA classifies 16x16
tiles and only filters those with a penumbra in them; this scene is mostly open floor and solid shadow. A scene
full of foliage will cost more, at most about what its blur and post-blur cost with every tile active (not
measured here; NVIDIA's README gives 0.45 ms at 2560x1440 on an RTX 4080 for this denoiser). The shadow ray for
NRD looks for the nearest occluder instead of any: shadow trace 0.15 -> 0.20 ms in the open box.

**ReLAX's pre-pass is off** (`rtp::Settings::nrdGiPrepass = 0`; NRD's default is a 30-pixel blur before
accumulation). With it the indirect light sat 5 % from the reference from the first frame on and stayed there
whatever the history length (30, 48 or 60 frames: 0.0502, 0.0506, 0.0507), which is a blur's bias, not noise;
without it 0.049 / 0.033 / 0.031 at frames 1 / 8 / 64 and cheaper. 3 against 5 filter iterations made no difference
beyond the third digit (0.0307 against 0.0325 at frame 64, 0.050 against 0.048 at frame 1); 4 is the setting. NRD's
README wants the pre-pass on for signals whose lobe is picked probabilistically and for ReSTIR: put it back for those.

**Thresholds** of the counted `Quality` lines are now set from these two runs (SIGMA: all < 0.002, penumbra < 0.03,
first frame < 0.04, frame-to-frame < 0.001, widths within 35 % + 0.75; ReLAX: < 0.04 and under the own denoiser's
after 64 frames, < 0.07 in the first frame, < 0.04 under a moving camera; a moved shadow: < 0.01 darkness and
< 0.03 light left after one frame, < 0.005 and < 0.006 after eight). They guard the conventions and settings: a
wrong sign or scale anywhere shows as a failure here.

**Without NRD.lib the test links a stand-in** (`rhi\rt\test\nrd_mock.cpp`, `.hlsl`): this project's own code
implementing the functions of `NRD.h` with three small shaders, using pools, ping-pong textures, shared constants,
both samplers and the register spaces the way NRD's DXIL shaders do. It reports version 4.18.**255** and the test
prints in capitals that it is not NVIDIA's library; the `Quality` lines then only inform. It exists so that the
wrapper can be run on a machine without the library; it found the translucency bias of section 5 and a
stale-history case before the library was there.

## 7. Where NRD is worth using at 3840x2160

| signal | verdict | from the numbers |
|---|---|---|
| **Sun shadows** (SIGMA) | **Use NRD**, pending the look on real foliage | Under a third of the own denoiser's time (saves 1.2 to 1.9 ms at 3840x2160, 0.55 ms at DLSS quality). Twice as close to the reference in the first frame (0.025 against 0.055 in penumbrae), so less grain after a cut and on just-uncovered pixels. **No ghost** of a moved occluder (0.000 against 0.017 after one frame, the own still at 0.007 after eight). What it gives up: penumbrae 8 to 19 % **wider** than the reference (the own: 4 to 7 % narrower); the converged penumbra error is higher (0.016 against 0.012); under a steadily moving camera 0.0145 against 0.0108; a new shadow fills in more slowly (0.0095 against 0.0041 light left after one frame). All of these are small against the one-ray noise (0.23) |
| **Indirect light** (ReLAX diffuse, half resolution, pre-pass off) | **Use NRD** | Better on every line: converged 0.031 against 0.039, first frame 0.049 against 0.125, moving camera 0.032 against 0.037, uncovered pixels 0.095 against 0.119; at about the same cost (0.37 to 0.73 against 0.60 to 0.96 ms in two quiet runs, 1.9 against 1.6 in a disturbed one) |
| **Local lights' shares** (`w3-lights`: `rtp::Passes::denoiser`, RGBA, rgb the diffuse light's share, a the specular's) | **Keep the own denoiser** for now; **not wired** | SIGMA, the cheap one, does not fit that signal: it needs the distance to the occluder of one light, and `rt_lights.hlsl` writes neither (its texel is a one-ray estimate over all lamps, written around last frame's denoised share, clamped to -4..4; alpha is the specular share, not a distance). ReLAX would take it as radiance, but needs a conversion pass (alpha must become a hit distance, the specular job's alpha must move to rgb), has not been tried on values below 0, and at full resolution costs about four times the half-resolution figure above (an estimate: 1.5 to 3 ms for each of the two shares at 3840x2160, against 1.6 to 2.6 ms measured for one full-resolution own pass of the same shape) with about 360 MB a share. No gain in time, unknown in quality, and the hook is on a branch this one cannot build against. The way that would pay: `rt_lights.hlsl` writes the chosen light's occluder distance (the "single-pass" recipe in section 4), and the shares go through `SIGMA_SHADOW_TRANSLUCENCY` at 0.4 to 0.7 ms. That is a change on `w3-lights`, then about 30 lines of adapter: a `SIGMA_SHADOW_TRANSLUCENCY` signal at ratio 1 and `den.Shadow` in the hook |

Costs that come with NRD whatever the signal: 489 MB of textures at 3840x2160 for the two signals (the own
denoiser's stay allocated), 2.8 MB of DLL, and the nearest-occluder shadow ray.

## 8. In the game

Not done on this branch (another agent owns the game). Needs `rhi\build.ps1 -Nrd` and the DLL deployed as usual.
Recipe at 3840x2160, after `docs\port\integration_switches.md` 3.2 passes without NRD:

1. `-Env @{ F4RHI_SHADOWS = '1'; F4RHI_SOFTSHADOWS = '1'; F4RHI_RTDENOISE = 'nrd' }`. Log: "rt passes: NRD 4.18.1,
   normals R10G10B10A2, roughness linear denoises the sun's shadows (SIGMA) and the indirect light (ReLAX); N MB of
   textures" (about 490). Any of "this build has no NRD", "NRD failed to start (...)", "NRD stopped (...)" means the
   own denoiser is running; the picture is then that of `F4RHI_RTDENOISE=1`.
2. Compare with `F4RHI_RTDENOISE=1` at the places of R6's note (Diamond City 17:30 and 07:00, the lamp post, the
   chain, the balcony on the brick wall): penumbra widths (expect a little wider), grain, the first frames after a
   camera cut, trees and grass.
3. `F4RHI_GI=1` added, outdoors at noon and in an interior: flicker in a still view, light lagging behind a door
   opening or a lamp switching.
4. Walk with characters in view (`tgm`, AI on): trails behind moving characters (expect fewer than with the own
   denoiser), smearing on first-person hands and weapon (depth range 0..0.01: their view depth is right, their
   motion vectors are the game's).
5. The same with DLSS quality (2560x1440 drawn): nothing to set, the wrapper takes the drawn size from the passes.
   Look at the right and bottom edges of the picture (the rectangle's border) and at shadow edges under motion.
6. `measure` with and without; note under R6.

Only the game can show: SIGMA and ReLAX on real content (foliage cut-outs, thin geometry, skinned characters, the
first-person model); SIGMA's cost when most tiles hold a penumbra; whether the game's motion vectors on skinned
meshes are good enough for NRD's stricter reprojection; that the game's motion vectors under DLSS are fractions of
the drawn rectangle (the own denoiser assumes the same); behaviour on frames where the passes do not run (menus,
loading: the wrapper restarts the signals); a change of the render ratio while running (handled by NRD's previous
rectangle, not tested); memory headroom for 489 MB; two-device mode (untested, as for the passes themselves).

One thing the jitter measurement says about the passes themselves, with or without NRD: because they sample at
pixel centres, the shadow and indirect-light pictures they hand the game are **not jittered** although the G-buffer
is. An upscaler that expects every input to carry the frame's jitter gets these two without it.
## 9. Files

| | |
|---|---|
| `rhi\rt\rt_nrd.h`, `rt_nrd.cpp` | the wrapper; stubs without `F4RHI_NRD` |
| `rhi\rt\rt_nrd.hlsl` | guides, SIGMA in / out, ReLAX out (needs the SDK's `NRD.hlsli`; built only with `-Nrd`) |
| `rhi\rt\rt_nrd_pack.hlsli` | the shadow trace's texel; no SDK needed |
| `rhi\rt\rt_common.hlsli`, `rt_shadow.hlsl`, `rt_gi.hlsl` | `RT_FLAG_OCCLUDER_DIST`, `VisibilityT` |
| `rhi\rt\rt_passes.{h,cpp}` | `nrd`, `settings.nrdShadow`, `nrdGi`, `nrdGiPrepass`, `nrdGiAtrous`, `Restore()`, `NrdRan()` |
| `rhi\rt\nrd\build_nrd.ps1`, `prepare.ps1` | the library; the per-build headers |
| `rhi\rt\test\nrd_mock.cpp`, `nrd_mock.hlsl`, `rt_test.cpp` (`-nrd`), `build.ps1` (`-Nrd`) | the stand-in and the test |
| `rhi\build.ps1` (`-Nrd`), `rhi\f4rhi.cpp` (`F4RHI_RTDENOISE=nrd`) | the DLL |

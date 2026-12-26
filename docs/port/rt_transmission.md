# Sun light through thin things: leaves first (branch `w3-sss`, 2026-12-24)

Scope: the ray-traced sun shadow (`rhi\rt`, `F4RHI_SHADOWS=1 F4RHI_SOFTSHADOWS=1`) treats a leaf as a wall with
holes: where the texture is solid the ray stops. Real leaves, cloth and paper let part of the light through, tinted.
This branch adds that behind `F4RHI_RTTRANSMIT` (default off). Check R13 (R12 on the branch; renumbered at the merge into `integ3`, where reflections hold R12).

**Nothing here was run in the game.** Every number is from `rhi\rt\test` on the RTX 5090 at 3840x2160 (and at the
DLSS-quality render size 2561x1440 inside 3840x2160 targets), with the game of another session running on the same
card: all times are **shared-GPU** medians of 240 frames. The changes to `rhi\f4rhi.cpp` are compiled
(`rhi\build.ps1 -Nrd`) and `rhi\test_native.ps1` gives 112 PASS on both worker settings, which says "nothing else
broke" and nothing about the new path: it needs game materials. The material offsets it reads are from the source,
not from live memory.

## 1. Audit

### 1.1 Does the game have a skin subsurface pass of its own? Yes

- `BSDFCompositeShader` has two techniques for it, `SSSSS_FIRST_PASS` 0x80 and `SSSSS_SECOND_PASS` 0x100
  (`src\f4staging\f4blk_1428d0000_e_o2.cpp:246-252`). Setting `bScreenSpaceSubsurfaceScattering:LightingShader`,
  default on (`f4blk_142b40000_9_f4.cpp:17`); runtime byte 0x146721bd2 (mis-named `bWetness` in
  `f4blk_142850000_5_f5.cpp:230`); console command `TSSS`; settings `fSSSSSPower` 4.0, `fSSSSSDepthCorrection` 2.5,
  `fSSSSS1stPersonDepthMultiplier` 9.0.
- What it does, from our rebuilt composite (`rhi\lighting\df_composite.hlsl:171-200`, `SkinBlur`): a separable blur
  of the **diffuse light** only, 10 taps and the centre along one diagonal a pass (two passes, two diagonals), with
  separate weights for red, green and blue (red spreads furthest), taps rejected by depth difference, **only on
  pixels whose material id is 5**. The first pass leaves specular and glow out, the second adds them back.
- Who gets id 5: shader flags 10 (face) and 21 (skin tint) select the pre-pass techniques that write 0.019608 into
  RT30.w. The light shaders have no skin branch: skin is lit like everything else and blurred afterwards.
- Per-material numbers exist besides: `fSubsurfaceLightRolloff` (material +0xAC), `fRimLightPower` (+0xB0),
  `fBackLightPower` (+0xB4), written per geometry by `BSDFPrePassShader::SetupGeometry` 0x142863c20
  (`src\f4global\f4g_142863c20.cpp:1705-1716`). Skin materials carry rolloff 0.5, rim 0.1, back-light 0 to 0.05.
- Consequence for us: the ray-traced sun mask is multiplied into the light targets **before** the composite, so
  the game's skin blur already softens ray-traced shadow edges on skin, as it did shadow-map edges. Not seen in the
  game by us yet.

### 1.2 How is foliage back-lit, and does our mask kill it? It is scaled by the mask, all of it

- There is no foliage lighting model. Trees go through the ordinary deferred pre-pass (flag 61 selects technique
  0x400; `BSLeafAnimNode` is wind only). What makes a leaf glow is the back-light term every surface has.
- The deferred sun shader (`docs\lighting_model.md` section 3, `docs\port\lighting_ggx.md:558-559`):
  `diffuse = C * (D + R + back + wrap) / 3`, with `back = albedo.rgb * albedo.a * saturate(-N.L)` and
  `wrap = albedo * max(0, saturate((N.L + k)/(1 + k)) - saturate(N.L))`, `k = RT30.z * 100`. `albedo.a` holds the
  material's back-light power (UNORM, so anything above 1 is 1) and RT30.z the subsurface rolloff.
- The shadow factor `1 + (1 - saturate(dot(P,P)/c24.x)^8) * (sh - 1)` multiplies the **whole** sun diffuse,
  back and wrap included. With ray-traced shadows the game draws the sun unshadowed and `F4RHI_SunShadows`
  multiplies light targets 33 and 34 by our mask: so the mask scales back-light and wrap exactly as it scales
  direct light. There is no separate place to rescue; what the mask says is what the leaf gets.
- Two facts shape the fix. (a) The pre-pass pixel shaders (294 of 295) flip the normal on back faces
  (`SV_IsFrontFace`), so a leaf's stored normal faces the viewer and a leaf seen against the sun has `N.L < 0`: it is
  lit by `back` alone. (b) Since `w2-gi`, `F4RHI_BACKSUN=1` (default) starts the ray of such a pixel on the sunward
  side of its surface, so a leaf does not shadow its own back. What stayed wrong: **every other leaf between it and
  the sun blocked fully**, so inside a canopy the back-light term was multiplied by 0 nearly everywhere, and the
  ground under a tree got a hard-contrast cut-out shadow.

### 1.3 How does the ray tracing scene treat alpha-tested geometry? Cut out by texture, otherwise solid

- Objects with NiAlphaProperty alpha test get `INST_CUTOUT`, the instance is forced non-opaque, and the shaders test
  the atlas alpha of each candidate triangle against the reference (`Visibility`, `VisibilityT`, `Closest` in
  `rhi\rt\rt_common.hlsli`; the older passes through `rhi\shaders\cutout.hlsli`). A texel that passes the test is a
  solid hit. Blended glass (`F4RHI_RTGLASS=1`, `INST_GLASS`, instance mask 0x04) tints instead of stopping.
- Skinned meshes and merge-instanced shapes without texture coordinates are solid cards.
- What can mark "thin" (census of the 6,616 materials in `Fallout4 - Materials.ba2`, read in place):

  | property | materials |
  |---|---|
  | alpha test | 1,868 |
  | alpha test and two-sided | 502 |
  | tree flag (shader flag 61) | 60, all alpha-tested |
  | back-light power > 0 | 208 (126 alpha-tested; values to 20, tree leaves 4 to 6) |
  | subsurface flag | 429 |

  The "back lighting" flag itself (41 materials) gates nothing: the power is copied regardless
  (BGSM apply 0x1427be6f0). **Rule chosen for mode 1: alpha test and (tree flag or back-light power > 0)**: 145
  materials (plants 36, grass 22, trees 11, cloth 9, and oddities, see risks). 384 alpha-tested two-sided materials
  without either (fences, gratings, signs) stay solid. **Mode 2 adds**: no alpha test, two-sided (flag 36),
  back-light > 0, not skin, face or hair: 8 materials (Prydwen canvas, water-pump cloth, radroach wings, a few
  oddities).
- Tree "atlas" materials cover trunk and leaves with one alpha-tested material, so the flag alone would make trunks
  translucent. Hence a per-triangle test (`rhi\rt\rt_thin.h`): triangles are joined into connected pieces; a piece
  whose area-weighted normals do not cancel (`|sum A n| >= 0.25 sum A`) is a sheet, a closed or tubular piece is a
  body. Only sheets transmit.

## 2. What was built

- **Marking.** No instance-mask bit is used (0x10 belongs to `MASK_PLAYERBODY` on main). An instance is marked in
  its record: `INST_THIN` (16), the share it lets through in `Instance::thin` (the former padding float), and
  `INST_THIN_TRI` (32) when only triangles with bit 0 of their normal word set are sheets (foliage). `f4rhi.cpp`
  reads the back-light power in `SceneGeometry` (`ReadBackLight`: property at geometry +0x138, material at +0x58,
  float at +0xB4, guarded), classifies triangles once per mesh (`MarkThin`), and sets
  `D3D12_RAYTRACING_GEOMETRY_FLAG_NO_DUPLICATE_ANYHIT_INVOCATION` on those meshes so a layer is counted once.
- **Rays.** One function, `ThinPass`, in `rt_common.hlsli`, called from the candidate loops of `Visibility` and
  `VisibilityT` after the cut-out test. A texel that would have stopped the ray instead multiplies what gets
  through by `thin * lerp(1, hue, tint)` (hue = the texel's colour with its largest channel brought to 1) and the
  ray goes on. At most `thinLayers` layers (3); the next one stops the ray, as does falling under 0.4 %.
  **No new `TraceRayInline`** and no change to any ray mask, so main's `g_rtBody` merges without touching this.
- **Who gets it.** Everything that calls `Visibility`/`VisibilityT`: the soft sun shadow, the sun and lamp rays of
  the indirect-light pass, `LightShadow`. The old one-bit passes (`rhi\shaders\lightmask.hlsl`, AO, ray view, god
  rays) and `rhi\fwd\fwd_rt.hlsli` are unchanged and keep treating these surfaces as cut-out or solid.
- **The leaf itself.** The switch forces `F4RHI_BACKSUN` behaviour on: a pixel facing away from the sun traces from
  its sunward side, so its own sheet is not in the way; sheets further toward the sun attenuate it like anything
  else. The game's `back` term then does the shading. Nothing was added to the game's lighting.
- **Denoisers.** The own denoiser filters a colour mask already (glass). For NRD, the wrapper already runs
  `SIGMA_SHADOW_TRANSLUCENCY`; thin transmission arrives as the same "light through" colour that glass uses. It
  fits; no wrapper change.
- **Local-light shadows on another branch.** If that shader calls `Visibility` or `VisibilityT` it has transmission
  already. If it has its own `RayQuery` loop: keep a `float3 through = 1; uint layers = 0;`, and where it would
  commit a non-opaque candidate call `ThinPass(inst, q.CandidatePrimitiveIndex(), texel, through, layers)` first and
  skip the commit when it returns true; multiply the light by `through`. The one-bit-per-light mask of
  `lightmask.hlsl` cannot carry a share; there the choice is pass or block.

### Switches (all read once at start; only with the `rt` passes on, i.e. `F4RHI_SOFTSHADOWS=1` or `F4RHI_GI=1`)

| switch | default | meaning |
|---|---|---|
| `F4RHI_RTTRANSMIT` | 0 | 1: foliage (alpha-tested with the tree flag or a back-light power). 2: also two-sided, not alpha-tested surfaces with a back-light power (cloth, canvas) |
| `F4RHI_RTTRANSMIT_STRENGTH` | 0.35 | share of light a layer lets through |
| `F4RHI_RTTRANSMIT_LAYERS` | 3 | layers after which the ray stops (1 to 16) |
| `F4RHI_RTTRANSMIT_TINT` | 1 | 0 grey, 1 fully tinted by the texture |
| `F4RHI_RTTRANSMIT_FLAT` | 0.25 | sheet test threshold; 0 makes every triangle of a marked mesh a sheet |
| `F4RHI_RTTRANSMIT_DEBUG` | 0 | 1: every ray that passed through a thin layer shows magenta in the mask |

Log: "rt passes: light through thin things: mode ..." at start, and in the 600-frame line "thin instances N
(F4RHI_RTTRANSMIT m; of T triangles of cut-out meshes built so far S are sheets)".

## 3. Checks (R13), `rt_test.exe <dir> -transmit`

Scene: nine stacks over a floor (sheets with known shares, a solid plate, a cut-out card, a coloured sheet, glass,
a "tree" of one card and one closed trunk in one mesh), two upright sheets, and a canopy of 6,000 random cut-out
cards. 25 checks, all pass in four configurations: 3840x2160 and 2561x1440 render size, own denoiser and NRD 4.18.1
(SIGMA). The ordinary runs still pass: plain 43, `-scale` 37, `-nrd` 20, `-render 2560 1440 -jitter -nrd` 20.

| check (64 rays a pixel, 3840x2160) | expected | measured |
|---|---|---|
| one sheet 0.4 | 0.400 | 0.400 |
| two sheets 0.4, 0.5 | 0.200 | 0.200 |
| four sheets, cap 3 / cap 8 | 0 / 0.0256 | 0 / 0.0256 |
| sheet over a solid plate | 0 | 0 |
| cut-out card, thin 0.4 (holes 0.344) | 0.606 0.579 0.510 | 0.607 0.580 0.511 |
| coloured sheet | 0.100 0.400 0.200 | 0.100 0.400 0.200 |
| glass over sheet | 0.100 0.300 0.360 | 0.100 0.300 0.360 |
| tree: under the card / under the trunk | 0.400 / 0 | 0.400 / 0.000 (2 of 14 triangles marked) |
| flag clear, same scene | all 0 (cut-out 0.344) | all 0 (0.345) |
| tint 0 | 0.400 grey | 0.400 grey |
| debug | 1, 0, 1 | 1, 0, 1 |
| back of a sheet in the open / behind a second sheet | 1 / 0.4 | 1.000 / 0.400 (0 with the flag clear) |
| lamp through a sheet, share of the unblocked light | 0.4 | 0.400 |

- **Opaque scenes with the switch on**: the open box and the interior, raw shadow, raw indirect light and both
  denoised, flag on against flag off: 0 pixels differ (own denoiser). With NRD the raw traces are bit-identical and
  the denoised pictures differ by as much as two runs of the same setting do (1.5e-8 against 1.7e-8; NRD is not
  bit-repeatable).
- **Denoised, jitter on, 32 frames**: own denoiser 0.399 / 0.200 / cut-out 0.605 0.578 0.509, frame-to-frame change
  0.00029 (0.00033 at 2561x1440); SIGMA 0.398 / 0.200 / 0.607 0.579 0.511, change 0.00067 (0.00083).
- **Switch off against the commit before** (19914cd6): with the transmission objects left out of the test scene (`RT_NOTHIN=1`) all 32 pictures of the plain test are byte-identical to those of the old build, and all printed numbers agree. (Without `RT_NOTHIN` three interior indirect-light pictures differ in bits, because the test program now adds 30 objects, masked out of those scenes, to the top-level structure and the per-object tables; the checks give the same numbers.)

### Cost (shared GPU, medians, ms)

| | shadow trace off -> on | indirect trace off -> on | with cap 1 |
|---|---|---|---|
| canopy, 3840x2160 | 0.299 -> 0.555 | 0.305 -> 0.397 | 0.423 / 0.349 |
| canopy, 2561x1440 | 0.134 -> 0.253 | 0.149 -> 0.193 | 0.191 / 0.170 |
| open box (nothing thin), 3840x2160 | 0.170 -> 0.168 | 0.144 -> 0.144 | |
| open box, 2561x1440 | 0.076 -> 0.077 | | |

With the NRD build: 0.435 -> 0.624 and 0.343 -> 0.406 at 3840x2160, 0.168 -> 0.258 and 0.148 -> 0.192 at 2561x1440.
The cost is not the test itself but the rays that now go on through the canopy instead of stopping at the first
leaf: about +0.12 ms at the play render size in a view filled with leaves, nothing where nothing is thin. One
disturbed run read 1.25 ms (least disturbed tenth 0.57); treat these as order of magnitude until measured alone.
Not measured: the build-time and traversal effect of `NO_DUPLICATE_ANYHIT_INVOCATION` on the game's cut-out meshes,
and the CPU time of `MarkThin` (once per mesh, at the time its attributes are built).

## 4. To look at in the game

Configuration: 3840x2160, DLSS quality, the play set of switches, plus `F4RHI_SHADOWS=1 F4RHI_SOFTSHADOWS=1
F4RHI_RTTRANSMIT=1`; once with the own denoiser and once with `F4RHI_RTDENOISE=nrd`.

1. Log first: "light through thin things: mode 1", and a thin instance count above 0 outdoors with a sheet count
   that is neither 0 nor all triangles. 0 instances means the material offset (+0xB4) or the flag reading is wrong.
2. `F4RHI_RTTRANSMIT_DEBUG=1`, Sanctuary at noon: ground under tree crowns, hedges and tall grass magenta; shadows
   of houses, fences, cars, **tree trunks and branches** not magenta. If trunks are magenta, or crowns are not,
   try `F4RHI_RTTRANSMIT_FLAT=0` (everything marked) to tell which half failed.
3. Without debug, looking toward the sun through a tree crown (Sanctuary elms, the maples by the Red Rocket):
   leaves inside the crown should glow green instead of going black; switch off for comparison at the same time
   of day. Shadows of crowns on the ground: lighter, green-tinted, still readable. Shaded side of trunks stays dark.
4. Walk with the camera moving: no shimmer in crown shadows beyond what the switch-off run shows; no magenta or
   bright leak through house walls or roofs.
5. Taste: `F4RHI_RTTRANSMIT_STRENGTH` 0.2 / 0.35 / 0.5, `_TINT=0`, `_LAYERS=1`. These are look decisions.
6. Mode 2: Prydwen canvas, water-pump cloth awnings. Small set; check nothing solid became translucent.
7. Frame time with and without the switch in a leafy view (Sanctuary, the Common).

## 5. Open points

- The foliage rule is a heuristic over material data. Among its 145 materials are a few that are not leaves
  (a beer-bottle label alpha, four signs, gore, props with a back-light power). The debug view finds them.
- The sheet test counts back-to-back duplicated cards as a body (their normals cancel), and a single-sided closed
  shell of leaves likewise. The log's sheet share shows if this is common.
- Skinned trees (blasted forest), hair and merge-instanced shapes without texture coordinates get nothing.
  `BSCombinedTriShape` (type 15) keeps its back-light per sub-object; `ReadBackLight` reads the shared material.
- Every offset is from the source, none from live memory. The reads are guarded and fall back to "not thin".
- One strength for all materials. The material's own power is not used as a scale (values run from 0.02 to 20 and
  clamp at 1 in the G-buffer); it only decides membership.
- The old one-bit passes and the forward shaders do not transmit; with `F4RHI_SOFTSHADOWS=0` the switch does nothing.
- Check number R12 was chosen without sight of the other branches; it is R13 since the merge. As merged: the test scenes are 5 and 6 (2 to 4 belong to the ReSTIR and cache tests), the lamp shader's own trace loop (`VisibilityNearest`, rt_lights.hlsl) calls `ThinPass` too, and the two constants sit between `pad1` and the lamps' block (the block stays 576 bytes). Constants
  `FLAG_TRANSMIT` 0x10000, `FLAG_TRANSMIT_DEBUG` 0x20000, `INST_THIN` 16, `INST_THIN_TRI` 32, and the two constant
  floats after `pad1` may collide the same way.

## 6. Skin: design note, not built

The game's own screen-space skin pass (1.1) exists and runs on top of our lighting. Before building anything,
look at a face in ray-traced sun with `TSSS` toggled: if the terminator is already soft and red, the remaining gap
is only **light through thin parts** (ears, nostrils, fingers against the sun), which the game does not have.

- Step 1, cheap: check that the game's blur still runs in the native path with DLSS (it reads depth and material
  id at render size; the weights are in pixels, so at 2561x1440 the blur is 1.5 times wider on screen than at
  native 3840x2160). Possibly scale its step by render scale. Cost: none new.
- Step 2, if wanted: thickness by ray. For pixels with material id 5 facing away from the sun (or near the
  terminator), one short ray from just inside the surface toward the sun against the character's own instance,
  giving the distance to the exit; light = `exp(-thickness * sigma)` per channel, red furthest, added through the
  same mask the back-light term uses. It needs skin instances to be findable (the player-body mask on main helps)
  and back-face hits. Estimated cost: skin covers a few percent of the screen; one extra ray of a few units on
  those pixels is under 0.05 ms at 2561x1440; the denoiser treats it as part of the colour mask.
- A full separable screen-space diffusion (Jimenez) replacing the game's would be two full-screen passes of
  about 0.1 to 0.15 ms each at 2561x1440 with a stencil or id test; not worth it while the game's own pass works.

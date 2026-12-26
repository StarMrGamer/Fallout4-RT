# Forward-lit and blended surfaces under the ray-traced sun (checks R8, L6)

Branch `w2-fwd`, 2026-12-24. **Nothing here was run in the game.** Everything was built and tested offline (RTX 5090
and WARP). Marks as elsewhere: (S) read in the decompiled source, (H) read in the shader package / recovered HLSL,
(I) inferred, (M) measured offline.

Short version:

- No forward or blended surface samples the sun's cascade map today. `F4RHI_SUNCASCADES` therefore takes no shadow
  away from glass, water, particles or hair; section 1. This corrects `rt_next.md` section 3.1.
- The vanilla behaviour for those surfaces is "the sun is never shadowed on them". That is what makes them stand out
  next to a ray-traced deferred picture (a lit pane of glass or a bright smoke cloud inside a dark shed).
- Built: a way for a replaced (DXIL) pixel shader to receive the ray tracing scene through the native layer, a
  scripted edit of the game's effect and water pixel shaders that multiplies their sun term by a traced visibility,
  and the glue in `f4rhi.cpp`. Switch `F4RHI_DXIL_RT=1`, default off; with it off nothing changes, bit for bit.
- Cost (M, offline): about 0.1 to 0.35 ms for each full-screen layer of blended pixels at 2560x1440.

## 1. Inventory: who is drawn forward, and what each knows of the sun

Shader counts are distinct pixel shaders / records in the 1.10.163 package (H). "Slot" is the pixel-shader register.

| Family (engine class) | Drawn forward / blended | Sun term in the pixel shader | Sun shadow input | C++ bind site | With the cascades left out |
| --- | --- | --- | --- | --- | --- |
| Lighting (`BSLightingShader`), 12 forward PS / 18 records | Blended lighting surfaces (hair, some glass), **only** for render modes 0 and 0x15 (cube-map camera, interface 3D) (S) | Directional light 0, pixel constants 15 to 17 | Cascade array at t14/s14 (plain) and t8 (comparison), taken when `ShadowLightCounts` (pixel constant 13, `cb2[10].x`) is 1 (H) | `GeometrySetupConstantDirectionalLight` 0x14289eaf0 (`src\f4global\f4g_14289eaf0.cpp`), only if light 0 `GetIsShadowLight()` (S) | **Nothing changes.** The branch is not reachable: `GetRenderPasses_Forward` 0x1427ce4e0 hands over the shadow sun only when `!DAT_146721bc4 && renderMode == 0x18`, and lighting passes are made only for modes 0 and 0x15 (S). In the main view (0x18) a blended, non-decal lighting surface gets no forward pass from this function at all (I) |
| Effect (`BSEffectShader`), 258 PS / 337 records read the constant | Glass, smoke, fire, magic, decals, most "particles" that are meshes | Pixel constant 16 `DLightColor` (PerGeometry b2, row 12). `SetupGeometry` writes the sun light's **ambient** colour into it for technique bit 0x400 (S). No direct, no normal-dependent term | None. t8 is the depth target's occlusion map, not the sun (S) | `BSEffectShader::SetupGeometry` (`f4blk_142880000_6_f2…`) | Nothing changes: never shadowed |
| Water (`BSWaterShader`), 16 PS / 35 records read the constant | Water surface, after the composite | `SunDir` constant 13 (`cb0[1]`), `SunColor` constant 14 (`cb0[2]`): highlight and scatter | None | water shader setup (constants only) | Nothing changes: never shadowed |
| Particle (`BSParticleShader`) | GPU particles (rain, snow) | none | None | none | Nothing changes |
| Sky, DistantTree, BloodSplatter, Utility | sky, tree LOD, screen blood, helpers | none that is shadowed | None | none | Nothing changes |

Other readers of the cascade target (depth-stencil target 6, a D16 array, cleared to 1.0 only inside
`RenderShadowMap`, so stale when skipped) (S): the deferred sun pass (`BSDFLightShader`, t4/t5),
`NVGodrays::RenderVolume` 0x142878fe0 and the volumetric shafts of local spots. Those belong to the sun-cascade
work (`main_thread_cost.md` section 9, worktree `sun`), which reached the same reading of 0x14289eaf0 on its own.

Consequences:

1. Shippability of `F4RHI_SUNCASCADES` does not depend on any forward surface. Its open points are the god-ray
   volume and focused shadow lights, both handled on the `sun` branch.
2. `rt_next.md` 3.1 ("a forward-lit lighting-shader surface samples the cascade shadow map itself") and its
   recommendation 3 ("forward-lit lighting-shader surfaces: cascade-map shadows") describe a path the main view does
   not take. The defined vanilla behaviour is: forward and blended surfaces are not shadowed from the sun.
3. Hair in the main view is not a forward surface in this sense (alpha-tested, deferred): it already gets the traced
   mask like any opaque surface (I, from the pass list; see `rt_next.md` 3.1).

What stays unknown without the game: whether a second caller sets the shadow-sun flag for mode 0x18 through a path
the decompiled callers do not show. The in-game recipe (section 6, step 1) settles it with one log line.

## 2. Design

### 2.1 How a game shader gets the scene

The layer has one graphics root signature (`rhi\native`, 48 of 64 words). A package entry may now declare that its
shader reads from **register space 1**:

| Register | What | Root parameter |
| --- | --- | --- |
| `t0, space1` | top-level acceleration structure | `kRootExtra + 0`, root SRV, pixel visibility |
| `t1, space1` | instance records (64 bytes, `rtp::Instance`) | `kRootExtra + 1`, root SRV |
| `b0, space1` | constants (`fwd::Constants`, 128 bytes) | `kRootExtra + 2`, root CBV |

6 more words (54 of 64). They are added only when all of these hold, otherwise the root signature is the old one:
`F4RHI_DXIL_RT=1`, the loaded package has marked entries, the device reports `RaytracingTier >= 1.1` and shader
model 6.5.

Package format (`rhi\native\n11_dxil.h`, `devtools\shaders\package.py`): `Entry::flags` bit 0 (`kFlagExtra`) marks
an entry, `Entry::extra` (formerly padding) is the mask of space-1 registers it uses (1 scene, 2 instances,
4 constants). A marked entry must be a pixel shader with a mask in 1..7; an unknown flag refuses the package, as
before. With the switch off, marked entries are counted as "switched off" and their pipelines stay on the original
DXBC, since replacement is all-or-nothing per pipeline. The pipeline cache file is `f4rhi_pipelines.bin.dxil.rt`
when the bindings exist, so the two root signatures never share cached pipelines.

Entry point (`rhi\native\n11.cpp`):

```
int  N11_Extras();                                         // 1: the device has the bindings
void N11_SetExtra(unsigned slot, unsigned long long gpuVirtualAddress);   // 0 scene, 1 instances, 2 constants; 0 = none
```

Called on the drawing thread, outside a packet run. The caller keeps the memory alive and readable by pixel shaders.
The layer re-emits the three root arguments when they change (direct draws: a generation counter; packets: copied
into the packet head at snapshot time, so worker threads record what was current when the run began). When no scene
is bound the layer points the constants at zeros, so `flags == 0` and no shader traces a null structure (WARP loses
the device if one does).

### 2.2 The shader edit

`devtools\shaders\fwd.py` edits the recovered HLSL mechanically and refuses what does not fit its rules:

- Effect: every read of `cb2[12]` becomes `F4FWD_SUN(cb2[12])`; Water: every read of `cb0[2]`. The macro multiplies
  rgb by `lerp(floor, 1, visibility)`.
- Lighting (not in the default set): the `if` holding the single `t14.Sample` is skipped when tracing is active and
  its result replaced by the traced visibility.
- Only pixel shaders are edited. Vertex shaders are the plain `-Od` rebuilds: positions stay bit-identical.

`rhi\fwd\fwd_rt.hlsli` does the tracing: the world position comes from `SV_Position` through one matrix
(`pixelToScene`), so no shader needs a world-position input; one inline ray toward the sun, first hit ends it;
opaque instances block, cut-outs block as solid cards (flag) or are left out, glass tints by the instance record
(flag, needs `F4RHI_RTGLASS`); pixels nearer than `depthMin` (first-person models) are not traced. Compiled with
`-DF4FWD_OFF` the file declares nothing and returns 1: that build is the round-trip reference.

The floor: for Effect the edited term is the sun light's ambient colour, the only light the engine gives those
surfaces. Removing it entirely in shadow makes smoke in a shed black, so a share stays (`F4RHI_FWD_FLOOR_EFFECT`,
default 0.35). Water's highlight and scatter go fully (floor 0). Both are look decisions to make in the game.

### 2.3 The glue (`rhi\f4rhi.cpp`, one block before `F4RHI_SunShadows`)

After the sun's mask was drawn (`F4RHI_SunShadows` stage 1, success) `FwdSet` writes one 256-byte block of a
64-block upload ring and calls `N11_SetExtra` with the scene, the instance records (only with `F4RHI_RTGLASS`) and
the block. `FwdClear` takes them away at stage 0 of the next deferred-light pass, at `F4RHI_FgHudless` (called by
the custom-built game before the menus are drawn, whether or not frame generation is on) and in `F4RHI_Frame` (before Present). So tracing is on from the sun
pass to the menus, which is where the forward stage (0x142856b70) runs, and is off for whatever is drawn with
another camera before the sun pass (cube maps, the Pip-Boy's 3D). The matrix is valid for the world's camera only;
that is why the window matters and why the Lighting family (drawn for modes 0 and 0x15 only) stays out.

It needs `F4RHI_SHADOWS=1` (no mask, no call). In an interior without a sun stage 1 does not run and nothing is
traced.

## 3. What is built

| Piece | File |
| --- | --- |
| Space-1 bindings, package flags, `N11_SetExtra` | `rhi\native\n11_dxil.h`, `n11_context.h`, `n11_objects.h`, `n11_device.h`, `n11_draw.h`, `n11_geo.h`, `n11.cpp` |
| Shader include and the C++ mirror of its constants | `rhi\fwd\fwd_rt.hlsli`, `rhi\fwd\fwd_rt.h` |
| The scripted edit, compile, checks | `devtools\shaders\fwd.py` (output under `.local\shaders\fwd\`, git-ignored) |
| Package builder | `devtools\shaders\package.py build --fwd fwd/dxil` |
| Test through the layer, bench, pipeline check | `rhi\fwd\test\` (`build.ps1 -Run`) |
| Glue | `rhi\f4rhi.cpp` (`FwdOn`, `FwdSet`, `FwdClear`, four call lines) |
| `dxil_test --package` understands marked entries | `rhi\dxil_test\dxil_test.cpp` |

Building the package (the shader work directory is game data and stays under `.local\`):

```
python -I devtools\shaders\fwd.py write
python -I devtools\shaders\fwd.py compile
python -I devtools\shaders\fwd.py static
python -I devtools\shaders\package.py build --fwd fwd/dxil --out .local\shaders\package\f4rhi_shaders_fwd.bin
```

Default selection: 274 pixel shaders (258 Effect, 16 Water), 771 edits; with `--families Effect,Water,Lighting`
286 and 783.

## 4. Offline results (M)

| Check | Result |
| --- | --- |
| `rhi\build.ps1` | `f4rhi.dll` builds |
| `rhi\test_native.ps1` | 112 PASS, 0 FAIL, without and with `F4RHI_GEO_WORKERS=2` (after the layer change and again after the glue) |
| `rhi\dxil_test` | 53 checks, 0 failed, NVIDIA and WARP. `--package` on the 2,013-entry package: without the switch 1,739 given and 274 switched off, with it 2,013 taken, 0 refused |
| `fwd.py compile` / `static` | 548 of 548 builds; signatures and space-0 bindings equal to the plain rebuild in every shader; every ray-query build declares exactly `cb0,space1 t0,space1 t1,space1` |
| Round trip, visibility forced to 1 (`F4FWD_OFF` build against the plain rebuild and the original DXBC; 286 shaders, seeds 1 to 10, 2,860 cases) | The `F4FWD_OFF` build never behaves differently from the plain rebuild. WARP, tolerance and bit-exact: 2,860 of 2,860 match the original. NVIDIA, tolerance: 2,826 match, 34 (Effect) differ from the original in the plain rebuild too, identically. NVIDIA bit-exact: 2,821 and 39 (34 Effect, 5 Lighting), same |
| `rhi\fwd\test` through the layer | 39 checks, 0 failed, NVIDIA and WARP: marked entry off by default and the picture equal to the reference; a ray-query shader without the mark is refused by Direct3D 12 and falls back; bad flag / mask refused; with the switch: nothing bound → lit; behind an opaque occluder the blended quad keeps only the floor (51,38,25 against 204,153,102 lit); cut-out flag; glass tint (127,153,45); constants changed mid-frame; a pipeline without extras untouched. Each as draw calls, as packets, and as packets on 2 worker threads. Cache file `.dxil.rt` written and accepted, `.dxil` used again without the switch |
| `fwd.py pso` | All 274 ray-query builds make a pipeline with the extended root signature on both adapters; all 274 are refused without it (so the mark is what keeps them out) |

Weak spot of the round trip: in about 1,900 of the 2,860 cases the original shader's output had a single value over
the test picture, so those cases say little about the edited term. The harness's weak-input seeds (2000 and up) were
not run for this set.

### GPU cost (M, `fwd_test.exe --bench`, RTX 5090, 2560x1440, 8 blended full-screen layers, GPU shared, noisy)

| Scene | Plain shader | Tracing added, per full-screen layer |
| --- | --- | --- |
| 3 instances | 0.07 to 0.09 ms | +0.06 to 0.11 ms |
| 2,000 instances, 16 M instanced triangles, 8% of pixels lit | | +0.19 to 0.36 ms |
| 20,000 instances | | +0.24 to 0.33 ms |
| ray-query build, tracing off (nothing bound) | within 0.02 ms of plain | |

For scale: the game's one-ray sun pass over the whole picture is 0.93 ms at 1440p (BASELINE_CHECKS, R10). Blended
pixels overlap; a fire or a smoke column with 10 layers over a tenth of the screen is about one layer. Worst case to
look for in the game: a screen-filling dust or fog effect with many layers. `F4RHI_FWD_MAXDIST` limits tracing to
near surfaces if that is needed.

## 5. The cheaper alternatives

| Idea | Verdict |
| --- | --- |
| Draw depth into the cascade target (DS 6) from the ray tracing scene, to serve unmodified DXBC shaders | **Serves no forward shader.** None of them samples target 6 in the main view (section 1). The `sun` worktree looked at the same idea for god rays (`main_thread_cost.md` 9.9, option b) and turned it down as large (the scene holds acceleration structures, not rasterisable buffers; cross-API writes into the game's array; matrices must match) and wrote ray-marched shafts in the DLL instead. Not duplicated here |
| One low-resolution cascade kept for forward surfaces | Same: nothing would read it. It would need the same shader edit as tracing, plus the cascade's CPU cost that `F4RHI_SUNCASCADES` exists to remove |
| Froxel / visibility volume: trace once into a small 3D texture, forward shaders sample it | Viable and cheaper per layer (one trilinear fetch). It still needs the shader edit and a space-1 texture, a pass to fill it (about 160x90x64 = 0.9 M rays a frame, cheaper than one full-screen layer), and gives blurred shadow edges, which suits smoke and is wrong for glass panes. Keep as the fallback if the per-layer cost of section 4 shows up in the game; the layer extension and the edit are the same, only `F4FwdSun` changes |

## 6. In the game: recipe and pass criteria

Preparation: build the package (section 3), set `F4RHI_DXIL_PACKAGE` to it (or copy it beside the executable as
`f4rhi_shaders.bin` and set `F4RHI_DXIL=1`). Native mode.

1. **Inventory check, no new code involved.** `F4RHI_SHADOWS=1`, then the same with `F4RHI_SUNCASCADES=7`, at a
   place with glass, water and a fire in view (a Sanctuary house interior wall with a window, the river, a cooking
   fire) at morning light. Pass: blended surfaces look the same in both runs (R8: skipping the cascades changes
   nothing on them). If a blended lighting-shader surface does change, the unreachable branch of section 1 is
   reachable after all: add `Lighting` to the families and revisit.
2. **Package alone**, `F4RHI_DXIL_RT` unset. Log: "... marked entries not used without F4RHI_DXIL_RT=1". Pass:
   picture and frame time as with the plain package (S4).
3. **`F4RHI_DXIL_RT=1`** with `F4RHI_SHADOWS=1`, run twice (the first fills `f4rhi_pipelines.bin.dxil.rt`). Log:
   "forward surfaces: effect and water shaders trace toward the sun ..." once, then "handed to the layer on N
   frames, taken away M times" with M close to N. Pass (R8):
   - smoke, fire glow, magic effects and glass inside a building's shadow are darker than the same effect in the sun,
     and the boundary lies where the deferred shadow on the ground lies (no offset, no swimming when the camera
     turns: that would be the matrix);
   - water in the shadow of a bridge or building loses its sun glitter there and keeps it outside;
   - the Pip-Boy, the inventory's 3D item, the workshop preview, the main menu and loading-screen models are
     unchanged (they are outside the window);
   - the first-person weapon's effects (muzzle flash, laser) are unchanged;
   - nothing flickers per frame; no device removal; interiors without a sun unchanged.
4. With `F4RHI_SOFTSHADOWS=1` and `F4RHI_RTGLASS=1`: a smoke cloud behind a coloured window takes the window's tint.
5. L6: with `F4RHI_GGX=1` as well. The GGX track replaces deferred shaders only; pass is that forward surfaces under
   step 3 still sit plausibly next to GGX-lit opaque surfaces (no forward surface brighter than the lit ground next
   to it in shadow). L6 proper (forward surfaces lit by the same model) is not done by this work: it only removes
   the missing sun shadow.
6. Cost: `measure` at a place with heavy blended coverage (a vertibird crash fire, a dust storm) with and without
   the switch. Expect section 4's numbers times the overdraw.

Tuning: `F4RHI_FWD_FLOOR_EFFECT` (0.35), `F4RHI_FWD_FLOOR_WATER` (0), `F4RHI_FWD_BIAS` (2 units) and
`F4RHI_FWD_SLOPE` (0.002 per unit of distance), `F4RHI_FWD_MAXDIST` (0: no limit), `F4RHI_FWD_CUTOUT=0` (leaves and
fences cast nothing instead of solid-card shadows). Narrowing a wrong picture: `F4RHI_DXIL_FAMILY`,
`F4RHI_DXIL_PSO`, `F4RHI_DXIL_RANGE` as for any package.

## 7. Not verified, and risks

- Nothing ran in the game. The glue compiles and the DLL builds; its call window, the matrix convention
  (`RayViewArgs::clipToWorld` with the render size from `RenderW/RenderH`, origin 0,0) and the thread it is called
  on are from the source.
- Effect-shader surfaces drawn **before** the sun pass in the main view (opaque effect geometry in the G-buffer
  stage, if any) are outside the window and stay unshadowed; blended ones after it are shadowed. Visible as an
  inconsistency if such surfaces exist next to each other.
- If dynamic resolution or a letterboxed viewport draws the world into a rectangle other than (0,0,RenderW,RenderH),
  shadows on forward surfaces are offset. Step 3's "no offset" criterion catches it.
- Cut-outs are not textured in this ray (the game shader cannot reach the atlas): a leaf card shadows smoke as a
  solid quad, or not at all. The deferred picture uses the textured test. Mismatch at foliage edges.
- A blended effect surface that is itself in the scene as glass (with `F4RHI_RTGLASS`) starts its ray 2 units off
  itself; thick or layered glass may tint itself.
- The instance-record offsets used for the tint are the ones `rt_next.md` already lists as source-only.
- The scene's buffers can be reallocated by the DLL when the scene grows; the addresses are handed over again every
  frame and taken away before Present, but packets recorded by workers earlier in the frame rely on the DLL's
  existing wait before it frees (as the mask pass does).
- 6 more root words on every pipeline when the switch is on (54 of 64): no measurable cost offline; pipelines are
  cached separately, so the first run with the switch compiles everything again.
- The floor for Effect is a look decision; 0.35 is a starting value, not a measured one.
- The Lighting family edit exists and round-trips but is not packaged by default and has no valid matrix for the
  cameras it draws with.
- Merge: the `sun` branch edits `F4RHI_SunShadows` too. This branch adds one line after the mask is drawn, one at
  stage 0, one each in `F4RHI_Frame` and `F4RHI_FgHudless`, and one new block above the function.

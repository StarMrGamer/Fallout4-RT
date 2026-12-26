# f4shadertest

Runs several compiled variants (DXBC or signed DXIL containers) of one shader on identical inputs with
Direct3D 12 and compares their outputs against the first variant. No window, no swap chain.

    powershell -NoProfile -ExecutionPolicy Bypass -File devtools\shaders\harness\build.ps1     # -> .local\shaders\harness\f4shadertest.exe (+ .pdb, .map)
    powershell ... build.ps1 -OutDir <folder>                                                     # build somewhere else (the main exe may be in use)
    python devtools\shaders\harness\selftest.py [--adapters NVIDIA,WARP] [--exe <path>]           # exit 0 = all checks passed

    f4shadertest.exe --cases <file> --out <results.tsv> [--adapter NVIDIA] [--abs 1e-4] [--rel 1e-3]
                     [--dump <dir>] [--only <caseid>] [--debug] [--gbv] [--resume] [--timeout <seconds, default 20>]
                     [--no-supervisor]

`--adapter` is a case-insensitive substring of the adapter description; `WARP` selects the Microsoft Basic
Render Driver. `--dump` writes `<dir>\<case>_<variant>_<output>.bin` (tightly packed bytes, characters
other than `A-Za-z0-9._-` replaced by `_`). `--debug` enables the debug layer if it is installed, `--gbv`
additionally GPU-based validation (neither was tested: the layer is not installed on the development machine).
`--no-supervisor` runs everything in the one process (see Robustness).

Exit codes: 0 run completed (whatever the results), 2 bad arguments / no adapter / unreadable case file,
3 a GPU wait timed out without device removal (see Robustness), 4 the device could not be recreated.
Any other code is the exception code of a crash that could not be handled by a restart (see Robustness).

## Case file

Plain text. Empty lines and lines starting with `#` or `---` are ignored. Numbers are decimal or `0x` hex.
Paths are the rest of the line (spaces allowed), relative to the current directory. Directives inside a
case may come in any order.

    case <id>
    stage ps|vs|cs|tess
    variant <name> <path>            2 or more; the first is the reference; names unique within the case
    variant <name> <hs path> | <ds path>     stage tess: hull and domain shader, separated by a `|`
    cb <reg> <hex>                   1..65536 bytes; at most 24 per case
    tex <reg> <kind> <type> <seed>   kind: buffer 1d 1darray 2d 2darray 2dms 3d cube cubearray
    rawbuf <reg> <bytes> <seed> [type]             ByteAddressBuffer; bytes rounded up to 4
    structbuf <reg> <stride> <count> <seed> [type] stride multiple of 4, <= 2048
    smp <reg> linear|point|cmp
    uav <reg> <kind> <type> <stride> <count> <seed>   kind: buffer raw struct 1d 2d 2darray 3d
    end

    pixel stage:
    feeder <path>                    vertex shader; give one line per container kind (see below)
    ia <SEMANTIC> <index> float|uint|sint
    vertices <count> <hex>           count*16*(number of ia) bytes; triangle list
    target <slot> float|uint|sint    slot 0..7; slots may be sparse
    depth 0|1
    size <w> <h>                     1..2048, default 16 16
    instances <n>                    optional, default 1

    vertex stage:
    ia / vertices / instances as above (point list). With no ia lines write `vertices <count>` without hex.
    so <SEMANTIC> <index> <startcomp> <ncomp> float|uint|sint     at least one

    compute stage:
    dispatch <x> <y> <z>

    tessellation stage (feeder VS -> hull shader -> domain shader -> stream output [-> pixel shader]):
    feeder <path>                    vertex shader whose outputs are the hull shader's inputs; one per container kind
    ia / vertices / instances as above; the vertices form a patch list
    controlpoints <n>                1..32 control points per patch; the vertex count must be a multiple
    topology point|line|triangle     what the tessellator emits (the hull shader's outputtopology; triangle_cw/ccw -> triangle)
    so <SEMANTIC> <index> <startcomp> <ncomp> float|uint|sint     outputs of the DOMAIN shader; at least one
    somax <primitives>               optional: capacity of the stream-output buffer (default: worst case, see below)
    raster <w> <h>                   optional: also rasterise into a float target (output rt0)
    pixel <path>                     pixel shader for raster; one per container kind

Types: `float unorm uint sint depth float1 uint1 sint1`.

**Deviations from the original specification**

* `feeder`: Direct3D 12 rejects a pipeline that mixes a DXBC and a DXIL shader (E_INVALIDARG). Give two
  `feeder` lines, one DXBC and one DXIL build of the same vertex shader; each variant is paired with the
  first feeder of its own container kind (a container with a `DXIL` part is DXIL). A variant with no feeder
  of its kind gets status `error`. A variant that is not a container at all uses the first feeder.
* `rawbuf` / `structbuf` take an optional trailing type that selects the fill (default `float`).
* For `uav raw` and `uav struct` the type selects fill and comparison (see below); stride is ignored except
  for `struct`, count is ignored for texture kinds (write 0).
* Samplers are static samplers in the root signature, not a sampler heap.
* Extra options `--resume`, `--timeout`; extra TSV column `detail`.
* `stage tess` (not in the original specification): every variant is a complete hull + domain pair of one
  container kind; a pair that mixes DXBC and DXIL gets status `error`. Each variant is combined with the first
  `feeder` (and, with `raster`, the first `pixel`) of its own kind, as in the pixel stage.

## Semantics

Root signature (per case, version 1.0, visibility ALL, space 0): one descriptor table with all SRVs and
UAVs (consecutive registers share one range, so resource arrays bind), one root CBV per `cb`, static
samplers. A shader may use fewer resources than listed; a shader that declares one that is not listed
fails pipeline creation (`pso_failed`).

Constant buffers are 64 KiB, zero padded after the given bytes.

Resources (SRVs are created once per case; UAV contents and the stream-output buffer are re-uploaded before
every variant):

| kind | size | SRV mips |
|---|---|---|
| buffer | 64 elements (uav: `count` elements) | |
| 1d / 1darray | 16 / 16 x 4 slices | 5 |
| 2d / 2darray | 16x16 / 16x16 x 4 slices | 5 |
| 2dms | 16x16, sample count 1 | 1 |
| 3d | 8x8x8 | 4 |
| cube / cubearray | 8x8 x 6 / x 12 (2 cubes) | 4 |

UAV textures have a single mip. `uav` has no 1darray, 2dms, cube kinds; `tex` has no raw/struct kinds.

| type | tex format | uav format | fill per component |
|---|---|---|---|
| float | R16G16B16A16_FLOAT | R32G32B32A32_FLOAT | tex: `(x>>22)/1024`; uav: `(x>>8)/2^24` |
| unorm | R8G8B8A8_UNORM | same | byte `x>>24` |
| uint / sint | R32G32B32A32_UINT / _SINT | same | `x>>24` / `(x>>24)-128` |
| depth, float1 | R32_FLOAT | same | `(x>>8)/2^24` |
| uint1 / sint1 | R32_UINT / R32_SINT | same | as uint / sint |

raw and struct buffers are filled as 32-bit words: `float`/`depth`/`float1` -> `(x>>8)/2^24`, `uint*` ->
`x>>24`, `sint*` -> `(x>>24)-128`, `unorm` -> random bytes. `x` is xorshift32 (`x^=x<<13; x^=x>>17;
x^=x<<5`, value taken after each step, seed 0 replaced by 0x9E3779B9), one step per component, in
subresource order (mips within array slice), then z, y, x, component.

Samplers: `linear` MIN_MAG_MIP_LINEAR wrap; `point` MIN_MAG_MIP_POINT wrap; `cmp`
COMPARISON_MIN_MAG_LINEAR_MIP_POINT, LESS_EQUAL, clamp. LOD range unbounded.

Pixel stage: each ia element is 16 bytes (R32G32B32A32_FLOAT/_UINT/_SINT, offset 16*i, slot 0, per
vertex). Targets are R32G32B32A32_FLOAT/_UINT/_SINT cleared to 12345(.0). `depth 1` binds D32_FLOAT cleared
to 0.5, func ALWAYS, write on. Viewport and scissor cover `size`, depth range 0..1. Cull none, solid,
depth clip enabled (vertices with z outside 0..w are clipped), no blending, sample count 1.

Vertex stage: point list, `count` vertices x `instances`, no pixel shader, rasterization disabled, stream 0
to one buffer prefilled with 0xCD bytes.

Tessellation stage: `controlpoints`-point patch list, `count`/`controlpoints` patches x `instances`. cb / tex /
smp / rawbuf / structbuf are visible to all stages. Stream 0 of the domain shader goes to one buffer
(prefilled with 0xCD) that holds `somax` primitives, by default the worst case for tessellation factor 64:
patches x 8450 triangles (2 x 65^2) or patches x 4225 points / line segments; at most 4096 patches and 1 GiB.
Stream output of a tessellated draw is a list of whole primitives (3 vertices per triangle, shared vertices
repeated) in the order the tessellator emits them. The number of primitives is read with a stream-output
statistics query; when more primitives were generated than the buffer holds the variant gets status
`so_overflow`. Without `raster` there is no pixel shader and rasterization is off. With `raster`: one
R32G32B32A32_FLOAT target of the given size cleared to 12345, rasterizer state as in the pixel stage, no
depth buffer. Tessellation factors are whatever the hull shader computes from the case's constants: NaN or
<= 0 culls the patch (0 vertices, which is a valid, comparable result); the pipeline clamps to the hull
shader's maxtessfactor.

Outputs and comparison (every variant against the first, including the first against itself):

| output name | data | comparison |
|---|---|---|
| `rt<slot>` | w*h*4 values | float: tolerance; uint/sint: bit-exact |
| `depth` | w*h floats | tolerance |
| `so<i>_<SEMANTIC><index>` | vertices*instances*ncomp values, i = index of the `so` line | by the entry's type |
| `so_vertices` | stage tess: 1 value, the number of vertices written (primitives x 1, 2 or 3) | bit-exact |
| `so<i>_<SEMANTIC><index>` (tess) | so_vertices*ncomp values | by the entry's type; a different vertex count makes every element a mismatch (`inf`) |
| `uav<reg>` | whole resource (all array slices / depth slices) | float, float1, depth: tolerance; unorm: bit-exact per byte; uint*/sint*: bit-exact per word |

`uav raw|struct` with type float/float1/depth: 32-bit words; identical bits are equal; two words that both
look like normal floats or zero (exponent not 0 and not 255) are compared with the tolerance; anything
else that differs is a mismatch. With the other types every word is bit-exact.

Tolerance: equal if both NaN, or the same infinity, or `|a-b| <= abs + rel*max(|a|,|b|)`.

## Results

TSV with a header line and 12 columns:

    case  variant  output  status  elements  mismatches  max_abs  max_rel  ref_nonfinite  ref_clear  ref_distinct  detail

* One row per (case, variant, output) with status `ok` or `mismatch`. `elements` counts components (bytes
  for unorm uavs). `max_abs`/`max_rel` are over all elements, `inf` when a finite value meets a non-finite
  one; for integer data they are the numeric difference.
* `ref_*` describe the reference output: non-finite floats; values still equal to the clear value (12345
  for targets, 0.5 for depth, the 0xCDCDCDCD prefill for stream output, the initial contents for uavs);
  number of distinct values capped at 1000.
* A variant that did not run has one row with output `-`, status `pso_failed` | `device_lost` | `error` |
  `so_overflow` and the reason in `detail` (`hr=0x...` for pso_failed).
* A variant that ran while the reference did not: status `error`, detail `no reference output`.
* One row per (case, variant) with output `*` and status `summary`: totals (elements, mismatches), maxima
  (max_abs, max_rel, ref_distinct), sums (ref_nonfinite, ref_clear); `detail` starts with the overall
  result `ok` | `mismatch` | `pso_failed` | `device_lost` | `error` | `so_overflow`, followed by `; reason` if
  any. A case that was run again after a crash has `; retried after crash: <what crashed>` appended to the
  detail of its summary rows (see Robustness).
* A case that cannot be parsed or validated gets `error` rows for each of its variants.

The file is written and flushed after each case. Progress goes to stdout every 50 cases; the counters
there are per case (worst variant; `so_overflow` counts as error). The last line (`done: ...`) ends with
`crashes <n> (retried ok or with a result: <m>)`.

## Robustness

* Failed pipeline creation (also an exception inside the driver): `pso_failed`, the run continues.
* Device removed: the current and the remaining variants of the case are `device_lost`; the device is
  recreated and the run continues with the next case.
* A wait longer than `--timeout` with the device not removed (WARP has no watchdog): the case is recorded
  as `device_lost` (`timeout ... device not removed`), the file is flushed and the process exits with
  code 3. Run the same command again with `--resume`: cases that already have a summary row are skipped and
  rows are appended. Loop while the exit code is 3.
* `<results.tsv>.current` holds the id of the running case, the attempt number and the counters so far.
* Crashes. The work runs in a child process (the same exe started with `--child`; the child dies with the
  parent). A fault on any thread (first-chance access violations etc. included, so also those that
  pipeline creation survives) is written to stderr and appended to `<results.tsv>.crashlog`: exception code,
  faulting module + offset, access address, a stack of module-relative return addresses, case, variant,
  phase (`build`, `pso`, `exec-record`, `exec-submit`, `readback`, `pso-release`, `teardown`, `compare`,
  `between-cases`, `shutdown`), thread. Offsets in f4shadertest.exe resolve with f4shadertest.map / .pdb.
  When the child dies of an unhandled exception the supervisor starts it again with `--resume`: the case
  that was running is run once more (its summary rows get `; retried after crash: ...`), and if the process
  dies in the retry too the case is recorded as `error` (`process died during this case in a previous run
  and again in the retry: ...`) and the run goes on with the next case. The exit code stays 0. The
  supervisor gives up (and returns the exception code) only when the process dies outside of a case or
  twice at the same case and attempt.
* Without the supervisor (`--no-supervisor`, or when the supervisor itself is killed) run the same command
  again with `--resume`; the same retry-once rule applies.

## Limits

* A DXIL pixel shader needs a DXIL feeder (see above).
* `2dms` is a Texture2DMS view of a single-sample texture.
* The stream-output filled-size counter is not checked (the NVIDIA driver leaves it at 0 although the data
  is written); in the vertex stage unwritten data shows up as `ref_clear`, the tessellation stage uses the
  stream-output statistics query instead.
* Tessellation: stream 0 and one stream-output buffer only; no geometry shader; the raster target is always
  one float target without depth; the hull shader's topology has to be stated in the case (`topology`).
  The order of the tessellated vertices is the implementation's: results are comparable between variants on
  one adapter, not between adapters.
* Typed UAV formats other than the single-component 32-bit ones can only be read by a shader if the
  adapter supports additional typed UAV loads.
* No geometry stage, hull/domain only as a pair (`stage tess`), no multisampling, one vertex buffer slot, register space 0 only, no
  resource arrays with gaps, no unbounded arrays.
* A deliberately hanging shader on a hardware adapter causes a driver timeout (TDR), which can disturb
  other processes using that GPU; the self-test exercises the timeout path on WARP only and device removal
  with ID3D12Device5::RemoveDevice.

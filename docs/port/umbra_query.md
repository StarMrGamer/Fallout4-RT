# The Umbra visibility query: how it runs, why the main thread waits in it, and what can shorten that

Written 2026-12-25 in the `w3-umbra` branch, from the source. **Nothing was run in the game for this document**; every
gain below is an estimate and every switch is "prepared, not run" (P7). Follows `main_thread_cost.md` 3.4 and C5.
Checks: P6, P7, G1/G2/G6, A5. File names are in `src\f4staging\` without the `f4blk_` prefix unless they start with
`rhi\`, `include\` or `f4global\`.

The measurement that started it (the development machine, a Ryzen 7 9800X3D, 4K with DLSS balanced, river bank facing Cambridge): 0.88 ms a
frame of the main thread waiting inside `MultiCellVisibilityData::DoQuery` 0x1427ae4b0, 0.00 facing the city.

## 1. How the query runs

**Launch.** `Main::OnIdle` 0x140d38e60 (`140d30000_8_o2.cpp`): when time runs it wakes the thread that submits the
frame's job lists (`FUN_140cbcf70`), and the next thing it does is `FUN_140d3c120` (`140d30000_c_o2.cpp`:36: the
camera's update, then `LaunchQuery` 0x1427ae2f0, `1427a0000_e_f4.cpp`). `LaunchQuery` (only with
`bDoMultithreadedVisQuery:General`, `DAT_1438c41d0`, and `bPreCulledObjectsEnabled:General`) prepares four
`BackgroundQuery` slots (0x19220 bytes each: an `Umbra::Query`, a camera transform, a bit set of visible objects, an
occlusion buffer of its own) and submits four jobs on the job list "VisibilityQuery" (`1427a0000_d_f4.cpp`:650:
priority 1, 4 threads).

**The tiles.** Each job (`FUN_1427b5a90`, `1427b0000_5_o2.cpp`) calls `Umbra::Query::queryPortalVisibility`
0x1428b5430 with (flags 0 or 2, distance `DAT_14671ec34` or `fPreVisCameraZShift` in the shifted mode,
`fAccurateOcclusionThreshold:General` through `DAT_1438c4178`, job index, **4 jobs**, grid width 0). Umbra's occlusion
buffer is 4 x 4 tiles of 16 pixels; `Transformer::init` 0x1428fc930 (`1428f0000_c_o2.cpp`:368) gives job *i* of *n* a
rectangle of it: 2 x 2 quarters for 4 jobs (3 x 2 for 6, 4 x 2 for 8; up to 16 jobs are accepted). Each job walks the
portal graph and rasterises occluders for its own quarter of the screen (`PortalCuller`, software depth, no GPU), so
its cost follows how far the view reaches in that quarter: nothing in a street, the whole far bank across open water.
There is no fallback path: it is the same code doing more.

**The job threads.** `BSJobs` makes min(`iMaxJobThreads:General` (default 32), logical processors) threads, normal
priority, no affinity; threads 0 to 5 serve the primary ring, the rest a secondary ring that only lists made with
more than 6 threads or "force parallel" use. The view query, the shadow query (5), the accumulation (3) and the frame's
lists (6 each, priority 0x23) all run on **the same six primary threads**. An idle one sleeps on a shared semaphore
(no spin); a busy one takes the pending list of lowest priority number at its next job boundary, so the query goes
first but does not interrupt a running job. The frame's lists are submitted by the thread `OnIdle` woke a few lines
before the launch.

**The wait.** `DrawWorld::DoUmbraQuery` 0x14284f1d0 is the first thing in `Render_PreUI` and calls `DoQuery`
(`1427a0000_e_f4_mbsscraparray-bstarray.cpp`). It releases the renderer lock, waits on the list's auto-reset event
(`QueryDoneEvent.Wait()`, `WaitForSingleObjectEx`, set by the job thread that finishes the last tile), merges the four
bit sets and occlusion buffers, and turns bits into the visible ID list. Between the launch and this wait the main
thread runs the rest of `OnIdle` (the player's and the world's updates). **The wait is the query's wall time minus that
stretch**, which is why it is 0 where the query is short.

**The second half.** With sun shadows on (`DAT_1438c938c`) `DoQuery` then, on the main thread: tests the dynamic
objects against the occlusion buffer, sets up Umbra's shadow culler (`FUN_1428aa810`), runs **five** shadow-caster
tiles of which the main thread runs one and waits for four (`ShadowQueryDoneEvent.Wait()`, job list
"VisibilityShadowQuery": priority 0, 5 threads), and tests the dynamic objects against the culler; the same again for
rain. `main_thread_cost.md` 3.4 has this half at 7.9 to 9.5% of the main thread. Its output (the pre-culled shadow ID
list `DAT_1467222c0` and object queue `DAT_146722298`) has one reader, `FUN_14280a160`, called only by the sun's
`BSShadowDirectionalLight::AccumulateFromLists` 0x1428ca7d0 (`1428c0000_a_f4.cpp`:250). **With `F4RHI_SUNCASCADES=95`
and the caster feed, the play configuration, no frame calls it: the whole half is computed and thrown away.** The
sampled wait can be either wait; the profile does not say which. `F4RHI_UMBRA_STATS` does.

Settings that feed the query: `bDoMultithreadedVisQuery:General`, `bPreCulledObjectsEnabled:General`,
`fAccurateOcclusionThreshold:General` (`DAT_1438c41e8`), `fPreVisCameraBufferNear:General`,
`fPreVisCameraZShift:General`, `iMaxJobThreads:General`; `bUsePreCulledObjects:Display`. No resolution, object or
portal budget is a setting: the buffer size and the tile count are constants.

## 2. Our own threads

None of the DLL's helpers is at work between the launch and the wait: the scene-job pool runs inside `RayViewBuild`
(the lights hook, late in `Render_PreUI`) and spins for at most 1 ms after a pass; the caster feed's thread runs from
the frame's first registration (after `DoUmbraQuery`) to `RayViewBuild`; the scene-prep worker is already below normal
priority. Moving or pinning them would not change this wait. What does share the six job threads with the query is
the game's own frame lists.

## 3. Options, ranked

| # | What | Gain (estimate) | Risk | State |
|---|---|---|---|---|
| 1 | **Leave the sun's shadow-caster half out when nothing reads it** (`F4RHI_UMBRA_NOSHADOW=1`) | the whole second half on the main thread: its set-up, one tile, its wait, a dynamic-object pass; 0.3 to 0.6 ms a frame by the 3.4 shares, more at a low sun; four job threads freed | one frame of the game's cascades without previs casters when the cascades come back | built |
| 2 | **Launch before the frame's lists are woken** (`F4RHI_UMBRA_EARLY=1`) | the tiles start at once instead of at the six threads' next job boundary: whatever the start delay in the stats line is | none for the picture; the frame's lists start up to four threads short | built |
| 3 | **More tiles** (`F4RHI_UMBRA_JOBS=6` or 8) | up to a third of the query's wall time when it is traversal-bound and the tiles are even; less when one tile holds the horizon | the reported set can differ at tile borders (never fewer visible objects); 6 threads for the query while the frame's lists run | built |
| 4 | The main thread runs a tile itself, as the shadow half does | none: a tile takes as long as the wait | medium | not built |
| 5 | Work of ours under the wait | the wait is before anything is accumulated: the DLL has nothing ready to do there (the caster feed and the scene build need this frame's registrations) | - | not built |
| 6 | Coarser occlusion (`fAccurateOcclusionThreshold` in memory) | unknown; fewer accurate occluders means more objects reported and drawn | changes the drawn set (more draws) | not built |
| 7 | Last frame's result when the camera barely moved | the whole query on those frames | pop-in: anything revealed by a moving object or door, and the occlusion buffer the dynamic objects are tested against is a frame old | not built |

## 4. What is built

DLL: `rhi\hitch\umbra_query.inl` (export `F4RHI_Umbra`), two lines in `F4RHI_SunShadows` stage 2 (`rhi\f4rhi.cpp`).
Game: `include\f4rhi_umbra.h`; `Main::OnIdle`, `LaunchQuery`, the tile job `FUN_1427b5a90`, `DoQuery`;
`build\units\016.json`. Changed-function list grows by 0x1427ae2f0, 0x1427b5a90, 0x1427ae4b0 (0x140d38e60 was on it).
With no switch set the game calls the export about a dozen times a frame and every call returns 0.

- `F4RHI_UMBRA_STATS=1`: every 600 frames `umbra: 600 frames, ms a frame on the main thread: DoQuery ..., of it
  waiting for the view query ..., shadow / rain part ... of it waiting ...; View query, N tiles ...: launched ... ms
  before DoQuery; the last tile to start began ... after the launch, the last to end ended at ...; a tile's run ... at
  most, ... all tiles together`.
- `F4RHI_UMBRA_NOSHADOW=1`: `DoQuery` takes `abDirectionalShadow` as false on a frame that follows one whose stage-2
  answer had bits 1, 2, 4 and 16 and was not the accumulate-every-fourth-frame plan. The lists stay empty
  (`BSPreCulledObjects` empties them every frame).
- `F4RHI_UMBRA_EARLY=1`: the same `FUN_140d3c120` call, made before `FUN_140cbcf70` instead of after; the later call
  finds the query out (`FUN_1427ae2d0`) and does nothing.
- `F4RHI_UMBRA_JOBS=N` (5 to 8): `LaunchQuery` makes an array of N slots the way the constructor makes four, sets the
  list's thread count to min(N, 6) and tells the DLL N; the tile job and `DoQuery`'s merge ask the DLL for N.

## 5. Not verified

Everything in the game (G2, A5, the frame time). Which of the two waits the profile sampled. That Umbra's tiles for 5
to 8 jobs give the same visible set as 4 in practice (by its contract each tile is conservative). The one-frame
cascade case of NOSHADOW was reasoned, not seen. `DAT_14671ec34` (the query's distance) has no writer in the source
read here.

# Glowing shapes as lights (`F4RHI_EMISSIVE_LIGHTS`)

Branch `w3-emissive`, 2026-12-25. **Never run in the game.** Off unless `F4RHI_EMISSIVE_LIGHTS=1`; with the switch
unset no code of it runs and no list changes. Check R11 (the lamps' pass) carries the dated note.

## What it does

A sign, a screen or a glowing panel in Fallout 4 is drawn bright but lights nothing: the level designers put
invisible lights beside the ones they cared about. With the switch on, a glowing shape **that has no light of the
game beside it** becomes one to four lights of our own, which the lamps' pass (`F4RHI_LIGHTSHADOWS`,
`rhi\rt\rt_lights.hlsl`) lights and shadows as any other light, and which the indirect light's hits read
(`LocalLights`, `rt_common.hlsli`) for the bounce. No pass was added and no shader of the lamps' pass was changed:
the lights are ordinary entries of the two lists.

## What is a source, and what is not

| Thing | Source? | Why |
|---|---|---|
| A mesh with a lighting-shader material and an emit colour (`BSLightingShaderProperty` +0xb8 x +0xc8): lit signs, screens and panels modelled so, glowing fungus, lit windows that are part of the cell, bulbs | yes | it is in the scene's list of glowing shapes (`lcls.glow`), which the light classes already keep |
| The same with a glow map (shader flag 38) | yes, at a fixed share | the map's mean is worked out on the GPU (the colour table) and the processor does not have it: the emit colour counts as x `F4RHI_EMISSIVE_LIGHTS_GLOWMAP` (0.3) |
| Effect-shader meshes (`BSEffectShaderProperty`): most neon tubes' glow, flames, glow planes, light-beam cards, some screens | **no** | blended meshes are left out of the ray tracing scene before an instance is made (`SKIP_ALPHA`, `f4rhi.cpp` `SceneGeometry`), and the effect material's offsets (+0x48, +0x84) were never checked in the game. Fog cards and fake light shafts are effect meshes too and would have to be told apart first |
| Fire | **no** | flames are effect meshes and particles; the game places a real light with nearly every fire |
| Distant buildings' lit windows | no | LOD meshes are not in the scene |
| A shape with a game's light near it | no | that light is its lamp (below) |

## The rules (`rhi\rt\rt_emissive.h`, `EmissiveLightsFor`)

- **Colour**: the material's emit colour x scale as the game's shader shows it (`pow(colour x scale, 2.2)`), followed
  slowly (8 % a frame), so a flickering emit scale gives a steady light.
- **Shape**: the mesh's box, surface area and mean normal in its own space, worked out once when its bottom-level
  structure is made (`MeshGlowShape`; by the hitch worker when that prepares the mesh). A mesh over 20,000 triangles or
  without usable data counts as a ball a third of its bound.
- **Power** = `F4RHI_EMISSIVE_LIGHTS_SCALE` x luma x area / pi (a closed shape shows a quarter of its area to a side),
  shared among the shape's points.
- **Reach** = where an inverse-square light of that power falls to 0.02: `sqrt(power / 0.02)`, at most
  `F4RHI_EMISSIVE_LIGHTS_RADIUS` (256 units). Under `F4RHI_EMISSIVE_LIGHTS_MIN` (40 units) the shape gets no light.
- **Colour of the light**: such that the game's falloff `(1 - d / radius)^2.2` gives what the inverse square gives at
  a third of the reach; at most `F4RHI_EMISSIVE_LIGHTS_CAP` (0.6). With the reach not cut that is a luma of 0.44 for
  every source: a bigger or brighter shape reaches further, it never floods. For scale: a 24 x 18 unit screen with
  an emit value of 1 reaches about 80 units (a little over a metre).
- **One-sided flat shapes** (mean normal over 0.7 long, material not two-sided): hemisphere lights 2 units off the
  face. They light only what is in front, so the wall behind is not lit and the shape is not in its own light's way.
- **Other shapes**: point lights along the middle whose shadow rays stop short by the smallest half extent + 4 units
  (the `LIGHT_SKIP` bits of a bulb in its shade), 60 at most.
- **Long shapes**: one more point for every 96 units of the longest axis, 4 at most.
- No specular from these lights.

## Which shapes get a light (`f4rhi.cpp`, `EmissiveLightsBuild`)

- **Not one with a lamp.** A shape is some light's lamp when a light of the game that is not an effect (muzzle
  flash, Pip-Boy) or a fill stands within the distance at which the light classes call a light a fixture
  (`clamp(0.25 x the light's radius, 48, 256)` + the shape's radius up to 96), times `F4RHI_EMISSIVE_LIGHTS_MATCH`.
  The lights looked at: every light the indirect light reads (in view or not) and those the lamps' pass took last
  frame. Asked every 16 frames a shape; a match holds for 900 frames.
- **Settling**: no light in a shape's first 30 frames (a cell's shapes arrive before its lights).
- **Not one that moves**: a shape whose middle moved more than a unit in the last 300 frames, or that belongs to the
  player's body, gets none (an actor's lamp, a robot's eye, the Pip-Boy: their light would swing through the room).
- **The cap**: `F4RHI_EMISSIVE_LIGHTS_MAX` (32) lights a frame, by reach squared over distance squared (+ 300 units),
  a shape already lit counting double so that the order does not flip as the camera moves.
- **Coming and going**: over `F4RHI_EMISSIVE_LIGHTS_FADE` (45) frames, smoothly. A shape not drawn for 120 frames
  loses its light the same way.
- **Not twice**: an instance whose light is in the lists carries `INST_NOGLOW`, and the indirect light's hits leave
  its own glow out (`rt_gi.hlsl`, `Shade`; reflections still show it). Only while the lamps' pass is on.

## Cost

Processor: one pass over the glowing shapes a frame (two table look-ups for a shape that is lit or whose turn it is),
the lamp question for a sixteenth of them. Not measured in the game; the log line gives it. The mesh's shape costs
one loop over its triangles when it is built, only with the switch on. GPU: no new pass; the lists are longer by the
lights made.

## The log

Once: `emissive lights (F4RHI_EMISSIVE_LIGHTS=1): ...` with every setting. Every 600 frames:

    emissive lights: N shapes glowing, F of them without a lamp, M lights made (K of split shapes), refused: a have a lamp, b settling, c dark, d too small, m moving, e over the 32 a frame; brightest "NAME" ...; CPU x ms a frame (...)

With `F4RHI_EMISSIVE_LIGHTS_LIST=1` one more line for every glowing shape: name, why, emit colour, box, place, light.

## Tests

`rhi\rt\test\lights_test.cpp` check 22 (`rhi\rt\test\build.ps1 -Run` runs `rt_test`; `lights_test.exe` is run by
hand from the repository root): the rules on a panel, a tube, a speck and a dark shape; through the pass a glowing
panel on a wall lights the floor before it and not its wall, a box casts a shadow, the panel does not shadow itself,
the result is within 3 % of brute force and as steady over 12 frames as an ordinary lamp.

`rhi\hitch\test\build.ps1 -Run -Only same` (`RESULT emissive`): a made-up cell of 6,000 objects, a ninth of them glowing, a
light of the "game" beside every 11th, driven through `f4rhi.dll` with the switch on (`F4RHI_HitchTest` op 21): the
lights made and the instance records (with `INST_NOGLOW`) are the same with the helpers' walk (`F4RHI_SCENEJOBS=3`)
as with the single-threaded one, and the line prints what the build of the lights costs the processor there.

## Known weak points

- The lamp question is the light classes' own, and it is generous: a big light 3 metres from a screen is "its lamp".
  `F4RHI_EMISSIVE_LIGHTS_MATCH=0.5` halves the distance.
- The glow map's share is a guess (0.3). A sign whose map is mostly black is too strong, a fully lit one too weak.
- A closed shape hanging on a thin wall: the rays stop a few units short of the light, so a wall thinner than
  that stop behind the shape could let light through. One-sided shapes are not affected.
- Lit windows of the cell become lights facing both ways or inward depending on the mesh.
- The indirect light's own shadow ray toward a light stops 16 units short at most; a round shape larger than that
  shadows part of its bounce light.

# f4rhi 1.0: release notes

## What 1.0 is

Fallout 4 (PC, version 1.10.163) with its renderer moved to Direct3D 12 and ray tracing added. It is the
[f4_decomp](https://github.com/momusdigital/f4_decomp) decompilation of the game with one new module, `f4rhi.dll`,
and small edits to the game's source that call it. With nothing set, the game starts in the configuration it was
developed and measured in:

- the game's Direct3D 11 calls carried out in Direct3D 12;
- ray-traced sun shadows (soft), lamp shadows, one bounce of indirect light, sun shafts, contact shadows;
- GGX highlights in the game's lights;
- DLSS at quality with Ray Reconstruction, Reflex, HDR10 output where the display has HDR on, with highlights up to
  the display's peak;
- fewer hitches and shorter loads; fixes for frame rates above 60 and for menus under a render scale;
- its settings as rows in the game's own Settings > Display menu.

Ray-traced reflections are in the code and in the menu, but **off by default** (see "Known issues").

1.0 is **source only**. There is no game file, no executable and no third-party SDK file in it: you build the two
binaries yourself from your own copy of the game. `README.md` has the steps; `docs\port\CHANGES.md` describes every
change.

It was developed and measured on one machine (RTX 5090, 3840 x 2160, HDR display, Windows 11). On the low-sun test
route there, at DLSS balanced: 6.97 ms a frame on average, 150 presents a second median (one launch); about 11.4 GB of
video memory. The built-in DLSS quality costs more: 9.6 ms against 8.0 ms in one indoor view. There is no measured comparison against the original renderer at that resolution.

## What you need

- **Your own Fallout 4 for PC** and its 1.10.163 executable with plain code, as upstream's README describes. Nothing
  here supplies it or any part of it.
- **Windows 10 or 11, 64-bit.**
- **A graphics card with DXR 1.1** for the ray-traced features. Without it the game's own shadows and lights are
  used.
- **For DLSS, Ray Reconstruction and Reflex: an NVIDIA RTX card and the DLSS files**, which you get from NVIDIA
  yourself under its licence: the DLSS SDK to build, `nvngx_dlss.dll` and `nvngx_dlssd.dll` to run. Without them
  the game runs at full resolution with its own anti-aliasing.
- The build tools listed in `README.md` ("What you need").

## Install

1. Build `f4rhi.dll` and the executable (`README.md`, "Build").
2. **Keep a copy of your original `Fallout4.exe`.**
3. Copy into your Fallout 4 folder:
   - your built executable, renamed `Fallout4.exe`;
   - `f4rhi.dll`;
   - `nvngx_dlss.dll` and `nvngx_dlssd.dll` (NVIDIA cards);
   - `f4rhi_shaders.bin`, if you made the optional shader package.
4. Start `Fallout4.exe`. The game's launcher looks the game's folder up in the Windows registry, so use it only when
   you installed into that folder. Nothing has to be set. Set the game
   itself to borderless at your display's resolution.

The first run compiles pipelines as things are first seen and stutters for it; they are kept beside the executable
for the next run. `f4rhi.log` beside `f4rhi.dll` says in its first lines which mode, adapter and options are in
effect, and why whenever something fell back.

## Settings > Display

The module's rows come after the game's own. Rows marked "(restart)" take effect at the next start. Choices are saved
in `f4rhi.ini` beside `f4rhi.dll`; delete that file to return to the defaults.

| Row | Default | |
|---|---|---|
| DLSS (restart) | Quality | Off / Quality / Balanced / Performance / DLAA |
| Ray Reconstruction (restart) | On | NVIDIA's denoiser for the ray-traced light; needs DLSS |
| Ray-traced sun shadows (restart) | On | |
| Soft sun shadows (restart) | On | |
| Indirect light (restart) | On | |
| Indoor light bounces | One | One / Many / Many, brighter; lifts dark interiors, about 0.4 ms |
| Contact shadows (restart) | On | small shadows where things touch |
| Ray-traced ambient occlusion (restart) | Off | |
| Lamp shadows (restart) | On | |
| Reflections (restart) | **Off** | Off / On / Lite (metal) |
| DLSS frame generation (restart) | Off | Off / 2x; needs `nvngx_dlssg.dll` beside the others. More pictures shown, about 10 ms more delay; little to gain on a display of 165 Hz or less |
| NVIDIA Reflex (restart) | On | Off / On / On + Boost |
| First-person / Hands and weapon / Third-person FOV | the game's own | 70 to 130 degrees, each on its own |
| Water waves | On | waves that run in from the sea; needs the optional shader package |
| Fog brightness, Fog amount | 0.6, 0.12 | the outdoor distance fog; 1 is the game's own |
| Ground fog | Off | drifting fog near the ground, lit where the sun reaches it; about 0.05 ms |
| Grass distance | Game's own | Game's own / Far / Farthest; needs `f4rhi_grass.bin`, made once with `devtools\build_grass.ps1` (`README.md`); Far costs up to about 0.15 ms |
| God rays (restart) | On | |
| God ray strength | 20 | |
| Fill light brightness | 0.5 | the game's invisible fill lights under lamp shadows |
| Lamp fitting shadow length | 40 | |
| Off-screen shadow distance | 10000 | |
| Pip-Boy light | Shadows | Game's own / Shadows / Flashlight; see "Known issues" |
| Frame rate cap | Off | |
| Full-size loading screens | On | |
| Fast Pip-Boy (keeps DLSS scale) | Pip-Boy | |
| Full-size VATS and screen effects | On | |
| Sun glare hidden by buildings | On | |

HDR output and the remaining switches have no row: each is a line in `f4rhi.ini` or an environment variable
of the same name (`F4RHI_HDR=0`). `docs\port\release_defaults.md` lists the defaults, section 4 of
`docs\port\CHANGES.md` every switch.

## Known issues

- **Reflections are shelved.** The Lite setting leaves a speck pattern on dark, chipped-paint metal indoors. They
  are off by default; you can switch them on to look.
- **Dark surfaces under Ray Reconstruction**, dark metal indoors most of all, show single bright pixels for a frame
  and a slow warble. Known, not fixed.
- **Pip-Boy light: Shadows (the default) and Flashlight are new and lightly tested.** With the power-armour headlamp, Shadows works and costs
  about 0.2 ms. The Pip-Boy's own light was only tried through a stand-in: steady shadows and a clean cone, 0.3 to
  0.4 ms, but the first-person hand came out white. If you see that, choose "Game's own" or set
  `F4RHI_PIPBOYLIGHT_FP=0`.
- **A start from the game's launcher had not been tried when this was written.** `Fallout4.exe` started by itself,
  with nothing set, comes up in the full configuration.
- An access violation can be logged when the game is quit while someone is speaking. It is in the original game's
  own shutdown order and is left as it is.
- Two lines of the offline reflection test (`refl_test`) fail.
- The Pip-Boy, VATS, the pause menu, scopes and workbenches were checked by no automatic test.
- The fallbacks for other hardware (no Direct3D 12, no DXR 1.1, not an NVIDIA card, no HDR display, two adapters)
  are in the code and have not been run on such hardware.

Section 5 of `docs\port\CHANGES.md` has the full list.

## Going back

- **To the game as it was:** put your original `Fallout4.exe` back and delete `f4rhi.dll`.
- **To the original renderer, keeping the rebuilt executable:** delete `f4rhi.dll`. The executable is then the game
  on Direct3D 11.
- **To the defaults of 1.0:** delete `f4rhi.ini`.
- `f4rhi.ini`, `f4rhi.log` and `f4rhi_pipelines.bin*` are the module's own files and can be deleted at any time.

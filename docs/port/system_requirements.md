# System requirements

For players who want to know whether a PC can run this build of Fallout 4 (1.10.163 with the Direct3D 12 renderer,
ray-traced lighting, DLSS and HDR).

**Please read first:** the build has only been run on one PC (GeForce RTX 5090, Ryzen 7 9800X3D, 32 GB, 3840 x 2160).
What the software needs is certain. Which cards are fast enough is an estimate from those measurements and published
card comparisons. Nothing below an RTX 5090 has been tried, and no AMD or Intel card.

## At a glance

| | Minimum | Recommended | 4K |
|---|---|---|---|
| Aim | 1920 x 1080, DLSS Quality, about 40 to 60 fps | 2560 x 1440, DLSS Quality, 60 fps and up | 3840 x 2160, DLSS Quality, 60 fps and up |
| Graphics card (NVIDIA) | GeForce RTX 2060 SUPER or RTX 3060 | GeForce RTX 4070 or RTX 5070 | GeForce RTX 5070 Ti or RTX 4080 |
| Video memory | 8 GB, without the high-resolution texture pack | 12 GB | 16 GB |
| Processor | 6 cores, 12 threads: Ryzen 5 3600 or Core i5-10400 | Ryzen 5 7600 or Core i5-13600K | Ryzen 7 7800X3D or similar |
| Memory | 16 GB | 32 GB | 32 GB |
| Windows | Windows 10 version 2004, 64-bit | Windows 11 | Windows 11 |
| Storage | SSD; 30 GB for the game, up to about 95 GB with all add-ons and the high-resolution texture pack | NVMe SSD | NVMe SSD |

All three columns assume ray tracing on. The frame rates and the choice of card and processor are estimates.

## What is needed for certain

| Feature | Needs | Without it |
|---|---|---|
| The game | Your own copy of Fallout 4 for PC, version 1.10.163 | Nothing runs |
| Direct3D 12 renderer | A card and driver with Direct3D 12 | The game runs on its original Direct3D 11 renderer, and says so once |
| Ray-traced shadows, lamps and indirect light | DirectX Raytracing 1.1: GeForce RTX, Radeon RX 6000 or newer, Intel Arc | The game's own lighting |
| DLSS and Ray Reconstruction | GeForce RTX, driver 537.20 or newer | The game's own anti-aliasing at full resolution, and the build's own noise filter |
| Reflex | GeForce card and driver | No effect |
| HDR | An HDR display with HDR switched on in Windows | Normal picture |

## AMD and Intel cards

They have what the renderer and the ray tracing ask for, but the build has never been run on one. There is no FSR or
XeSS, so they draw every pixel at full resolution and need more power for the same frame rate. As a first guess, a
Radeon RX 6700 XT (12 GB) for 1920 x 1080 with ray tracing. A slower card should do better with ray tracing off.

## What was measured

At 3840 x 2160 with DLSS Quality (drawn at 2561 x 1440) and every default on, in downtown Boston at noon:

| | Measured |
|---|---|
| Frame time | 7.1 ms on average, about 140 fps |
| Work for the card in each frame | 6.7 ms |
| Video memory, with the high-resolution texture pack | 11.8 GB, 11.9 GB at most |
| Memory in use | 4.1 GB, with 16 GB reserved |
| Loading an outdoor area | 9 seconds |

At 1920 x 1080 with DLSS Quality (drawn at 1280 x 720), same place and settings:

| | With the high-resolution texture pack | Without it |
|---|---|---|
| Video memory, at most | 8.7 GB | 6.6 GB (Diamond City 6.8 GB, Concord museum 6.9 GB) |
| Work for the card in each frame | 3.1 ms | 3.1 to 3.3 ms |
| Frame rate | about 155 fps, held there by the limit below | the same |

- **8 GB cards: leave out the high-resolution texture pack** (the free "High Resolution Texture Pack" add-on). With it
  the game needs more than the card has, even at 1920 x 1080. These figures were read on a card with far more memory;
  the build has not been run on an 8 GB card, and Windows and other programs need part of the 8 GB too.
  Three places were measured; others may need more.
- **Frame rate limit:** Reflex holds the frame rate just under the display's refresh rate, 157 fps on the test PC's
  165 Hz display. The 1920 x 1080 runs reached that limit, so they do not show how fast the PC could go.
- **Memory:** because the game reserves about 16 GB, leave the Windows page file on, above all with 16 GB.
- **First start:** the first run on a new card or driver prepares its shaders as it meets them and can stutter. Later
  runs do not repeat this.

## If it runs too slowly

In Settings > Display, in this order (a restart of the game is needed for each):

1. **DLSS** from Quality to Balanced or Performance.
2. **Ray Reconstruction** off: frees about 0.7 GB of video memory at 4K. The build's own noise filter takes over.
3. **Indirect light** off: more than half of what the ray tracing costs outdoors. Shaded places look flatter.
4. **Ray-traced sun shadows** off: the game's own shadows return. This saves work on the card but costs the processor more.

## Sources for the estimates

- Card comparison: [Tom's Hardware GPU hierarchy](https://www.tomshardware.com/reviews/gpu-hierarchy,4388.html) and
  [best graphics cards](https://www.tomshardware.com/reviews/best-gpus,4380.html). Older cards and all processors are
  placed by general knowledge, not from a table.
- Cards with Ray Reconstruction: [NVIDIA](https://www.nvidia.com/en-us/geforce/news/dlss4-multi-frame-generation-ai-innovations).
- Fallout 4's original requirements (30 GB, 8 GB of memory):
  [TechSpot](https://www.techspot.com/news/62377-fallout-4-system-requirements.html).

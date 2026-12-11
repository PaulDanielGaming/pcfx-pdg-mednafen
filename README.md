# PC-FX PDG Mednafen

PC-FX PDG Mednafen is a fork of [pce-devel/mednafenPceDev](https://github.com/pce-devel/mednafenPceDev) carrying five improvements to PC-FX emulation and a timing calibration against real hardware, produced while making the English translation patch for *AJW Queen of Queens*.

Two of them are correctness bugs in Mednafen's PC-FX core that had gone unfound for around twenty years. Every fix here was measured against real hardware captures or a first-principles test. The colour defaults are fitted to the same hardware capture (section 2). **Every claim below comes with a recipe to verify it yourself** from a stock tree.

> **Scope and testing.** This fork was made while producing one translation patch, and **it has only been tested on *AJW Queen of Queens*.** That is a real limitation and worth stating plainly.
>
> The fixes themselves are not game-specific, with one exception. The grey block fix and the colour matrix correction are bugs in Mednafen's RAINBOW and KING code — they affect any PC-FX title using FMV or YUV graphics. The seek latency and the drive timing are general CD behaviour, fitted on this game's discs. The picture smoothing and the CRT presets (section 3) are display options. **Only the confetti repair is shaped around this game**, because it is triggered by encoding defects in these particular video streams.
>
> The changes in this build are the closest approximation of the PC-FX that the available test hardware allows. All measurements come from one console, a PC-FX Model B with a new replacement laser, captured over S-Video through a RetroTINK 2X at 60 frames a second. Each change is tied to a capture or a diagnostic-disc measurement and is documented with its cause and source. The testing is not exhaustive. The build improves on stock Mednafen in the areas measured, and other behaviour of the hardware remains untested. Areas with no surviving Hudson documentation, the HuC6271 above all, rest on retail-disc behaviour and captures. Results on other consoles, drives and capture chains may differ.
>
> If you run other PC-FX titles with this build, reports are welcome. For comparison, `pcfx.shader none`, `pcfx.videoip 0`, `pcfx.chroma_gain 1.0` and `pcfx.gamma 1.0` turn off the display options and leave the unsmoothed picture in plain BT.601 colour (stock Mednafen's analog matrix is not selectable). The stock value of each drive and CPU timing setting is listed under [Settings](#settings).

**Patch:** [romhacking.net](https://www.romhacking.net/translations/7504/) · [archive.org](https://archive.org/details/pauldaniel-PCFX-english-translations)
**Footage:** [youtube.com/@paul_daniel_gaming](https://www.youtube.com/@paul_daniel_gaming)

---

## Contents

1. [Grey block fix](#1-grey-block-fix--rainbowcpp) — discarded quantizer opcodes
2. [Colour matrix](#2-colour-matrix--kingcpp) — wrong YUV→RGB coefficients
3. [Display: smoothing and CRT presets](#3-display-smoothing-and-crt-presets-driversshadercpp) — stair steps on diagonal edges
4. [Confetti bar repair](#4-confetti-bar-repair--rainbowcpp) — corrupt strip detection
5. [CD seek latency](#5-cd-seek-latency--scsicdcpp) — head travel delay
6. [Hardware timing calibration](#6-hardware-timing-calibration) — drive and CPU timing against a 60 fps capture
7. [Console-measured drive, KING and K-BUS timing](#7-console-measured-drive-king-and-k-bus-timing-2026-11-27) — diagnostic discs D1 and D2
8. [Console-measured CPU and video timing](#8-console-measured-cpu-and-video-timing-2026-11-29) — diagnostic disc D3
9. [Console-measured port, video and sound timing (2026-11-30)](#9-console-measured-port-video-and-sound-timing-2026-11-30), diagnostic disc D4
10. [Console-measured CPU, video, sound and drive timing (2026-11-30)](#10-console-measured-cpu-video-sound-and-drive-timing-from-diagnostic-disc-d5-2026-11-30), diagnostic disc D5
11. [Power-on hang fix](#11-power-on-hang-fix-huc6270vdccpp), uninitialised VDC phase
12. [Built-in menu](#12-built-in-menu-driversmenucpp), settings and a game list inside Mednafen
13. [Hardware checks](#13-hardware-checks-pcfxhwcheckh), faults the console shows that Mednafen hides
14. [Settings](#settings)
15. [Files changed and building](#files-changed)
16. [What was ruled out](#what-was-ruled-out)

---

## 1. Grey block fix — `rainbow.cpp`

### The symptom

Dark grey rectangles, uniform RGB(43,43,43), at columns 0–1 of strips 9–10 (screen x 0–31, y 144–175) during the Disc B scenario FMV, where real hardware shows black. More broadly: lifted black levels and colour speckle in every dark scene, on both discs.

### The cause

The RAINBOW encoder emits quantizer **rescale** opcodes *after* the last macroblock column of a strip, to set the quantizer up for the *next* strip. Mednafen's strip decoder is:

```c
for(int column = 0; column < 16; column++)
{ ... }
```

It exits the instant `column` reaches 16. Anything still in the bitstream after that is discarded. So the trailing rescale is never read, and the next strip decodes with a stale quantizer.

### The proof

Probing the bits left unread after the loop, frame 99 of the Disc B scenario FMV:

```
strip  6  q0=3 : DC(0) padding only
strip  7  q0=3 : DC(0) padding only
strip  8  q0=2 : RESCALE(q0->3) then padding      <- discarded
strip  9  q0=2 : RESCALE(q0->3) then padding      <- discarded
strip 10  q0=3 : RESCALE(q0->2) RESCALE(q0->3)
strip 11  q0=3 : RESCALE(q0->2) RESCALE(q0->3)
```

Every strip is arranging to hand q0=3 to the next one. Strips already at 3 carry no rescale; strips sitting at 2 carry one that restores 3. Mednafen throws it away, so strips 9 and 10 begin at q0=2 and their leading columns decode one quantizer step too weak. The affected blocks are DC-only, so the quantizer does essentially all the work: dc=−85 at q0=3 clamps to black; the same dc at q0=2 lands at luma 43.

### Independent confirmation from hardware

Output luma is `q × dc / 2 + 128`, so the quantizer a real PC-FX must be using can be solved directly from a hardware capture:

```
q_required = 2 × (hw_luma − 128) / dc
```

| strips | q required by hardware | q Mednafen used | |
|---|---|---|---|
| 4–5 | 1.00 | 1 | agree |
| 6–8 | 3.01 | 3 | agree |
| **9–10** | **3.00** | **2** | **disagree** |
| 11 | 2.98 | 3 | agree |

Hardware independently demands exactly the value the discarded opcodes would have set, and agrees with Mednafen everywhere the opcodes weren't discarded.

### The fix

After the 16-column loop, before chroma interpolation, drain trailing rescales: while bytes remain, peek 9 bits through `dc_y_qlut`; stop at the first code below 0x10 (the zero padding); otherwise consume it and apply the same rescale body `get_dc_coeff` uses.

### Validation

| | before | after |
|---|---|---|
| FMV grey blocks | 95 | **1** |
| BIOS boot logo, cold boot | — | **pixel-identical** |
| Key Tips portrait screen | — | **pixel-identical** |
| hardware error, 45 matched frame pairs | 6.60 | **4.56** |
| artifact region vs hardware | 38.42 | **4.52** |
| rest of frame vs hardware | 5.88 | **4.51** |

The new code executes **zero times** on cold boot, wrestler select, results screen, menus and the Key Tips clip — it is inert on every non-FMV path, which is why those come back pixel-identical.

### Verify it yourself

`docs/RAINBOW_probe_howto.txt` is a self-contained diagnostic you can drop into a **stock** `rainbow.cpp` in about ten minutes. It prints the table above from your own build. No trust required.

---

## 2. Colour matrix — `king.cpp`

### The symptom

Muted red, washed-out saturated blue, muted yellow versus real hardware. Confirmed not a display issue: correct on both CRT and capture.

### The cause

`RebuildUVLUT` uses these coefficients:

```
R = 1.1398 V
G = −0.3946 U − 0.5805 V
B = 2.0320 U
```

Those are exactly the **analog YUV** matrix — the composite-video one, where U and V are pre-scaled by 0.492 and 0.877. But RAINBOW is a motion-JPEG decoder, and JPEG is defined on **full-range BT.601 YCbCr**:

```
R = 1.402 Cr
G = −0.344 Cb − 0.714 Cr
B = 1.772 Cb
```

Red-from-V is 19% low. Blue-from-U is 15% high. This is not a matter of taste; the constants are recognisable on sight to anyone who has implemented either matrix. The conversion also truncated toward zero via an `(int)` cast — the source carried a `FIXME: Use lrint()?` on that exact line.

### The proof — a round trip, no capture needed

Encode a known colour as BT.601 (what a motion-JPEG encoder does), decode it with each matrix, compare to the original:

| colour | target | stock decode | BT.601 decode |
|---|---|---|---|
| saturated red | (255, 0, 0) | (221.5, **19.2**, 0) | (254.9, 0, 0) |
| Aja Kong's singlet red | (190, 40, 45) | (170.4, **51.1**, 39.1) | (190.0, 40.0, 45.0) |
| strong yellow | (235, 215, 40) | (228.6, 222.8, **16.5**) | (235.0, 215.0, 40.1) |
| menu blue | (40, 60, 200) | (45.6, 53.5, **219.0**) | (40.0, 60.0, 199.9) |

**Mean error over ten test colours: stock 9.34, BT.601 0.04.**

BT.601 round-trips exactly. The stock matrix fails in precisely the way the symptoms describe: red loses saturation *and gains green* (muted, pinker); yellow loses red and shifts green; blue overshoots toward white.

### The fix

BT.601 coefficients × an adjustable chroma gain, `lrint` instead of truncation, plus a midtone gamma stage (below 1.0 pulls midtones down while leaving black and white alone — this is what turns bright red into crimson; chroma gain purifies hue but *raises* red, so it cannot do that on its own).

### Validation against a photograph of the real costume

| | R | G | B | G/R | B/R |
|---|---|---|---|---|---|
| WWF photograph of Aja Kong's singlet | 175 | 81 | 64 | 0.460 | 0.368 |
| this build, September 2026 settings (chroma 1.04, gamma 0.84) | 195 | 86 | 53 | 0.442 | 0.272 |
| stock Mednafen | ~170 | ~105 | ~72 | ~0.62 | ~0.42 |

Green-to-red within two points of the fabric. Skin blue-to-red 0.43 (natural) against 0.34 (orange cast) when gamma was pushed too far — the setting was backed off until skin read correctly, then verified against the photo.

### Calibration against the hardware capture (December 2026)

Reference: the 60 fps capture of section 6 (`2026-11-02_22-01-35.mkv`). 36 frames of the Disc A intro, Wrestler Select and the BIOS screen were matched to an emulator run with `pcfx.chroma_gain 1.0` and `pcfx.gamma 1.0` (correlation 0.95 to 0.999), and 18,428 flat 8x8 patches were compared in YCbCr.

The capture chain's own levels were taken out first. Black sits at 30 and white at 214 (luma gain 0.72). Chroma gain measures 0.886 against the standard decoder gain of 224/255 = 0.878. Chroma gain and gamma were then searched together through the build's own pipeline (BT.601 matrix times chroma gain, clamp, gamma table on each channel), with each 16-level luma band weighted equally.

| content | chroma_gain | gamma |
|---|---|---|
| Disc A intro and Wrestler Select (video) | 0.92 to 0.93 | 0.95 to 0.96 |
| BIOS screen (graphics) | 0.99 | not measurable, light colours only |
| all content, bands weighted equally | 0.93 | 0.96 |

Hue agrees within 1.1 degrees. The defaults are chroma_gain 0.93 and gamma 0.96, replacing 0.96 and 0.97, which were set by eye with the NTSC filter in the picture.

Limits: the chroma figure assumes the capture card's saturation control was at its default. If the card's chroma gain followed its luma gain instead, the fit gives 1.09. The title screen's menu graphics sit about 10 luma levels from the capture, which neither setting changes.

**Capture decoding (December 10).** The capture file is tagged BT.709 (`color_space=bt709`), and the comparisons above decoded it as BT.601. Decoded as BT.709, with the same levels (black 30, white 214, chroma 255/224), the build's picture comes closer to the capture everywhere, mean ΔE in L*a*b* with each 16-level luma band weighted equally:

| content | as BT.601 | as BT.709 | fit as BT.709 (chroma_gain, gamma) |
|---|---|---|---|
| Disc A intro and Wrestler Select (video) | 3.81 | 3.39 | 3.28 (0.94, 0.99) |
| title screen | 7.78 | 3.19 | 1.00 (1.12, 1.09) |
| BIOS screen | 5.08 | 4.65 | 4.22 (0.80, 1.00) |

For video, the fit moves by 0.01 in chroma_gain and 0.03 in gamma and gains 0.11, so the defaults stay at 0.93 and 0.96. The title and BIOS screens (KING graphics) pull in opposite directions, and on the BIOS and Queen of Queens menu screens greys stay about a* +3, b* -3 from the capture, which the video does not show (a* +1.1, b* -1.1 on near-grey patches of the intro). Whether that comes from the console or the capture chain is not settled by this capture; test disc T1 (`tools/testdisc_t1`) shows the same colours from the palette and from RAINBOW side by side for that.

### Verify it yourself

Open `king.cpp`, find `RebuildUVLUT`, read the four coefficients, and compare them to any reference for analog YUV versus BT.601 YCbCr. That's a thirty-second check. The round-trip test is a dozen lines in any language.

---

## 3. Display: smoothing and CRT presets (`drivers/shader.cpp`)

### The symptom

240p content on a modern display shows diagonal and curved edges as a staircase. The worst case is long black hair against a light background, such as Manami Toyota's headshot on Wrestler Select. Each of the 240 lines becomes a flat band several screen pixels tall, and the edge moves sideways by a pixel or more from one line to the next.

### The earlier approach, removed

Until December 2026 this build carried blargg's `snes_ntsc` filter. It works along each line only, so it softened each horizontal transition and left the vertical steps of shallow edges in place. At 5x they stayed visible on Toyota's crown and shoulders. It also ran on the CPU: with frame skipping off, a two-core machine drawing OpenGL in software emulated 3,336 frames in 60 s with the filter and 3,586 without it. The filter, its library and its nine `pcfx.ntsc` settings are removed.

### What replaces it

- With no shader, the PC-FX picture is drawn with bilinear smoothing: `pcfx.videoip` defaults to 1 in this build (stock Mednafen has defaulted every system to 0 since 2022). The hair's edge then moves smoothly from line to line.
- The CRT presets below draw the picture as a CRT did, with scanlines, or with scanlines off as beams that merge into one another.

RAVU r2 (bjin's mpv-prescalers), carried from December 6 to 9, 2026, is removed. "Linear interpolation on Y axis only" (`ipynotx`) is removed from the shader list. A cfg naming either falls back to `none`.

### Stair-step test (December 2026)

Manami Toyota's headshot on Wrestler Select at 5x, from a saved state. On each screen row, the outer edge of her hair, left and right, is located halfway between the background and the hair in linear light. The distance of those positions from a smooth curve (cubic, 31-row window) is split by the row's place within its PC-FX line (five screen rows per line); the stair score is the spread of the five means, in screen pixels, which is the part that repeats every line. A staircase scores about 1.8, a smooth edge under 0.5.

| picture | left | right | result |
|---|---|---|---|
| No shader, smoothing off (stock Mednafen) | 1.72 | 1.84 | fails |
| No shader, smoothing on (this build's default) | 0.14 | 0.04 | passes |
| SABR v3.0 | 0.13 | 0.18 | passes |
| Goat, its scanlines on / off | 0.48 / 0.47 | 0.27 / 0.34 | passes |
| CRT Guest Advanced NTSC, scanlines off | 0.25 | 0.18 | passes |
| CRT Guest Advanced, scanlines off | 0.34 | 0.20 | passes |
| CRT Guest Advanced HD, scanlines off | 0.18 | 0.21 | passes |
| CRT Easymode, scanlines off (before this build: 0.95 / 0.93) | 0.20 | 0.16 | passes |
| Auto Interpolation, Linear interpolation on X axis only | 1.66 | 1.87 | fails |
| Sharper Auto Interpolation, Sharper linear interpolation on X axis only | 1.69 | 1.88 | fails |
| Scale2x | 1.72 | 1.84 | fails |
| Sharper bilinear interpolation | 0.97 | 1.04 | fails |
| Sharper linear interpolation on Y axis only | 1.05 | 1.12 | fails |
| Linear interpolation on Y axis only (removed from the list) | 0.40 | 0.30 | passes |
| RAVU r2 (removed) | 0.05 | 0.03 | passes |

The shaders that fail stay in the list. At 5x the two auto interpolation shaders interpolate nothing, as the scale is a whole number, and Scale2x leaves a photograph as it is. With scanlines on, each line is its own beam and the score measures the scanline pattern itself (1.3 to 1.8 for the CRT presets), so the test applies to pictures without scanlines.

### CRT presets (December 2026)

Five CRT shaders from the libretro [slang-shaders](https://github.com/libretro/slang-shaders) collection run in Mednafen's OpenGL driver. Each draws scanlines, a phosphor mask and beam spread from the 240-line picture, the way a CRT filled the space between lines.

| `pcfx.shader` | preset | passes | author, licence |
|---|---|---|---|
| `crt_guest_ntsc` | `crt-guest-advanced-ntsc`, composite artifacting and fringing off (S-Video) | 19 | guest(r), GPL-2.0-or-later |
| `crt_guest` | `crt-guest-advanced` | 12 | guest(r), GPL-2.0-or-later |
| `crt_guest_hd` | `crt-guest-advanced-hd` | 12 | guest(r), GPL-2.0-or-later |
| `crt_easymode` | `crt-easymode` | 1 | EasyMode, GPL |
| `crt_beans` | `crt-beans-rgb` | 12 | Andrew Duffey, MIT |

How they run:

- `tools/gencrtdesc.py` reads the `#pragma parameter` lines of the same shaders and writes `shader_crt_desc.inc`, which holds each parameter's description, range, step and place in the shader's own order for the built-in menu (section 12).
- `tools/gencrt.py` cross-compiles every pass from slang to GLSL 1.30 with [librashader](https://github.com/SnowflakePowered/librashader) 0.12.1 and writes `shader_crt_data.inc`, which holds the shaders, each preset's pass settings, its parameter values and its lookup textures, zlib-compressed (357 KB in the executable). Nothing is loaded from disk at run time.
- `shader_crt.inc` runs a preset the way librashader does: per-pass scale (source, viewport, absolute, original), nearest or linear sampling, wrap mode, 8-bit or half-float targets, mipmapped inputs, feedback textures, frame history, aliases, lookup textures and the standard uniforms (`MVP`, `SourceSize`, `OriginalSize`, `OutputSize`, `FrameCount` and others). The last pass draws straight into the window.
- The presets use their authors' parameters except where the calibration below changes them. `crt_guest_ntsc` also sets `cust_artifacting` and `cust_fringing` to 0, which removes the composite-only artifacts as an S-Video connection does.

### CRT preset calibration against the hardware capture (December 2026)

The presets' own defaults darken the picture: on a flat field, white comes out at 224 to 243 of 255 because the scanline gaps and the mask remove light. The build's defaults for each preset are recalibrated so the picture carries the same light as the hardware-fitted picture of section 2, while the scanline and mask pattern stays the author's.

- **Brightness and gamma.** Each preset renders 57 flat colours (17 greys, primaries and secondaries, skin tones and colours sampled from the hardware-matched patches) at 5.625 x 5 per PC-FX pixel. The linear-light average of each field is compared with the input colour in CIELAB, and the brightness and output-gamma parameters are fitted by Nelder-Mead to the smallest mean difference.
- **Horizontal sharpness.** The console's edges were measured on the BIOS menu in the capture: 39 to 45 hard vertical edges, a 10-90% rise of 0.85 PC-FX pixel and a mean profile with a 2% overshoot. Each preset's horizontal sharpness parameters were fitted to that profile. A fitted value replaces the author's only where it brings the profile at least 10% closer; that held for `crt_guest_ntsc` alone.
- **Against the capture.** Flat 4x4 patches of the BIOS menu (2,462 of them) are compared with the same areas of the capture, in CIELAB after the capture chain's levels (black 30, white 214) are removed. The plain picture scores 6.9; the rest of that difference is the emulator's own, chiefly the VDC graphics sitting about 10 luma levels from the capture (section 2).

| preset | calibrated defaults | flat-field difference, author → calibrated | against the capture, author → calibrated | edge rise (hardware 0.85) |
|---|---|---|---|---|
| `crt_guest_ntsc` | `brightboost` 0.82, `brightboost1` 1.74, `gamma_out` 2.35, `HSHARPNESS` 1.11, `S_SHARP` 1.46 | 5.30 → 1.05 | 13.4 → 7.8 | 1.15 → 1.11 |
| `crt_guest` | `brightboost` 1.07, `brightboost1` 1.88, `gamma_out` 2.72 | 5.50 → 1.03 | 14.0 → 7.2 | 1.26 → 1.20 |
| `crt_guest_hd` | `brightboost` 0.84, `brightboost1` 1.57, `gamma_out` 2.10 | 4.32 → 0.97 | 12.4 → 7.5 | 0.84 → 0.83 |
| `crt_easymode` | `BRIGHT_BOOST` 1.29, `GAMMA_OUTPUT` 2.01 | 6.17 → 0.95 | 9.9 → 7.7 | 0.69 → 0.71 |
| `crt_beans` | `MaxSpotSize` 1.0 | 4.42 → 2.44 | 9.7 → 7.5 | 0.73 → 0.79 |

`crt_beans` has no brightness control; letting the beam fill the line at full brightness (`MaxSpotSize` 1.0, the top of its range) is the nearest it comes. Edge rise and both differences are in PC-FX pixels and CIELAB units; a difference of about 2 is the smallest a viewer notices side by side.

### Calibration with scanlines off (December 2026)

The values above assume scanline gaps taking away light. With the scanlines off, each preset has its own calibrated set, which the Scanlines switch (section 12) applies:

- **Smoothing between lines.** A horizontal edge is rendered and its vertical 10-90% rise measured in PC-FX lines. Each preset's scanline-free mode is set by bisection so the rise matches the console's own edge, 0.85 pixel (measured horizontally above), taking the beam spot as round: Guest `no_scanlines`, Easymode `SHARPNESS_V` (0, its softest, gives 0.79). No line structure is left on a flat field.
- **Brightness and gamma.** Fitted again on the scanline-free picture, as above.
- **Same light as with scanlines on.** Checked against the hardware capture in the emulator itself (December 10), the three Guest sets fitted this way came out 1.0 to 2.2 L* brighter than their scanlines-on sets (white 255 on a flat field against 250). `brightboost` and `brightboost1` were trimmed by 4.5% (NTSC), 8.8% (Guest) and 7.7% (HD) to match, so switching the scanlines off no longer brightens the picture. A set saved with the earlier values is moved to the new ones when the game starts.

| preset | calibrated, scanlines off | flat-field difference: on / off before / off now | against the capture: on / off before / off now | vertical rise, off before / now (lines) |
|---|---|---|---|---|
| `crt_guest_ntsc` | `no_scanlines` 1.27, `brightboost` 0.775, `brightboost1` 1.268, `gamma_out` 2.106 | 1.05 / 4.76 / 1.20 | 7.8 / 15.9 / 7.7 | 0.75 / 0.85 |
| `crt_guest` | `no_scanlines` 1.15, `brightboost` 0.732, `brightboost1` 1.285, `gamma_out` 2.528 | 1.03 / 5.41 / 1.58 | 7.2 / 14.8 / 7.6 | 0.79 / 0.85 |
| `crt_guest_hd` | `no_scanlines` 1.32, `brightboost` 0.785, `brightboost1` 1.203, `gamma_out` 1.894 | 0.97 / 4.27 / 1.64 | 7.5 / 14.2 / 7.5 | 0.74 / 0.84 |
| `crt_easymode` | `SCANLINE_STRENGTH` 0, `SHARPNESS_V` 0, `BRIGHT_BOOST` 1.197, `GAMMA_OUTPUT` 1.935 | 0.95 / 4.60 / 1.17 | 7.7 / 10.0 / 7.3 | 0.43 / 0.79 |

"Before" is the switch as it was: `no_scanlines` 1 or Easymode `SCANLINE_STRENGTH` 0 at the values for scanlines on, which left the picture too bright (mid-grey at 142 to 149 for 128) and, on Easymode, each line repeated with no blending. `crt_beans` draws scanlines with every setting and has one set.

**Mednafen's own scanlines** (with no shader, SABR, Scale2x or an interpolation shader) darken the lower half of each line by the strength set. The flat colours were modelled through that and `pcfx.gamma` fitted for each strength in steps of 5%: 0.994 at 10%, 1.064 at 30% (the switch's default), 1.131 at 50% and 1.237 at 100%, against 0.96 without. At 30% the flat-field difference falls from 6.06 to 4.33; a midtone gamma cannot give back the white, which shows at 221 of 255.

Checked on the final build with the stair-step test above, through the Scanlines switch on every preset, and on the menu's Colour page and All calibrated button (change log section 25).

**Checked in the emulator (December 10).** Every state was grabbed from the running build at the calibration scale (5.625 x 5 per PC-FX pixel) on the same Queen of Queens screen and scored against the hardware capture decoded as BT.709 (section 2), with the mean lightness difference (L*, emulator minus capture) over the 2,462 patches:

| state | against the capture | L* |
|---|---|---|
| no shader, no scanlines | 4.6 | -2.2 |
| `crt_guest_ntsc` on / off | 5.1 / 5.0 | +0.3 / +0.4 |
| `crt_guest` on / off | 4.7 / 4.9 | -0.2 / -0.2 |
| `crt_guest_hd` on / off | 4.8 / 4.7 | -0.4 / -0.5 |
| `crt_easymode` on / off | 5.2 / 5.2 | +0.3 / +0.3 |
| `crt_beans` | 6.3 | -3.7 |
| no shader, Mednafen's scanlines at 30% | 11.3 | -8.1 |

Decoded as BT.601, as first measured, every figure was 1.2 to 2.9 higher. The CRT presets' output in the emulator matches the offline renders the calibration was fitted on (mean difference 0.02 of 255 or less). Every state, with or without scanlines, shares the same colour offset from the capture on this screen (a* +2.5 to +3.3, b* -2.5 to -3.3), so it does not come from the scanline settings (section 2, capture decoding). Mednafen's own scanlines darken half of each line in the 8-bit picture, so white cannot be given back: with `pcfx.gamma` from 0.90 to 1.45 the score (capture as BT.601) stays between 13.3 (at 1.0) and 18.6, and 1.064 scores 13.7. `crt_beans` has no brightness control (above).

### 1080p and 4K (December 2026)

The calibration was made with the picture 1440 pixels wide and 5 screen rows per PC-FX line. Full screen at 1080p gives 4 rows per line with stock Mednafen's `pcfx.stretch aspect_mult2`, or 4.655 with `aspect` (filling the height); at 4K, 8 rows with `aspect_mult2`, 9 with `aspect_int` and 9.31 with `aspect`. Every preset, scanlines on and off, was measured again at each of those scales:

- Flat-field difference: within 0.1 of the calibration scale for every preset (0.86 to 1.19; CRT Beans 2.41 to 2.46). Against the capture: within 0.3.
- Vertical rise with scanlines off: 0.84 to 0.91 lines.
- Line-to-line brightness on a white field: 0 at every whole number of rows per line; at 4.655 rows, 1.1 to 1.5% with scanlines on, and 0.4 to 0.6% at 9.31 rows, which shows as some scanlines thicker than others.

`pcfx.stretch` now defaults to `aspect_int` (stock Mednafen: `aspect_mult2`): 4 rows per line at 1080p as before, 9 at 4K in place of 8, so the picture is 2088 pixels tall at 4K and every scanline is the same thickness at both. No other setting changes between 1080p and 4K. The mask (Guest `masksize`, Easymode `MASK_SIZE`) is drawn in screen pixels, so at 4K the same setting makes stripes half as wide as at 1080p. It now follows the picture's width: 1 up to 2159 pixels wide, 2 from 2160 (4K), and so on, keeping the stripes the same size on screen; a value set by hand is kept. At 4K with size 2 the flat-field difference is unchanged (within 0.03). CRT Beans sets its mask in triads per screen width and needs nothing.

### Resizable window (December 2026)

The window can be resized by dragging an edge or corner, or maximized. Stock Mednafen's window can't be resized. The window keeps the picture's shape (the `xscale`:`yscale` ratio): drag the bottom edge and the width follows. On Windows the shape is kept during the drag itself (`WM_SIZING`): a side edge sets the height, the top or bottom edge sets the width, and a corner sets the height from the width. Elsewhere the window sets its other side when the new size arrives, following the side changed most and staying within the screen. A maximized window keeps the screen's size, with the picture centred and black borders on the sides. The CRT presets redraw at the new size, and the mask size follows the picture's width as above. When the window isn't maximized, the picture's new size is saved to `pcfx.xscale` and `pcfx.yscale`, so the window opens at that size next time. Setting the window size in the menu or on the command line puts the window back to that scale. In a window the picture fills the window, so the scale is rarely a whole number; full screen keeps `aspect_int`. The game list's window can be resized too.

Each preset also takes overrides from `pcfx.shader.<preset>.params`, for example `pcfx.shader.crt_easymode.params BRIGHT_BOOST=1.20,GAMMA_OUTPUT=1.80`. Names are the preset's own parameter names (listed in `shader_crt_data.inc`). A name the preset lacks, or a value that is not a number, is reported and skipped. An empty setting keeps the calibrated defaults.

### Requirements and fallback, CRT presets

OpenGL 3.0 (GLSL 1.30, half-float render targets, `glGenerateMipmap`). On an older implementation, or if a pass fails to compile, Mednafen reports it and reverts to the software video driver, which runs no shaders.

### Measurements, CRT presets

| test | result |
|---|---|
| Each preset in the emulator, with its calibrated defaults, against librashader 0.12.1 (wgpu) rendering the same BIOS-menu frame with the same parameters at 1620x1160 | mean difference of 255: `crt_easymode` 0.001, `crt_guest` 0.008, `crt_guest_hd` 0.012, `crt_guest_ntsc` 0.031, `crt_beans` 0.34; largest single difference 14 |
| Mesa limited to OpenGL 2.1 | reverts to the software driver with the message above |
| `pcfx.shader.crt_easymode.params BRIGHT_BOOST=1.0,GAMMA_OUTPUT=2.2,BOGUS=3,MASK_STRENGTH` | the two valid pairs applied (picture matches librashader with the same values, largest difference 1); the other two reported and skipped |
| OpenGL drawn in software on two CPU cores | `crt_easymode` keeps full speed at 1620x1160; the 12- and 19-pass presets need a graphics processor for full speed |
| Executable size | 0.9 MB larger (357 KB of compressed shader data) |

Played with `crt_easymode` at 1620x1160 on the first build, and with all five presets at 810x580 on both the first build and the build with the calibrated defaults (the multi-pass presets replaying input recorded at full speed), on Queen of Queens Disc A (BIOS, intro, title, Wrestler Select, Asuka's tips with Hokuto's tope con hilo and northern lights bomb), Zenki FX (opening, title, story, character select, gameplay), Far East of Eden (intro, title, player select, fights) and Battle Heat (intro, player select, fights). Linux and Windows builds clean.

### Settings

`pcfx.shader` defaults to `none`, with `pcfx.videoip` 1 (bilinear smoothing). `crt_guest_ntsc`, `crt_guest`, `crt_guest_hd`, `crt_easymode` and `crt_beans` select a CRT preset. The `pcfx.ntsc` lines in a cfg from an earlier build are ignored, and `pcfx.shader ravu` or `ipynotx` counts as `none`.

### Verify it yourself

Open Wrestler Select at 5x with `pcfx.shader none` and `pcfx.videoip 0`, then with `pcfx.videoip 1` or one of the CRT presets with scanlines on and off (Shift+F4), and compare the crown of Manami Toyota's hair. The BIOS menu (the disc icon, the pointing hand and the knight art) shows at once whether a shader reshapes single-pixel lines.

---

## 4. Confetti bar repair — `rainbow.cpp`

### The symptom

Partial-width coloured noise across one 16-pixel strip for one to three frames during FMV, on reproducible triggers: Manami Toyota's dropkick and bridge-to-pin, Akira Hokuto's body slam, northern lights bomb and tope con hilo.

### The cause

A mid-strip decode desync. **Real hardware shows a milder artifact at the same points** — verified by capture — so the encoding in the game is genuinely defective. The implementations differ in how gracefully they degrade, not in whether they hit bad data.

### The fix

Condemn a strip on either of two independent triggers: the decoded picture measures as noise on luma **and** chroma (chroma matters: the dropkick corruption is coloured and scores near zero on luma alone), or the block runs more than 8 bytes short of its declared size. Repair by repeating that strip from the previous frame. Real PC-FX hardware already pauses video during disc access, so a briefly repeated frame reads as normal.

### Validation

22 repairs across 250,000 strips. Not visible in gameplay; findable only in the log. A magenta test build confirmed every repair reaches the screen and every observed glitch had a matching log entry.

### Revised December 2026: luma noise needs chroma noise

The noise trigger fired on genuine picture in other games. In Kishin Douji Zenki FX it condemned 40 strips of sharp but correct detail (luma 60, chroma 6 or less), and the held strip left one band of the picture behind from an earlier frame, in the story opening (the shot before the refrigerator) and twice in the intro. It also fired on the BIOS boot logo on every disc (luma 60 to 65, chroma 0). A desync decodes garbage into luma and chroma alike, so a luma-noisy column now also needs chroma noise of at least 16 (`RB_LUMA_CHROMA_MIN`) to count as corrupt. The short-block trigger and the chroma trigger are unchanged.

Checked in the emulator with every condemned strip logged and outlined:

- Queen of Queens: Hokuto's tope con hilo and northern lights bomb in Asuka's tips, and COM vs COM matches (Toyota against Aja Kong, Hokuto against Toyota). All 37 corrupt strips are still condemned; each either ran short of its block or carried chroma noise of 35 or more in a noisy column. The tope con hilo confetti bar is still repaired on screen.
- Zenki: the BIOS logo, intro and story opening match stock Mednafen apart from the colour settings, and gameplay runs at the same frame cadence as stock. The one strip still condemned ran short of its block and is not on screen at the time.
- Far East of Eden and Battle Heat boot to their openings with no strip condemned.

---

## 5. CD seek latency — `scsicd.cpp`

Mednafen jumps between FMV clips instantly. Real hardware moves a laser head, so there is a visible gap. Added a head-travel-proportional delay in `DoREADBase`, reusing the PC Engine CD seek model `get_pce_cd_seek_ms` from `seektime_pce.h`, by Dave Shadoff, scaled by `pcfx.cd_seek_scale`. Game music continues through the gap exactly as on hardware, confirming the delay is scoped to video-clip data reads. It was first set by eye at 0.5. Since November 2026 it is split into a forward scale (0.35) and a backward scale (0.69), fitted to load gaps in a hardware capture (section 6).

---

## 6. Hardware timing calibration

Frame-counted against a 60 fps capture of a near-new PC-FX running the original discs. Full method and numbers: `docs/PCFX_QoQ_HARDWARE_CALIBRATION_REPORT.txt`.

**The problem.** Stock FMV ran short: the Disc A intro took 122.14 s against 124.22 s on hardware. Boot loads ran 3.6 s short and the Disc A match load 5.4 s short.

**The cause was the drive, not the CPU.** On hardware the drive stops when its buffer is full, restarts only once the game has drained it to a low level, and delivers late after a restart, so the game briefly holds the picture. Mednafen's drive restarts the moment one sector fits, so FMV never waits. Loads were short because Mednafen's drive is ready at once after a reset and never spins down.

**What changed:**

- Drive read-ahead model: 240 KB buffer, 28 KB restart level, 280 ms restart delay.
- Seek split into forward (0.35) and backward (0.69) scales on the PC Engine curve.
- 1.92 s drive reset delay, and a spin-up delay after 10.5 s of idle.
- V810 flag-use stall, ported from Sauce's [PCFXemu](https://github.com/gameblabla/pcfxemu) (cc3ab0b), based on David Shadoff's hardware measurement.
- Timer zero flag fix, ported from PCFXemu (5b28a36).
- KRAM and VDC data-port write costs, added as settings and off by default. The KRAM cost has no measurable effect on this game. A VDC cost of 36 clocks fixes two black holds that run about 0.1 s short, but it nearly doubles the VS-screen name dissolve (hardware 19 fields, stock 18, with the cost 34).

**Result.** Disc A intro 124.06 s against 124.22 s on hardware. Every load is within 0.15 s of hardware. Pictures are identical to the stock drive model, and the Linux and Windows builds give identical frames.

**Tested and left out:** PCFXemu's measured seek curve (`seektime_pcfx.c`), its 1.5 s spin-down threshold, its ef7b891 memory timing model and a fixed per-command latency. The report gives the reason for each.

---

## 7. Console-measured drive, KING and K-BUS timing (2026-11-27)

The figures in this section were read from 60 fps captures (720x480) of a real PC-FX running two purpose-built diagnostic discs. The discs time their own drive and video-memory operations and print the results on screen. Two values also rest on the Queen of Queens console capture of section 6: the seek table's rows for seeks of 2,000 to 21,000 sectors, and the KING port cost. No value here was chosen by eye.

**Seek model.** The seek delay of section 5 scales the PC Engine CD curve. That curve was never measured on a PC-FX and no pair of scales fits the console: the PC-FX drive's seek time rises much less with distance, and a read at the spot the head already sits on costs no seek. `pcfx.cd_seek_model 1`, now the default, keeps the PC Engine curve only as the measure of distance and takes the time from a table of console figures. The diagnostic disc gives the rows for short seeks and for seeks of 46,000 sectors and more. The rows in between (forward about 2,500 and 21,000 sectors, backward about 2,200 and 15,000) are fitted to the nine Queen of Queens load gaps of section 6, re-measured on 2026-11-28 with the drive log: every load within 0.10 s of the console (table below). `pcfx.cd_seek_model 0` is the scaled curve of sections 5 and 6 at its 2026-11-03 values.

**KING port cost.** A loop that takes 131,072 bytes from the drive by CPU handshake runs in 260 and 262 fields on the console and in 204 to 213 with stock timing. The drive's own handshake cannot explain the gap, because DMA reads on the same console run at the drive's full rate. `pcfx.king_io_clocks` charges extra CPU clocks for each access to a KING port other than a KRAM data access. 14 gives 259 to 262 fields, matching that loop, but slows the Queen of Queens disc A boot load to 12.69 s (console 11.48 s): its loader reads a status port and a data port for every byte and falls behind the drive above 8. The default is 8, the largest value that keeps that load at console time. At 8 the diagnostic loop runs faster than on the console. Section 9 sets it to 0 after diagnostic disc D4 timed the KING ports directly.

| Drive test (fields) | Console | Before | Now |
|---|---|---|---|
| Repeat open | 7 to 8 | 11 to 14 | 8 to 9 |
| First open, mid disc | 41 | 32 to 34 | 40 to 41 |
| First open, 46,000 sectors further out | 38 | 26 to 28 | 38 |
| Seek outward, 124,000 sectors | 45, 45, 44 | 34 to 36 | 44 to 45 |
| Seek inward, 124,000 sectors | 49, 57 | 64 | 51 to 52 |
| DMA read, 16 / 40 / 64 / 120 sectors | 16 / 24 / 36 / 56 | 15 to 23 / 24 to 33 / 34 to 42 / 56 to 65 | 15 / 25 / 34 to 35 / 57 |
| CPU read, 64 sectors | 260, 262 | 204 to 213 | 259 to 261 at `king_io_clocks` 14; faster at the default of 8 |

**KRAM access cost.** The time the CPU needs for one KRAM access depends on how many K-BUS cycles of that KRAM bank the microprogram has in use. `pcfx.kram_cost_model 1`, now the default, charges each access by that count. Planes hidden by priority use no cycles: with every plane hidden the console's write time is the free-bank figure.

| KRAM access in a dense loop (ns) | Console | Now |
|---|---|---|
| Write, no cycle in use | 379 | 373 |
| Write, 2 cycles in use | 463 | 467 |
| Write, 4 cycles in use | 583, 588 | 607 |
| Write, 6 cycles in use | 797 | 794 |
| Write, 8 cycles in use | 1259, 1288 | 1262 |
| Read, no cycle in use | 1139 | 1121 |
| Read, 8 cycles in use | 3644 | 3646 |

Gameblabla measured the KRAM write on a console before us ([PCFXemu](https://github.com/gameblabla/pcfxemu), DIAG7 and DIAG12). His 378 ns agrees with our 379 ns for a free bank, and his 567 ns sits beside our 583 to 588 ns with 4 cycles in use. His 1606 ns for every slot busy differs from our 1259 to 1288 ns. `pcfx.kram_cost_model 0` keeps the earlier fixed charges, `pcfx.kram_write_clocks` and `pcfx.kbus_wait_clocks`, which were set from his figures.

**K-BUS arbitration.** Hudson's HuC6272 manual (C6272_2, 3.2.2) gives the order in which KRAM requests are served: background fetches, HuC6271, SCSI, CPU. On the console a SCSI DMA alone into a bank with all 8 cycles in use arrives intact and on time. When a RAINBOW transfer reads that same bank while the DMA writes it, the DMA's data does not arrive: a film read this way fell from 20 frames a second to 1 or 2. With 4 or 6 cycles in use the film ran at 20. `pcfx.kbus_arbitration 1`, now the default, reproduces this: the DMA runs and its words do not reach KRAM. Queen of Queens, which plays its video with 8 rotation fetches in one bank and reads and writes opposite banks, is identical frame for frame with the setting on and off.

**Plane combinations.** The same manual (C6272_3, Reference a, II) lists 25 combinations of KING background planes by colour mode that can be displayed. A 16M or 64K colour plane is displayed alone. On the console a combination outside the table showed no KING plane. `pcfx.king_plane_table 1`, now the default, reproduces that.

**Retail check (2026-11-28).** Queen of Queens loads on the default settings against the console capture of section 6. Spin-up is normalised to the console's idle time where the run's idle time differed. Seconds.

| Load | Console | Now | Error |
|---|---|---|---|
| Disc A boot | 11.484 | 11.584 | +0.100 |
| Disc B boot | 11.634 | 11.533 | -0.101 |
| Disc A title to menu | 1.616 | 1.626 | +0.010 |
| Disc B title to menu, 1st | 0.833 | 0.786 | -0.047 |
| Disc B title to menu, 2nd | 0.883 | 0.786 | -0.097 |
| Disc B Scenario start to intro | 2.533 | 2.448 | -0.085 |
| Disc B intro end to select | 1.367 | 1.320 | -0.047 |
| Disc A match load | 14.083 | 14.167 | +0.084 |
| Disc B match load | 10.717 | 10.815 | +0.098 |
| Disc A entrance clip change | 11.116 | 11.166 | +0.050 |
| Disc B entrance clip change | 11.183 | 11.149 | -0.034 |

The console's Disc B boot takes 0.150 s longer than its Disc A boot although its seeks are shorter, so no seek table brings both boots closer than about 0.10 s. The Disc B Scenario intro plays in 23.936 s and 20.844 s (console 23.950 s and 20.883 s).

**Not covered by a console figure.** The measurements come from one console.

- Single seeks between about 700 and 46,000 sectors forward and 700 and 124,000 backward. Between the diagnostic rows the table uses rows fitted to Queen of Queens load gaps, which hold one to ten seeks each, and interpolates.
- KRAM access with an odd number of cycles in use, and reads with 2, 4 or 6. These are interpolated.
- The split of the KING port cost between port kinds.
- Whether the DMA's words are lost or late in the arbitration case. The console shows the outcome only.
- The first open after power-on, which runs 8 fields fast, and the first read after several idle minutes, which the spin-down model of section 6 delays by about 190 fields where the console showed no delay.
- Scenes that redraw large objects into KRAM every frame load the console more than the emulator.

---

## 8. Console-measured CPU and video timing (2026-11-29)

A third diagnostic disc, D3, ran on the same PC-FX, captured at 60 fps (720x480). It times CPU loads, stores, multiplies, divides and port accesses in loops of known length, and reads the HuC6261 and HuC6270 status under known display settings. Each of the seven settings below defaults to the console's figure. Its stock value restores stock Mednafen behaviour.

- **Work RAM data access** (`pcfx.ram_wait_clocks` 2, `pcfx.ram_row_clocks` 2). LD.W from work RAM takes 5.1 clocks on the console against 3.0 stock, ST.W 3.0 against 1.0. Two LD.Ws 512 KB apart take 13.2 clocks a turn on the console and 13.0 with these values. Instruction fetches are not charged.
- **BIOS ROM data access** (`pcfx.rom_wait_clocks` 1). LD.H from the ROM takes 6.1 clocks against 5.0.
- **HuC6261 reads** (`pcfx.vce_read_clocks` 1). IN.H from the status port takes 8.2 clocks against 7.0. Section 9 returns it to 0.
- **HuC6270 VRAM write pace** (`pcfx.vdc_write_pace` 15). Back-to-back OUT.H to VRAM takes 16.2 clocks a write on the console (18.6 in burst mode) against 9.0 stock. 15 gives 17.0. A write that comes later than that costs nothing extra. `pcfx.vdc_data_write_clocks` is separate and stays 0.
- **MUL and DIV** (`pcfx.muldiv_extra_clocks` 1). MUL takes 14 clocks against 13, DIV 39 against 38. MULU and DIVU were not measured and are unchanged. The Virtual Boy core is unaffected.
- **HuC6261 field flag** (`pcfx.field_flag_blanking` 1). In interlace the fields alternate on screen, but bit 14 of the status register, read just after each vertical blanking interrupt, was 0 in all 60 fields. The setting clears it outside lines 22 to 261. In the display period it reads as before, which D3 did not measure. Section 9 returns it to 0 after D4 read the flag on every raster.
- **HuC6270 sprite limits** (`pcfx.vdc_sm_sprite_limit` 1). 8 sprite patterns a line in sprite mode SM 2 and 4 in SM 3 at the standard 256-dot setting (HSR 0202H, HDR 041FH). Other horizontal settings keep 16. The PC Engine core is unaffected.

| D3 test 03, figure printed by the disc | Console | Before | Now |
|---|---|---|---|
| MUL loop | 200 | 190 | 200 |
| DIV loop | 450 | 440 | 450 |
| LD.W work RAM | 111 | 90 | 110 |
| ST.W work RAM | 90 | 70 | 90 |
| IN.H HuC6261 | 142 | 130 | 140 |
| OUT.H VRAM | 162 | 90 | 170 |
| OUT.H VRAM, burst | 186 | 90 | 170 |
| Two LD.W rows | 192 | 170 | 190 |
| LD.H BIOS ROM | 121 | 110 | 120 |

**Retail check (2026-11-29).** Queen of Queens on the default settings against the console capture of section 6, measured as in section 7. Seconds.

| Load | Console | Before (11-28) | Now | Error |
|---|---|---|---|---|
| Disc A boot | 11.484 | 11.584 | 11.567 | +0.083 |
| Disc B boot | 11.634 | 11.534 | 11.517 | -0.117 |
| Disc A title to menu | 1.616 | 1.626 | 1.656 | +0.040 |
| Disc B title to menu, 1st | 0.833 | 0.786 | 0.802 | -0.031 |
| Disc B title to menu, 2nd | 0.883 | 0.785 | 0.803 | -0.080 |
| Disc B Scenario start to intro | 2.533 | 2.448 | 2.434 | -0.099 |
| Disc B intro end to select | 1.367 | 1.321 | 1.321 | -0.046 |
| Disc A match load | 14.083 | 14.167 | 14.191 | +0.108 |
| Disc B match load | 10.717 | 10.815 | 10.848 | +0.131 |

The Disc A intro runs 124.126 s from NEC logo to title (console 124.216 s, before 124.093 s), and its largest scene-cut drift is 0.295 s (before 0.329 s). The Disc B Scenario intro plays in 23.987 s and 20.810 s (console 23.950 s and 20.883 s). Against the 2026-11-28 build with the same key presses, the Disc B scenario run (intro, VS screen, match load and about three minutes of the match) is 99.3% frame-identical. In the Disc A and Disc B menu-and-match runs the remaining differences are fade steps and the same move videos at shifted times, because the key presses land at different moments of the game. No picture is missing or wrong. With all seven settings at their stock values the build gives the same frames and drive commands as the 2026-11-28 build.

**Not covered by a console figure.**

- LD.B, LD.H, ST.B and ST.H to work RAM, MULU and DIVU.
- VRAM writes spaced at other intervals, VRAM reads, HuC6261 writes and KING register writes other than KRAM data.
- Sprite limits at horizontal settings other than the standard one, and the field flag during the display period.
- The disc's flight tests still run the CPU faster than the console. These settings close about a quarter of that gap. The rest lies in costs D3 does not isolate.

## 9. Console-measured port, video and sound timing (2026-11-30)

A fourth diagnostic disc, D4, ran twice on the same PC-FX, captured over S-Video through a RetroTINK 2X at 60 fps (720x480) with sound. It times each instruction and port access in runs of 16, reads the video chips raster by raster and measures the PSG from the capture's sound. The two runs agree to within 1 clock on every CPU, port and video timing figure. Its CD drive tests failed through a fault in the disc's own SCSI code, so D4 settles nothing about the drive. The full findings, with the cause of the drive failure (corrected after D5, section 10), are in `docs/D4_CONSOLE.txt`.

D4 times each port access back to back. A read holds the CPU until the data arrives, so its back-to-back time is its cost. A write can overlap the instructions after it, so this commit leaves write costs until D5 measures them in context. The changes in this commit:

- **KING port cost** (`pcfx.king_io_clocks` 0, was 8). IN.H from every video chip port takes 7.24 clocks on the console and OUT.H 5.71, KING included. At 8 the KING ports cost 15.00 and 11.94. At 0 they cost 7.00 and 3.94, like the HuC6261 and HuC6270 ports. The earlier 8 stood in for the slow CPU handshake read of diagnostic disc D1 (section 7). D4 shows the port charge is not the cause of that.
- **HuC6261 read cost** (`pcfx.vce_read_clocks` 0, was 1). IN.H from the status port takes 7.24 clocks, against 8.00 at 1 and 7.00 at 0. D3's 8.2 came from one read a loop turn.
- **HuC6270 VRAM read pace** (`pcfx.vdc_read_pace` 20, new). Back-to-back IN.H from VRR takes 23.7 to 24.0 clocks on the console in display, blanking and burst mode, against 7.0 stock. A read of VRR, or a write of MARR, starts the fetch of the next word. A read that comes later than the pace costs nothing extra, as with `pcfx.vdc_write_pace`.
- **KRAM reads by K-BUS cycles in use** (`pcfx.kram_cost_model` 1). The read cost now rises in the console's two steps: 15.94 to 16.41 clocks with 0 to 3 cycles of the bank in use, 25.31 to 25.55 with 4 to 7, 82.50 with 8. The earlier table rose at every cycle, interpolated between two D2 figures. The write table stays as D2 set it (see below).
- **HuC6261 field flag** (`pcfx.field_flag_blanking` 0, was 1) and **odd interlaced field** (`pcfx.interlace_odd_262` 1, new). In interlace the flag holds its field's value on every raster, blanking included, as stock has it. The odd field is 262 rasters (0 to 261) and the even field 263 (0 to 262). Stock runs 263 in both. Because the odd field's display runs to its last raster, its vertical blanking interrupt falls in the even field that follows, which is why D3, reading the flag just after that interrupt, read 0 in every field.
- **SATB DMA length** (`pcfx.satb_dma_clocks` 1093, new). The SATB DMA end flag comes 4305 to 4320 CPU clocks after the start of vertical blanking on the console and 4020 to 4050 stock, about 69 HuC6270 clocks later at the 5 MHz dot clock. 1024 is stock. The result line drops the last digit of the clock figure (28 characters a line), and each figure is a multiple of 15 clocks, which restores it.
- **PSG channel 2 waveform write block** (`pcfx.psg_lfo_write_block` 1, new). Hudson C6230 2.2.2 states that channel 2's waveform cannot be written while R09 is 80H or more. D4 wrote it that way by mistake, and the console's channel 1 pitches (466, 583 and 27.3 Hz at depths 1, 2 and 3 for F 100H) are exactly those of a modulation datum of 0, so the writes did not happen. Stock took them.
- **PSG volume steps** (`pcfx.psg_volume_steps` 1, new). Main volume and balance step about 3 dB on the console's left channel (2.9 to 3.5 dB), as Hudson C6230 gives for R01 and R05. Stock takes 4.5 dB from 9 to 8 and 1.5 dB from 8 to 7, a table measured on the PC Engine's HuC6280. The setting makes both of those steps 3 dB. On the right channel the console's main volume steps below 8 were smaller (2.7 to 1.4 dB), which the capture chain may account for.

| D4 test, clocks unless stated | Console | Before (11-29) | Now |
|---|---|---|---|
| 07 KING status, IN.H | 7.24 | 15.00 | 7.00 |
| 07 KING REG.30, OUT.H | 5.71 | 11.94 | 3.94 |
| 07 HuC6261 status, IN.H | 7.24 | 8.00 | 7.00 |
| 07 HuC6270 VRR, IN.H | 23.99 to 24.00 | 7.00 | 23.62 |
| 11 HuC6270 VRR, display, blanking, burst | 23.7 to 23.9 | 7.0 to 7.3 | 23.2 to 23.4 |
| 17 KRAM IN.H, 0 to 3 cycles in use | 15.94 to 16.41 | 17.81 to 25.78 | 15.94 to 16.17 |
| 17 KRAM IN.H, 4 to 7 cycles in use | 25.31 to 25.55 | 31.88 to 57.89 | 25.08 |
| 17 KRAM IN.H, 8 cycles in use | 82.50 | 71.72 to 71.95 | 82.27 |
| 14 Interlace, odd field's last raster | 261 | 262 | 261 |
| 14 Interlace, odd field's flag at raster 0 | 1 | 0 | 1 |
| 12 SATB DMA end from vertical blanking | 4305 to 4320 | 4020 to 4050 | 4320 |
| 26 LFO at depths 1, 2, 3 (Hz) | 465, 578 to 583, 27.3 | 437 to 438, 396 to 451, 254 to 1311 | 466.0, 582.6, 27.3 |
| 26 Main volume 9 to 8, 8 to 7 (dB, left) | 3.0, 3.2 | 4.6, 1.5 | 3.0, 3.0 |

The register writes stay at 3.94 against the console's 5.71 until D5 (below).

**Retail check (2026-11-30).** Queen of Queens on the default settings against the console capture of section 6, measured as in section 7, with the key presses of the 2026-11-29 runs. Seconds.

| Load | Console | Before (11-29) | Now | Error |
|---|---|---|---|---|
| Disc A boot | 11.484 | 11.567 | 11.567 | +0.083 |
| Disc B boot | 11.634 | 11.517 | 11.500 | -0.134 |
| Disc A title to menu | 1.616 | 1.656 | 1.656 | +0.040 |
| Disc B title to menu, 1st | 0.833 | 0.802 | 0.802 | -0.031 |
| Disc B title to menu, 2nd | 0.883 | 0.803 | 0.802 | -0.081 |
| Disc B Scenario start to intro | 2.533 | 2.434 | 2.440 | -0.093 |
| Disc B intro end to select | 1.367 | 1.321 | 1.320 | -0.047 |
| Disc A match load | 14.083 | 14.191 | 14.191 | +0.108 |
| Disc B match load | 10.717 | 10.848 | 10.848 | +0.131 |

Every load is within 0.134 s of the console (before 0.131 s). The Disc B boot is 0.017 s shorter and no other load moved by more than 0.006 s. The Disc A intro runs 124.126 s from NEC logo to title (console 124.216 s), unchanged, and its largest scene-cut drift is 0.294 s (before 0.295 s). The Disc B scenario run matches 94.5% of the 2026-11-29 run's pictures in order. The unmatched stretches are the mode menu and the wrestler select, where the key presses land at other moments of those screens. The Toyota select screen restored from a saved state is pixel-identical to the 2026-11-29 build. Linux and Windows builds are clean apart from the existing warnings.

**Held for diagnostic disc D5.** D3 and D4 disagree on the memory costs. D3 timed one instruction a loop turn and D4 a run of 16, and the cost of each access depends on the instructions around it. D5 times loads, stores, port reads and port writes in context. Until it runs, the following keep their D3 values or stay stock.

- `pcfx.ram_wait_clocks`, `pcfx.ram_row_clocks`, `pcfx.rom_wait_clocks` and `pcfx.muldiv_extra_clocks`. D4's back-to-back loads and stores sit near stock, while its block copies (test 08) sit near the D3 values.
- The write costs of KRAM data (back to back 7.97 clocks with no cycle in use on the console, 2.81 here) and of HuC6261, HuC6270 and KING registers (5.71 on the console, 3.94 here).
- Floating point (ADDF.S 22.06, MULF.S 26.06, CVT.WS 8.06 and CVT.SW 14.12 clocks on the console, 6 to 9 here), MOVBSU (32.5 against 13.0), JMP [reg] (5.44 against 3.00) and the fetches with the cache off.
- Sprites a line away from the 256-dot setting, interrupt entry, KING status bit 14 after a SCSI bus reset and the drive's handshake rules.

D5's results and the changes made from them are in section 10.

## 10. Console-measured CPU, video, sound and drive timing from diagnostic disc D5 (2026-11-30)

A fifth diagnostic disc, D5, ran twice on the same PC-FX, captured as D4 was (S-Video through a RetroTINK 2X, 60 fps at 720x480 with sound). It follows up what D4 left open. It times loads, stores and port accesses in context, floating point by operand, MOVBSU, jumps and interrupt entry. It counts sprites a line at eleven horizontal settings and shows BG0 rotation, the RAINBOW hold and cellophane. It measures the LFO, ADPCM, the mixer and the CD drive. Its SCSI code follows the PC-FX BIOS's own sequence and sends REQUEST SENSE after every check condition, so every drive test ran on the console. The two runs agree to within 0.2 clock on every instruction figure and give the same sprite counts and drive check lines. The full findings, every figure beside Mednafen's, are in `docs/D5_CONSOLE.txt`.

The changes. Each has a setting whose old value restores the previous behaviour.

- **Floating point by operand** (`pcfx.fpu_operand_timing` 1, new). The console's time depends on the operands. ADDF.S and SUBF.S take 22 clocks, 21 when the exponents differ by more than 24, 28 when the signs make it a subtraction and 11 when the result or an operand is 0. MULF.S takes 26, or 10 with an operand of 0. CVT.WS takes 8, or 5 for 0 and 16 above 2^24. CVT.SW and TRNC.SW take 14 and 13, or 8 for 0 or a value of 2^23 or more. Mednafen charged 6 to 12 whatever the operands, near the bottom of the V810 manual's ranges.
- **MOVBSU** (`pcfx.movbsu_timing` 1, new). 32 clocks while source and destination each fit in one word, 41 for two words and 6.25 more for each word after that, 2 more when a bit offset is not 0. Mednafen charged by the bit (13 clocks for 8 bits, 97 for 256).
- **Interrupt entry** (`pcfx.irq_entry_clocks` 48, new). A timer interrupt with its handler adds 100.3 to 104.1 clocks to a run on the console and 54.4 before. 48 more clocks on entry bring it to 102.2.
- **Sprites a line from the line's timing** (`pcfx.vdc_sm_sprite_limit` 1, now a model). The sprite patterns a line are those that fit in the time the display leaves free on the line, (line - display - overhead) / time a pattern, at most 16. The line is 341.25 dots at the 5 MHz dot clock and 455 at 7 MHz, the display (HDW + 1) x 8 dots. The overhead is 20 dots in SM 0 to SM 2 and 12 in SM 3, and a pattern takes 4 dots in SM 0 and SM 1, 8 in SM 2 and 16 in SM 3. HDE, HSW and HDS make no difference. The rule fits all 44 cases of D5 test 06, D3 test 11 and D4 test 13. The D3 rule it replaces (8 and 4 in SM 2 and SM 3 at one horizontal setting, 16 elsewhere) fitted 24 of the 44.
- **PSG level** (`pcfx.psg_gain_db` 2.3, new). At full volumes the PSG sits 0.9 to 1.3 dB under CD-DA on the console (both runs, both passes) and 3.3 dB under before. 2.3 dB brings it to 1.0.
- **KING status bit 14 on a bus reset** (`pcfx.king_rst_irq` 1, new). A SCSI bus reset sets the SCSI block interrupt, KING status bit 14, until REG.07 is read (Hudson C6272_1). On the console the bit is set when a program starts, after the BIOS's last bus reset (D4 test 16 and D5 test 12: status 4050H, then 0007H after REG.07). Mednafen did not set it.
- **Unit attention after a bus reset** (`pcfx.cd_reset_unit_attention`, new, off by default since 2026-12-04). After a bus reset with RST held about 2.5 ms, the console's drive answered TEST UNIT READY with check condition, and REQUEST SENSE gave sense key 6, ASC 29H (power on or reset). After the BIOS's reset just before a program starts, RST set and cleared by two writes in a row, it answered with good status. With the setting on, the drive keeps a unit attention after a reset with RST held 25 microseconds or more (the SCSI-2 reset hold time), and answers every command but REQUEST SENSE and INQUIRY with check condition until REQUEST SENSE (SCSI-2 7.9). The BIOS and Queen of Queens send REQUEST SENSE after their resets. With it on, Tengai Makyo Karakuri Kakutouden (Far East of Eden) stops at a black screen after the BIOS loading screen, on the original disc and the English patch alike, and the log shows `Exception: ffffffb0 ffb0`. The game resets the bus with RST held 1.34 ms, sends INQUIRY and TEST UNIT READY, never sends REQUEST SENSE after the check condition, and repeats INQUIRY every 8 s without end. With it off the game boots and plays through, as it does on the console. Set it to 1 to run D4's drive tests as the console ran them.
- **Drive read-ahead** (`pcfx.cd_ahead_sectors` 120, new). After a read the console's drive goes on reading into its buffer. A read whose sectors are all in the buffer took 6 to 8 ms after 5 to 30 s idle, where Mednafen charged a seek and up to 3.9 s of spin-up (147 to 4047 ms). Reads 1 to 20 sectors on, 0.1 s after a read, took 1 to 5 ms. All 120 sectors of a read 2 s after a 1-sector read came from the buffer. The drive now reads ahead up to 120 sectors at the disc's rate, and a read whose sectors are all buffered takes no seek and no spin-up. While the drive is still reading ahead, a read a little further on waits for its sectors when that is sooner than a seek. CD-DA play stops the reading ahead and leaves the buffer as it is.
- **Short backward seeks** (seek table). A read 1 to 5 sectors behind the head took 110 to 123 ms on the console (172 once), 7 to 45 ms here. The backward seek table now starts at 110 ms (was 0). Queen of Queens makes no backward seek that short.

| D5 test, clocks unless stated | Console | Before (11-30, D4) | Now |
|---|---|---|---|
| 03 ADDF.S 1+1, 1+1/2^30, 1+(-1), 1.5-1.25 | 22.06, 21.06, 11.06, 28.06 | 9.00 each | 22.00, 21.00, 11.00, 28.00 |
| 03 MULF.S 1x1, 1.5x0 | 26.06-26.07, 10.06-10.07 | 8.00, 8.00 | 26.00, 10.00 |
| 03 CVT.WS 7, 0, 7FFFFFFFH | 8.06, 5.06, 16.06 | 6.00 each | 8.00, 5.00, 16.00 |
| 03 CVT.SW 7.0, 1E9; TRNC.SW -3.5 | 14.06-14.07, 8.06; 13.06 | 9.00, 9.00; 8.00 | 14.00, 8.00; 13.00 |
| 04 MOVBSU 8, 64, 256 bits | 32.46-32.52, 41.43-41.48, 78.81-78.87 | 13.01, 24.96, 96.97 | 31.99, 40.96, 78.98 |
| 04 MOVBSU 32, 256 bits at offsets 3/5 | 43.54-43.71, 86.43-86.54 | 24.96-25.02, 108.98 | 42.95-43.01, 86.95-87.01 |
| 05 Interrupt and handler, added to a run | 100.3-104.1 | 54.4 | 102.2 |
| 06 Sprite counts matching the console (of 44) | 44 | 24 | 44 |
| 18 PSG against CD-DA (dB) | -0.9 to -1.3 | -3.3 | -1.0 |
| 12 KING status at start | 4050H | 0050H | 4050H |
| 12 TEST UNIT READY after a bus reset | check condition, 6/29H/00H | good | check condition, 6/29H/00H |
| 13 Read 1 to 20 sectors on (ms) | 1 to 5 | 7 to 147 | 7 to 14 |
| 13 Read 1 to 5 sectors back (ms) | 110 to 123 (172 once) | 7 to 45 | 117 to 125 |
| 15 Read 10 sectors on after 5 to 30 s idle (ms) | 6 to 8 | 147 to 4047 | 7 |
| 20 Reads after 10 and 25 s idle (ms) | 6 to 8 | 147, 4047 | 7, 7 |

**Retail check (2026-11-30, D5).** Queen of Queens on the default settings against the console capture of section 6, measured as in section 7, with the key presses of the 2026-11-29 runs. Seconds.

| Load | Console | Before (11-30, D4) | Now | Error |
|---|---|---|---|---|
| Disc A boot | 11.484 | 11.567 | 11.567 | +0.083 |
| Disc B boot | 11.634 | 11.500 | 11.500 | -0.134 |
| Disc A title to menu | 1.616 | 1.656 | 1.653 | +0.037 |
| Disc B title to menu, 1st | 0.833 | 0.802 | 0.802 | -0.031 |
| Disc B title to menu, 2nd | 0.883 | 0.802 | 0.802 | -0.081 |
| Disc B Scenario start to intro | 2.533 | 2.440 | 2.448 | -0.085 |
| Disc B intro end to select | 1.367 | 1.320 | 1.320 | -0.047 |
| Disc A match load | 14.083 | 14.191 | 14.199 | +0.116 |
| Disc B match load | 10.717 | 10.848 | 10.714 | -0.003 |

Every load is within 0.134 s of the console, as before. The Disc B match load moved from 0.131 s long to 0.003 s short. One of its reads starts 20 sectors past the end of the read before it, 0.13 s later, and the drive, still reading ahead, reaches it in 2.5 ms where the seek table charged 140. No other load moved by more than 0.008 s, half a frame. Three of them include a spin-up, and their figures shift by that much with the spin-up normalisation and the frame steps of the measurement (the key presses land at other moments of the idle screens). With the unit attention on, as in this run, Queen of Queens meets it after each of its bus resets and sends REQUEST SENSE, which adds about 15 ms before its first read. The read lands inside the drive's reset delay either way, so no load changed. The Disc A intro runs 124.127 s from NEC logo to title (console 124.216 s, before 124.126 s). The Disc B scenario run matches 97.5% of the 2026-11-30 (D4) run's pictures in order, the unmatched stretches again being the mode menu and the wrestler select. The Toyota select screen restored from a saved state is pixel-identical to the D4 build. Linux and Windows builds are clean apart from the existing warnings.

**Measured and not changed.**

- Loads and stores in context (test 02). In straight-line code a load costs 3.3 to 3.4 clocks on the console and a store 1.3 to 1.7. In D3's form, a load once a loop turn, the same load costs 5.2. The D3 settings (`pcfx.ram_wait_clocks` 2, `ram_row_clocks` 2) charge 5.0 and 3.0, which fits the loop form (4.98 to 5.04) and D4's block copies. Stock would fit straight-line code and fall about 2 clocks short in loops. No single charge an access fits both, so the D3 values stay, as does `pcfx.muldiv_extra_clocks` 1 (MUL alone 13.13 on the console, 14.0 in D3's loop form).
- The KRAM data write with 2 NOPs after it (11.43 clocks on the console, 4.00 here, while back to back it costs 7.97). The NOPs after it wait for the write, which this build does not model.
- JR and JMP [reg] (3.94 to 5.94 clocks on the console, 3.00 here, more when the target is not word-aligned). This is the instruction fetch after a jump, which this build does not model, and a change would move every taken jump.
- The drive's handshake for data read by the CPU (455 clocks a byte on the console, 295 here). The BIOS reads data by DMA.
- The drive's delivery of buffered sectors (about 3.25 ms a sector on the console, 6.7 here) and the 140 to 146 ms the console waits before delivering 120 buffered sectors.
- The CD-DA commands. The console holds the status of a D8H play for 0.8 to 1.4 s, of a D8H seek within the audio for 0.1 to 0.5 s and of DAH and D9H for 4 to 7 ms, where Mednafen answers at once. The figures do not fit one rule from the seek tables. Queen of Queens sends no CD-DA command.
- The drive after a bus reset. TEST UNIT READY first comes back good after 1.8 to 1.9 s on the console, and data comes 2.7 to 3.3 s after the reset. Here the drive answers at once and delivers data 2.45 s after the reset (`pcfx.cd_reset_ms` 1920, fitted to the Queen of Queens loads after its own resets).
- MODE SELECT with PF set answered check condition on the console. Queen of Queens sends it with PF clear, which D5 did not test.
- The RAINBOW hold (test 08). D5's frame is synthetic data made for D4. The console decodes it to one band of grey blocks and Mednafen to the whole screen. Retail RAINBOW pictures decode as on the console (sections 1 and 4), and the HuC6271 has no surviving Hudson documentation.
- BG0 rotation outside the picture (test 07). Where the scaled 512 x 256 picture leaves part of the screen, the console shows a flat light grey and Mednafen repeats the picture. Hudson C6272_3 treats a point outside the main plane as outside the plane, and with REG.16 bit 0 set the sub plane repeats there instead (C6272_1). Mednafen repeats the main plane and draws no sub plane in rotation. D5 set neither REG.16 nor the sub plane, so a sub plane in rotation needs a test that sets one.

Tests 10 (LFO), 11 (ADPCM), 19 (RAINBOW hold through DMA), the picture of test 07 and the left half of 09 (cellophane over a HuC6270 tile) match Mednafen as it was.

**D4's drive failure, corrected.** Section 9 and `docs/D4_CONSOLE.txt` put D4's failed drive tests down to two rules found on a test-only copy of Mednafen. One had the drive ignore the acknowledge while REG.03 does not match the bus phase. The other was a unit attention after D4's bus reset. D5 test 12 read the disc with REG.03 left at 00H as D4 did, so the first rule is wrong. The second stands. D4 never sent REQUEST SENSE, so every command after its bus reset ended in check condition. D4 on this build with `pcfx.cd_reset_unit_attention` 1 gives every failed read of the console. It does not give the console's 220 time-outs, and what held each command there for D4's 2 s limit is not settled. `docs/D4_CONSOLE.txt` is corrected.

---

## 11. Power-on hang fix (`huc6270/vdc.cpp`)

Some launches hung at power-on with a black window, the emulation thread at full CPU and Mednafen unable to close, on 7 of 24 test launches of Queen of Queens Disc A. The cause is stock pceDev code. `VDC::Reset()` sets `HPhase` and `HPhaseCounter` but not `HNextEvent`, which `HSync()` sets first, so the first `Run()` after power-on reaches the `HPhaseCounter <= 0` loop with `HNextEvent` holding whatever the heap gave the new VDC object. A value with no case in the switch leaves `HPhaseCounter` at 0 and the loop never ends. Zeroed memory gives `HPHASE_HDS`, which works, so most launches started. Every hung launch stopped at the switch (`vdc.cpp:755`), and with the heap filled with 01H bytes (`MALLOC_PERTURB_=254`) the old build hung on every launch.

`Reset()` now sets `HNextEvent` to `HPHASE_HDS`, the value every working start-up had, and `Scanline_from_VSYNC` to 0, also unset until the first VSYNC. 24 launches without a hang, 12 of them with the heap filled; the input-movie replays of Queen of Queens, Zenki FX, Far East of Eden and Battle Heat play as before. The PC Engine module uses the same VDC code and gets the same fix, untested there.

---

## 12. Built-in menu (`drivers/menu.cpp`)

Settings are changed from inside Mednafen, during a game, with no editing of `mednafen.cfg` and no separate front end. The menu is drawn over the game picture with Dear ImGui 1.93.1 (MIT, in `mednafen/src/drivers/imgui`) and needs the OpenGL video driver. Keyboard and mouse both work throughout.

**In a game.** F4 (`command.toggle_menu`) opens the menu and pauses the game. Escape, F4 or Resume game closes it. With "Game keeps running" ticked, the game runs behind the menu without input, so colour changes show as they are made.

**Scanlines switch.** One switch turns scanlines on or off whichever shader is in use. It sits on the menu's top bar and at the top of the Picture page, and Shift+F4 (`command.toggle_scanlines`) does the same during play without the menu. Off turns off every source: Mednafen's own (`<system>.scanlines`), Goat's (`shader.goat.slen`) and the CRT preset's own (Guest `no_scanlines`, Easymode `SCANLINE_STRENGTH`). On turns on the shader's own, Goat's, or with any other shader Mednafen's at `menu.scanline_level` % (default 30; turning the switch off remembers the strength in use). For a CRT preset the switch moves every parameter of its scanline-free calibration (section 3) between its two calibrated values, and with Mednafen's own scanlines it moves `pcfx.gamma` between its calibrated values for that strength and for none; a value changed by hand stays as it is. CRT Beans always draws scanlines, and the switch says so. Letting go of Shift before F4 does not open the menu.

The pages:

- Picture: the shader, the options of the selected CRT preset beside the build's calibrated values (section 3), scaling and display. The CRT options start with the main controls of that preset: Scanlines and Mask on or off, with mask strength, sharpness, brightness and the like as sliders. Every parameter of the preset follows, under the shader author's own name and range, grouped as the shader groups them. The Calibrated column follows the Scanlines switch, as do the blue marking of a changed value, the count of changed parameters and All calibrated; clicking a calibrated value puts it back. When Mednafen's own scanlines are on as well, the page says so and offers to turn them off. Picking a shader sets up its calibrated values with it: the CRT preset's own parameters with no overrides, no Mednafen scanlines, special scaler or temporal blur on top, and the colour defaults the presets were fitted on (section 2).
- Colour (PC-FX): `pcfx.chroma_gain` and `pcfx.gamma`, which now take effect while a game runs, with their calibrated values for the scanlines in use and a Calibrated colour button that puts both back.
- Accuracy (PC-FX): the hardware-measured settings of sections 6 to 10, in five groups (CD drive, V810 CPU, memory and K-BUS, video chips, sound). One switch turns the CD seek latency and drive timing on with every CD drive setting at its calibrated value, or off with stock Mednafen's behaviour (no seek delay, 64 KB buffer, no read-ahead, no reset or spin-up delays). Each other group has a button that restores its calibrated values.
- Controllers: the joysticks and gamepads Mednafen found, numbered as the button mappings show them ("Pad 1"), with the ID each mapping names.
- Log: Mednafen's messages since it started, as written to the console, with Copy all and Clear.
- Menu preferences: menu size (`menu.scale`), colours (`menu.theme`: dark, light or classic), explanations when the pointer rests on something (`menu.tooltips`), text size in the game lists (`menu.list_font_scale`) and gamepad control of the menu and game list (`menu.gamepad`, read at start-up: D-pad moves, A chooses or starts a game, B goes back). Under Game list pad controls, seven more pad controls are set by pressing a pad button or stick direction. They are up, down, page up, page down, previous folder, next folder and start; the first four repeat while held (`menu.nav.up`, `menu.nav.down`, `menu.nav.page_up`, `menu.nav.page_down`, `menu.nav.folder_previous`, `menu.nav.folder_next`, `menu.nav.start`; empty by default). On the Games side they move the game list's selection wherever the focus is. On the Game folders tab the folder controls go round the saved folders; on the Browse tab, previous goes to the folder above. After a game fails to start, the keyboard and pad go back to that game's row.
- All settings: every setting of every system, by section, with a search box. Choose systems, at the top of the list, has a tick box for each system; with any ticked, the list shows only those (`menu.systems`, short names separated by spaces, as `pce pcfx`; empty lists every system). An unticked system is only left out of the list: its games still load, and the system of the game running is always listed. Mednafen's two PC Engine systems are listed as PC Engine (pce) and PC Engine (pce_fast).

**Button mappings and hotkeys** show in words ("Keypad 3", "Pad 1 button 2", "Shift+F7", "K or J"). Clicking one and pressing a key or pad control sets it; + adds another that also works; x clears it; Escape cancels. A hotkey keeps Ctrl, Alt or Shift held with its key. Changes take effect at once, during play too; a key still held when it is set does nothing until pressed again.

**Folders, files and colours.** A path setting has a Browse button: the filesys.path_* settings take a folder, the others (BIOS files and the like) a file, kept as a bare file name when it is in the firmware folder. A colour setting (fps.textcolor, vb.default_color, *.gun_chairs and the like) has a colour picker.

The menu follows the display's scaling (on Windows, the Scale setting under Settings > Display), within the size of the window. `menu.scale` sets a size of its own (1 is 100%, 0 follows the display).

Each change is applied by the emulation thread, video or sound is re-initialised when the setting needs it, and `mednafen.cfg` is saved at once. A setting read only when a game starts is marked "next game". A setting that an override file (`pcfx.cfg`, or the game's file in `pgconfig`) sets for the running game is marked "override". A change to it in the menu is used at once and saved to `mednafen.cfg`, and the override file applies again the next time that game starts.

**Game list.** Started without a game, Mednafen opens a game list with the recent games (up to 20) and two tabs: Browse, a folder browser that shows folders and the file types the build loads, and Game folders. The settings pages are on a second tab at the top. A double-click, Enter or a gamepad's A starts a game. After a game started from the list, the exit key and Close game in the menu go back to the list. Started with a game on the command line, Mednafen behaves as before.

Game folders lists the games of one chosen folder at a time, with a search box, the number of games in the list, the game selected and a Start game button. Manage folders sets each folder's options, as Mednaffe's Manage Folders: Recursive (the folders inside it too), Hide extensions, Filters (file names to list, separated by spaces, as `*.cue *.zip`; empty lists every file a system takes) and two snapshot folders. With Show screenshots ticked, the selected game's `<game file name>.png` or `.jpg` from snapshot folders A and B shows beside the list.

Additional options, below the lists, are settings for each game started while the box is ticked, written as on Mednafen's command line (`-pcfx.slend 239 -video.fs 1`). They act like a per-game override file: used only for those games, applied after the override files, never saved.

The last folder, the recent games, the game folders, the tab shown, the screenshots switch and the additional options are kept in `pdg_launcher.txt` in the Mednafen folder.

Mednaffe functions left out: saving Mednaffe's window size and position (Mednafen keeps its own), what Mednaffe did with its window when a game started, its Open file dialogue (the browser and recent games do that) and its BIOS check (BIOS files are chosen with Browse on each system's page).

Tested on Linux (Xvfb, Mesa llvmpipe): every page; the Scanlines switch and Shift+F4 with no shader, Easymode, Guest, Guest NTSC, Goat and Beans (settings written and the picture checked); the CRT main controls of Easymode, Guest, Guest HD and Beans (scanlines and mask off and on again, sliders, step buttons, putting back a calibrated value, turning off Mednafen's scanlines from the warning); each shader selected from the menu during a game; the calibrated set applied on picking a shader over hand-set scanlines, colour and CRT parameters; the CD timing switch off, on and after a hand change; CRT parameter, colour and fullscreen changes; the override marker; the game list with the recent list, the folder browser, the exit key and Close game; a game on the command line. The input-movie replays of Queen of Queens Disc A, Zenki FX, Far East of Eden and Battle Heat play as before. The Windows build compiles with every system; it has not been run on Windows. The Windows package holds `mednafen.exe`, `SDL2.dll` (its only other DLL) and the licences.

## 13. Hardware checks (`pcfx/hwcheck.h`)

Mednafen plays some discs cleanly that fail on a real PC-FX. Each check below is a condition that a patch or homebrew disc met on the console, where the console showed a fault and Mednafen did not. The checks are for testing your own discs before they are burned.

**Settings** (menu: Diagnostics page; changes apply at once):

```
pcfx.hwcheck             off      off; report: log and tag each occurrence, emulation unchanged;
                                  strict: report, and do what the console did where confirmed
pcfx.hwcheck_osd         1        red tags on a black box in the picture, so they show in
                                  screenshots, recordings and a capture of the screen
pcfx.hwcheck_osd_corner  bottom_right   top_left, top_right, bottom_left or bottom_right
pcfx.hwcheck_log         1        pcfx_hwcheck.log in the Mednafen folder: one line an occurrence
                                  (at most 20 a second for each check) with the frame number and
                                  details, then a count for each check; started afresh at each load
```

On closing a game, Mednafen prints the count of each check that fired and the log's path.

**Checks**

| Tag | What happened | On the console | How to fix it | Strict |
|---|---|---|---|---|
| STRIP MISALIGNED | A RAINBOW movie strip header on an odd KRAM byte | Far East of Eden patch r5: re-encoded strips of odd size put the following headers on odd bytes; the console showed those strips black, Mednafen showed them. | Pad every strip to an even size (r6 cleared it on the console). | Strip not shown |
| NO END GAP | No zero byte after the last strip of a movie frame | GhostWing FX r33 to r35: frames that filled their 10,240-byte slot; the console showed the bottom strip black, Mednafen showed it. GhostWing FX R40 Mission 2: the same flash, from frames of the untaken takes that the r36 fix had not reached. | Leave 16 or more zero bytes after every frame's last strip (r36 cleared it on the console). | Strip not shown |
| STRIP CORRUPT | A strip whose data loses its place (picture decodes as noise) or runs short | Queen of Queens: the console showed a thin seam and a skip at these strips; stock Mednafen showed a confetti band. The repair of section 4 is unchanged. | Re-encode the frame; check that its data reaches KRAM whole. | Report only |
| STRIP MISSING | No strip header within 512 bytes of the previous strip of a frame | Queen of Queens, beside the strips above. Mednafen blanks the rest of the frame. | Re-encode the frame; check that its data reaches KRAM whole. | Report only |
| FRAME NOT LOADED | RAINBOW decodes a strip that the CD's SCSI DMA has not finished writing: the DMA read that wrote the frame's first word is still under way, and its next word lies between the start of the frame and the end of the strip. A DMA that only refills memory behind a frame already being decoded, as Hudson's Zenki FX does, is not counted | GhostWing FX R40 (Mission 2 diagnostic disc A): the first frame of Mission 2's film, decoded a sector ahead of the disc. Not yet seen on the console; the strip would show part new and part old data. | Read further ahead of the movie; show a frame only once its read has finished. | Report only |
| ROTATION UNDER 8 SLOTS | A rotated KING BG0 shown without all eight fetch slots of its KRAM bank | GhostWing FX giant test disc 3: the console drew the rotated plane in passes A and D (eight slots) and nothing of it in passes B, C and E (four, four and two). Mednafen drew it in all five. | Give the rotated BG0 all eight fetch slots of its bank. | Layer not drawn |
| LARGE STRIP | Information: a strip over 2,844 bytes, the largest on Far East of Eden (log only) | Battle Heat (up to 3,256 bytes) and Zenki FX (up to 3,062) play cleanly. | None needed. | Log only |
| MOVIE NOT READY | Information: no strip header at the start of a movie frame (log only) | Hudson's discs start movie transfers before the data is in KRAM. | None needed if it happens only as a movie starts. | Log only |
| STRIP SPACING | No zero byte between two strips of a movie frame, reported once a frame. A strip that ends at the end of a KRAM half is not checked (Queen of Queens refills the start of the half first) | Test disc T1: its frames left none, and no movie frame of T1 showed on the console (the previous picture stayed); Mednafen showed them all. On Hudson's Queen of Queens, Far East of Eden, Battle Heat and Zenki FX discs, all but 8 of about 700,000 gaps between film strips are exactly 8 zero bytes (disc scan); Far East of Eden also has frames in memory with 1 zero byte after a 32-byte first strip, and plays cleanly. T1's frames also used flat quantization tables, so the spacing is not isolated as the cause. | Leave 8 zero bytes after every strip, as Hudson's discs do. | Report only |
| EARLY VRAM READ | Information: a HuC6270 VRR read more than 14 clocks before the word set by MARR is ready (log only) | Test disc T1: MARR write, VRR select and VRR read with no NOP between returned the word asked for in every run on the console, in vertical blanking and on line 118; those reads come 1 to 14 clocks early here. Zenki FX patch r7 (character select names stayed Japanese) therefore had another cause, not found. | Select VRR after writing MARR, then read. | Log only |
| LONG DISC WAIT | Information: a disc read that waits 2 s or more under the drive timing of sections 7 and 10 (log only) | A timeline of long waits to set against a console capture. Hudson's discs wait this long after an idle. | None needed unless the game stalls or loses sync there. | Log only |

**The log.** Each line gives the frame, the tag, what happened and, in brackets, the technical details. The first time a check fires, the two lines under it give what the console does and how to fix it. Example:

```
frame    30971  NO END GAP: the movie frame's last strip (strip 10) has no zero byte after it [ends at video memory byte 0x11800, next byte ff]
                Console: the console shows the frame's bottom strip black (GhostWing FX r33 to r35, R40 Mission 2).
                Fix: re-encode so that every movie frame leaves 16 or more zero bytes after its last strip.
```

What the console shows in place of a lost strip is taken from the captures (black). Strict mode leaves the strip out of the RAINBOW layer, so the layers and backdrop behind it show, black in these games.

**Validation** (Linux, 8 December 2026):
- Queen of Queens Disc A, Far East of Eden, Battle Heat and Zenki FX (Hudson's discs, input-movie replays of 400 s, report mode): no tag except STRIP CORRUPT and STRIP MISSING at Queen of Queens' known defect. Before the thresholds were set, the replays showed 1, 8, 9 or 10 zero bytes after the last strip on Hudson's discs (hence no zero byte as the fault), strips up to 3,256 bytes on Battle Heat and 3,062 on Zenki, and Zenki's reads 4 and 8 clocks early (hence log only). The final build's replays: Queen of Queens 4 STRIP CORRUPT and 2 STRIP MISSING, nothing tagged on the other three; the games played as before. FRAME NOT LOADED (added later the same day) fired on none of the four.
- GhostWing FX giant test disc 3: report mode flagged ROTATION UNDER 8 SLOTS in passes B, C and E only. Strict mode drew no giant in B, C and E, with the test card still shown, and drew it in A and D, as the console capture shows.
- Far East of Eden patch r5: STRIP MISALIGNED through the opening name banners; strict mode showed black bars across those frames, as on the console. Patch r7: nothing but NO DATA.
- A copy of giant test disc 3 with a non-zero byte after the last strip of every tenth movie frame (2,866 frames, since no r35 disc is kept): NO END GAP fired; strict mode blanked the film's bottom strip in those frames, the console's r33 to r35 symptom.
- STRIP SPACING and the EARLY VRAM READ limit (11 December 2026): T1 fires STRIP SPACING on every movie page and no EARLY VRAM READ. The four Hudson replays: STRIP SPACING only on Queen of Queens' four STRIP CORRUPT frames, and no EARLY VRAM READ on Zenki FX; the other counts as before.

**GhostWing FX Mission 2** (Linux, 8 December 2026). The console showed the film's bottom strip flashing black in R40's Mission 2, and Mednafen showed nothing wrong. Report mode found it. On Mission 2 diagnostic disc A (R40's film as built), NO END GAP fired in Mission 2. The flagged frames in memory matched the disc byte for byte, at file frames 7,254 and 7,266. The cause is the r36 fix (tools/refit.py), which re-encodes frames that fill their slot but goes by the film header's frame count. Mission 2's header counts the 7,200 frames played, while the disc holds 14,400, a high and a low take for each round. So 162 frames of R40's Mission 2 (127 of R41c's) still end with no zero byte. FRAME NOT LOADED fired once at the film's start in five of eight runs; whether the read is late depends on its timing.

Not measured on the console: the smallest gap that works after a frame's last strip (somewhere from 1 to 16 bytes) and after the other strips (somewhere from 1 to 8 bytes). Hudson's discs show 1 zero byte working in both places, so both checks flag only none.

**Test disc T1** (`tools/testdisc_t1`, December 2026) measures both on the console, and more, with every result on screen for a 60 fps capture. It runs three cycles of about 2.5 minutes, then shows "TURN OFF THE CONSOLE" (`README_T1.txt` there):

- **VRAM READ:** VRR read 0 to 48 NOPs after MARR is set, in vertical blanking with the VDC background off and on raster line 118 (active display) with it on, five runs each. It shows the word read and whether it is the word asked for.
- **COLOUR BARS:** 16 colours drawn from the palette (KING BG1) and from a RAINBOW frame with the same Y, U and V, one above the other (section 2).
- **END GAP:** two RAINBOW frames in turn, each followed by 0 to 16 zero bytes and then the next frame, as in a packed film, with the backdrop magenta.
- **STRIP FAULTS:** strip 8 one byte longer (so the strips after it start on odd bytes), its data garbled, cut short, without its header, or 1,000 to 6,000 bytes long.
- **STRIP LIMIT:** 15 strips from lines 0 to 6 and 14 strips from lines 8 to 20.
- **BACKDROP:** the colour shown where no layer is drawn.
- **COLOUR GRID:** a 16-step grey ramp and every palette U and V at Y 80, from the palette and from RAINBOW.
- **VRAM WRITES:** 64 words written with 0 to 8 NOPs between writes, then read back.
- **PALETTE:** a palette entry changed in vertical blanking and at raster lines 100 and 160.

What Mednafen shows on every page, in report and strict mode, is in `T1_in_Mednafen.txt` there. The RAINBOW frames come from `tools/rbenc.py`, a strip encoder for flat 16x16 blocks built on the Huffman tables of `rainbow_*.inc`.

**Console results** (capture 2026-12-11, 60 fps, three cycles; `T1_on_console.txt` there):

| Page | Console |
|---|---|
| VRAM READ | The word asked for in every run, at every NOP count from 0, in blanking and on line 118, in all three cycles. |
| VRAM WRITES | No word wrong at any spacing, in blanking or on line 118. |
| PALETTE | The changes take effect on the same lines as in Mednafen, within half a line. |
| BACKDROP | Palette entry 0 (magenta), as in Mednafen. |
| COLOUR BARS, COLOUR GRID (palette) | Captured; see below. |
| COLOUR BARS (movie), END GAP, STRIP FAULTS, STRIP LIMIT, COLOUR GRID (movie) | No T1 movie frame showed, with one exception: the colour bars page kept the BIOS logo in the RAINBOW half, and the other pages showed the magenta backdrop. The exception is the strip fault with strip 8's header removed, which showed two strips of its checker pattern (capture rows 107 to 137 and 325 to 357) and nothing else. T1's strips have no zero byte between them, where Hudson's films have 8 (STRIP SPACING above). These pages give no measurement. |

Palette colour, 240 patches of the colour grid (Y 128, every U, V 0 to 7 and 9 to 15), capture decoded as BT.709 at section 2's levels: mean ΔE 4.05 against Mednafen at the default calibration; 5.86 for V 0 to 7 (Mednafen darker by L* 3.2, a* +3.7, b* −3.0) and 1.98 for V 9 to 15. The palette's grey bars are neutral in the capture (Cb and Cr 127.4 to 128.0). Expanding the palette's 4-bit U and V as n × 16, as Mednafen does, fits the console; n × 16 + 8 and n × 17 give ΔE 12.2 and 11.8. The remaining difference is not traced to the console or the capture device.

---

## Settings

All in `mednafen.cfg`, no rebuild needed, and all available in the built-in menu (section 12):

```
pcfx.chroma_gain       0.5–2.0    colour purity, 1.0 = plain BT.601, default 0.93 (fitted to hardware, section 2)
pcfx.gamma             0.5–2.0    midtone depth, 1.0 = off, default 0.96 (fitted to hardware, section 2)
pcfx.shader            none       default; or a CRT preset: crt_guest_ntsc, crt_guest,
                                  crt_guest_hd, crt_easymode, crt_beans (section 3)
pcfx.videoip           1          bilinear smoothing with no shader, default 1 in this build (section 3)
pcfx.stretch           aspect_int full-screen scaling by whole numbers, default aspect_int in this build (section 3)
pcfx.xscale, yscale    4          window size; also saved when the window is resized (section 3)
pcfx.shader.crt_*.params          parameter overrides for that CRT preset, "name=value" pairs;
                                  empty (default) keeps the calibrated values (section 3)
pcfx.hwcheck           off        hardware checks: off, report or strict (section 13)
```

Drive, CPU, video and sound timing (sections 6 to 10). Defaults are the calibrated values:

```
pcfx.cd_seek_model          1      1 console-measured seek times (section 7), 0 scaled PC Engine curve
pcfx.cd_seek_scale          0.35   model 0: forward seek scale, 0 disables the seek delay
pcfx.cd_seek_floor_scale    -1     model 0: scale of the curve's same-spot value, negative uses cd_seek_scale
pcfx.cd_seek_scale_back     0.69   model 0: backward seek scale
pcfx.cd_buffer_kb           240    drive buffer, stock 64
pcfx.cd_resume_level_kb     28     restart level, stock 0
pcfx.cd_resume_ms           280    restart delay, stock 0
pcfx.cd_reset_ms            1920   delay after a drive reset, stock 0
pcfx.cd_spindown_s          10.5   idle time before the drive spins down
pcfx.cd_spinup_ms_per_s     300    spin-up delay per second of idle beyond that, stock 0
pcfx.cd_spinup_max_ms       3900   spin-up limit
pcfx.cd_sector_scale        1.0    sector delivery scale
pcfx.v810_flag_stall        1      V810 flag-use stall, stock 0
pcfx.kram_write_clocks      8      extra clocks per KRAM data-port write, stock 0
pcfx.king_io_clocks         0      extra clocks per KING port access other than a KRAM data access (section 9)
pcfx.kram_cost_model        1      1 KRAM access charged by K-BUS cycles in use (section 7), 0 fixed charges
pcfx.kbus_arbitration       1      1 a DMA and a RAINBOW transfer on one full bank lose the DMA's data (section 7)
pcfx.kbus_wait_clocks       34     kram_cost_model 0: clocks for a CPU KRAM access that waits
pcfx.king_plane_table       1      1 shows KING planes only in combinations the manual lists
pcfx.vdc_data_write_clocks  0      extra clocks per VDC data-port write
pcfx.ram_wait_clocks        2      extra clocks per work RAM data access (section 8), stock 0
pcfx.ram_row_clocks         2      clocks for a work RAM data access on a new DRAM row, stock 3
pcfx.rom_wait_clocks        1      extra clocks per BIOS ROM data access, stock 0
pcfx.vce_read_clocks        0      extra clocks per HuC6261 port read (section 9)
pcfx.vdc_write_pace         15     clocks from a HuC6270 VRAM write until it takes the next, stock 0
pcfx.vdc_read_pace          20     clocks from a HuC6270 VRAM read until the next word is ready (section 9), stock 0
pcfx.muldiv_extra_clocks    1      extra clocks per MUL and DIV, stock 0
pcfx.field_flag_blanking    0      1 clears the HuC6261 field flag in vertical blanking, which the console does not do (section 9)
pcfx.interlace_odd_262      1      odd interlaced field 262 lines, even 263 (section 9), stock 0
pcfx.vdc_sm_sprite_limit    1      HuC6270 sprites a line from the line's timing (section 10), stock 0 (16)
pcfx.satb_dma_clocks        1093   HuC6270 clocks a SATB DMA takes (section 9), stock 1024
pcfx.psg_lfo_write_block    1      PSG channel 2 waveform writes ignored while R09 is 80H or more, stock 0
pcfx.psg_volume_steps       1      PSG main volume and balance in even 3 dB steps, stock 0
pcfx.fpu_operand_timing     1      V810 floating-point times by operand (section 10), stock 0
pcfx.movbsu_timing          1      V810 MOVBSU time by length and bit offsets (section 10), stock 0
pcfx.irq_entry_clocks       48     extra V810 clocks on interrupt entry (section 10), stock 0
pcfx.psg_gain_db            2.3    PSG level against CD-DA and ADPCM in dB (section 10), stock 0
pcfx.king_rst_irq           1      a SCSI bus reset sets KING status bit 14 (section 10), stock 0
pcfx.cd_reset_unit_attention 0     unit attention after a bus reset held 25 us or more (section 10), stock 0
pcfx.cd_ahead_sectors       120    drive read-ahead in sectors (section 10), 0 none
```

An older cfg may still hold `pcfx.cd_seek_scale 0.5` or `0.6`, `pcfx.vdc_data_write_clocks 36` or `pcfx.king_io_clocks 14` (written by the 2026-11-28 build). A cfg written by the 2026-11-29 build holds `pcfx.king_io_clocks 8`, `pcfx.vce_read_clocks 1` and `pcfx.field_flag_blanking 1`. Set them to the values above, or delete the lines so the defaults apply. A cfg written by the 2026-11-30 (D4) build needs no change, as the settings of section 10 are new and take their defaults.

Test logs, set in the environment rather than the cfg: `PCFX_DRIVE_LOG=1` prints one line per drive command, reset and read (seek, reset delay, spin-up and idle time charged); `PCFX_LUMA_LOG=1` prints the mean brightness of each frame; `PCFX_PLANE_LOG=1` prints the KING microprogram, RAINBOW and bank state on each change. All three print to standard error.

A cfg written by a build before December 2026 holds `pcfx.chroma_gain 0.96`, `pcfx.gamma 0.97` and the `pcfx.ntsc` lines. Set the colour lines to the values above, or delete them so the defaults apply. The `pcfx.ntsc` lines are ignored.

**Two warnings.** Mednafen writes every setting back to the cfg on exit, including command-line flags — there is no temporary override. And an unset setting is stored as `name ` with a trailing space that *is* the value separator; stripping trailing whitespace globally makes thousands of lines unparseable.

---

## Files changed

```
mednafen/configure.ac, configure      Windows: built as a windowed program, no console window
mednafen/src/pcfx/king.cpp            colour matrix, gamma, KRAM write cost
mednafen/src/pcfx/king.h              KRAM write cost
mednafen/src/pcfx/pcfx.cpp            setting registrations
mednafen/src/pcfx/rainbow.cpp         confetti repair, grey block fix
mednafen/src/pcfx/timer.cpp           timer zero flag
mednafen/src/pcfx/io-handler.inc      KRAM and VDC write costs
mednafen/src/pcfx/mem-handler.inc     KRAM write cost
mednafen/src/cdrom/scsicd.cpp         seek latency, drive read-ahead, reset and spin-down
mednafen/src/hw_cpu/v810/v810_cpu.cpp, v810_cpu.h, v810_oploop.inc
                                      V810 flag-use stall, MUL and DIV clocks (PC-FX only)
mednafen/src/hw_video/huc6270/vdc.cpp, vdc.h
                                      sprite limits from the line's timing (PC-FX only),
                                      power-on hang fix (section 11)
mednafen/src/drivers/shader.cpp, shader.h
                                      CRT preset entry points (section 3)
mednafen/src/drivers/shader_crt.inc, shader_crt_data.inc
                                      CRT preset runner and the cross-compiled presets (section 3)
mednafen/src/drivers/opengl.cpp, opengl.h
                                      framebuffer objects, OpenGL 3.0 entry points, CRT pass hook
                                      after the frame upload
mednafen/src/drivers/video.cpp        CRT preset shader choices and names, PC-FX smoothing default, CRT parameter settings,
                                      resizable window,
                                      menu drawing and the game list's window (section 12)
mednafen/src/drivers/menu.cpp, menu.h built-in menu and game list (section 12)
mednafen/src/drivers/imgui_gl.cpp, imgui_gl.h
                                      Dear ImGui's OpenGL 2 renderer on run-time GL functions;
                                      snapshot textures
mednafen/src/drivers/imgui/           Dear ImGui 1.93.1, unmodified (core, SDL2 and OpenGL 2 backends)
mednafen/src/drivers/stb/             stb_image 2.30, unmodified, and its licence (game list snapshots)
mednafen/src/drivers/main.cpp, main.h game list loop, settings saved after each menu change,
                                      Mednafen's messages kept for the Log page, menu.* settings
mednafen/src/drivers/input.cpp, input.h
                                      command.toggle_menu (F4); a mapping set by a press
                                      (Input_MenuCapture*); mappings reloaded during play
mednafen/src/drivers/Joystick.cpp, Joystick.h
                                      the pads found, for the Controllers page
mednafen/src/mednafen.cpp, mednafen-driver.h, settings.cpp, settings.h
                                      additional options as per-game overrides
                                      (MDFNI_SetLaunchOverrides, SettingsManager::SetOverride)
mednafen/src/drivers/Makefile.am, Makefile.in
                                      menu and Dear ImGui sources
tools/gencrt.py                       generates shader_crt_data.inc from libretro slang presets
tools/gencrtdesc.py                   generates shader_crt_desc.inc (parameter names and ranges for the menu)
tools/testdisc_t1/                    console test disc T1 (section 13)
mednafen/src/pcfx/hwcheck.h           hardware checks (section 13)
```

Section 13 also changes `pcfx.cpp` (the checks' log, tags and settings, the VRR read check), `rainbow.cpp` and `rainbow.h` (strip checks), `king.cpp` and `king.h` (RAINBOW read position and peek, the rotation check), `cdrom/scsicd.cpp` and `scsicd.h` (read delay hook) and `drivers/menu.cpp` (Diagnostics page).

Section 8 also changes `pcfx.cpp` (work RAM cost, VRAM write pace), `mem-handler.inc` (BIOS ROM cost), `io-handler.inc` (HuC6261 read cost) and `king.cpp` (field flag).

Section 9 changes `pcfx.cpp`, `io-handler.inc` and `mem-handler.inc` (VRAM read pace, settings), `king.cpp` and `king.h` (KRAM read table, odd interlaced field), `huc6270/vdc.cpp` and `vdc.h` (SATB DMA length, PC-FX only), `hw_sound/pce_psg/pce_psg.cpp` and `pce_psg.h` (channel 2 write block, volume steps, PC-FX only) and `soundbox.cpp`.

Section 10 changes `hw_cpu/v810/v810_cpu.cpp`, `v810_cpu.h` and `v810_oploop.inc` (floating point, MOVBSU, interrupt entry, off unless the PC-FX sets them), `huc6270/vdc.cpp` and `vdc.h` (sprite limit from the line's timing), `king.cpp` and `king.h` (line length for the sprite limit, KING status bit 14, the drive's clock at a bus reset), `cdrom/scsicd.cpp` (unit attention, read-ahead, backward seek table, PC-FX only), `soundbox.cpp` (PSG level) and `pcfx.cpp` (settings).

Section 12 also changes `king.cpp`, `king.h` and `pcfx.cpp` (colour settings applied while a game runs).

Everything else is stock. `shader_crt.inc` and `shader_crt_data.inc` are `#include`d into `shader.cpp` rather than compiled separately. The built-in menu adds source files, listed in `src/drivers/Makefile.am` and in the committed `src/drivers/Makefile.in`. The CI runs `configure` and `make` without `autoreconf` and builds from the committed `Makefile.in`, so a `Makefile.am` edit alone would be ignored.

Build exactly as upstream: see `README_linux_compile.md`, `README_Windows_compile.md`, `README_macOS_compile.md`. `build_windows.sh` cross-compiles the Windows binary on Linux using the same Fedora container recipe the CI uses.

On Windows the program is built as a windowed program (`-mwindows` in `configure.ac` and `configure`; upstream uses `-mconsole`), so no console window opens beside it. Upstream hides its console once started, which leaves it showing where Windows Terminal hosts console programs. Mednafen's messages go to `stdout.txt` and `stderr.txt` beside `mednafen.exe`, as upstream, and to the menu's Log page.

---

## What was ruled out

Recorded so nobody re-treads it.

**Grey blocks — eleven failed attempts before the cause was found.** Per-strip quantizer reset wrecked the BIOS logo (the base table is zero until the first 0xFF block). Resetting or restoring the quantizer on null runs destroyed every RAINBOW-decoded still, because stills are full of null runs. Y-only strip-local rescales posterised the BIOS logo, proving quantizer carry across strips is mandatory. Rounding changes, scaling changes, int16-overflow theories — all tested, all disproven. The lesson: **null runs must not touch the quantizer, and carry across strips is mandatory.** The answer came from reading the unread bitstream directly, not from more theorising.

**Global speed drift (~1s over a two-minute FMV).** Measured the core directly: it reports 358,994.1 master cycles per frame against an ideal of 358,995 (263 lines × 1365) — three parts per million, 0.0004s over two minutes. Master clock correct at 21477272.72. Audio resampler tolerance 9×10⁻⁷. FMV advance divisor matches hardware. The core clock is not the cause. **Update, November 2026:** for this game the FMV shortfall turned out to be the CD drive model, not pacing. The Disc A intro was 2.1 s short of hardware in stock Mednafen and is now 0.16 s short (section 6).

**Washed-out blue on VDC menu text.** Deliberately left alone. The blue channel is already pinned at 254; the text reads pale because red and green are also high. Chroma gain cannot reach it. Candidates — the 4-bit palette chroma expansion reaching only 88% of full range, Y read too wide, or the palette format not being Y:8/U:4/V:4 — are indistinguishable without a hardware reference. The palette path feeds every VDC layer in every PC-FX game, so changing it on a guess is high blast radius with no oracle.

**Separate CD-R and pressed-disc drive timing.** Not added, by decision (2026-12-11). PCFXemu 3.0 (26f1006) splits its drive timing in two. Its pressed-disc profile, the default, reads ahead 120 sectors with no per-READ latency, so loads run faster and more leniently than under its CD-R profile. Its CD-R profile rests on four runs (one cold, three warm) of its author's own burns, with no record of disc brand, burn speed, laser condition or console model. On Paul Daniel's console, Gold Archival CD-R burns show no noticeable timing difference from pressed discs. This build keeps one drive timing, fitted to a retail console (section 6), and offers no setting that loosens it: a patch or homebrew build tested here gets no more leeway than the console gives it.

**Block-boundary over-read.** `bits_bytes_left` counts physical bytes, but the fetch decrements by one while consuming two on a stuffed 0xFF pair. 18.6% of strips over-read by up to 15 bytes. Charging the stuffed byte takes it to zero — but output is byte-identical everywhere testable, so it was not shipped. Noted for anyone working on the starvation path.

---

## Documentation

- `docs/MEDNAFEN_QoQ_CHANGE_LOG.txt` — the full record: every fix, every measurement, every rejected approach
- `docs/D4_CONSOLE.txt`, diagnostic disc D4 on the console with every figure beside Mednafen's and the cause of its drive failure
- `docs/D5_CONSOLE.txt`, diagnostic disc D5 on the console with every figure beside Mednafen's before and after the changes of section 10
- `docs/PCFX_QoQ_HARDWARE_CALIBRATION_REPORT.txt` — the timing calibration against the hardware capture: method, fits, final checks
- `docs/RAINBOW_trailing_rescale_bug.txt` — the grey block bug written up for other developers
- `docs/RAINBOW_probe_howto.txt` — reproduce the grey block finding from any build in ten minutes
- `docs/QoQ_PATCH_TECHNICAL_RECORD.txt` — the game side: font offsets, text structure, the results-screen kanji

---

## Licence

Mednafen is GPL-2, © Mednafen Team. The CRT presets in `shader_crt_data.inc` are generated from libretro/slang-shaders: crt-guest-advanced, -ntsc and -hd © guest(r), GPL-2.0-or-later; crt-easymode by EasyMode, GPL; crt-beans © 2024 Andrew Duffey, MIT (text in `mednafen/src/drivers/LICENSE_CRT_BEANS_MIT.txt`), with its blue-noise texture by Calinou, CC0. The PC Engine CD seek model in `seektime_pce.h`, which the seek latency builds on, is © 2022 Dave Shadoff. The V810 flag-use stall and the timer zero flag fix are ported from Sauce's (gameblabla) [PCFXemu](https://github.com/gameblabla/pcfxemu), commits cc3ab0b and 5b28a36; the stall timing is David Shadoff's hardware measurement. PC-FX modifications are offered under the same terms as the code they modify. Dear ImGui (`mednafen/src/drivers/imgui`) is © 2014-2026 Omar Cornut, MIT (text in `mednafen/src/drivers/imgui/LICENSE.txt`). stb_image 2.30 (`mednafen/src/drivers/stb`), used for the game list snapshots, is © 2017 Sean Barrett, MIT or public domain (text in `mednafen/src/drivers/stb/LICENSE.txt`). The CC0 1.0 text is in `mednafen/src/drivers/LICENSE_CC0-1.0.txt`.

The Windows build from Actions > Build carries `COPYING`, `NOTICES_WINDOWS.txt` (each component, its licence and where its text is) and a `licenses` folder with the licence texts above, the licence files of the Fedora package each DLL comes from (for zlib and win-iconv, whose packages ship none, the texts in `mednafen/licenses-windows`), and `DLL_PACKAGES.txt`, which names that package for each DLL.

— Paul Daniel

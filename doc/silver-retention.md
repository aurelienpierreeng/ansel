# Silver retention: bleach bypass, ENR and NEC on the negative or the interpositive

*Established on top of `36909520df`, 2026-12-20. The numbers in the tables were computed from the
module's own formula (a Python transcription of `_layer_silver()` and `commit_params()`), not
measured on film: nothing in this module has been fitted to a real strip, and it is not calibrated
on any film developed with retention. The protocol at the end is for whoever has access to a lab
that can make such strips.*

`iop/silverretention.c` (OpenCL: `data/kernels/silverretention.cl`, program 40) emulates the
metallic silver a lab leaves in the film when it skips part of the bleach, on the camera negative
or on the interpositive, and optionally a flash of the negative before development. It sits in the
scene-referred pipe right after `crystgrain` and before `finalscale` and the tone mappers: the
camera negative's grain is printed onto the interpositive, either film can keep the silver, and
only then comes the print, which filmic and its peers stand in for.

## What the labs did

Every process below keeps silver next to the dyes; they differ in where in the chain they do it.

- **Bleach bypass / skip bleach**: all or most of the bleach is left out. Kodak groups the lab
  variants under "skip bleach / bleach bypass / ENR" and describes them as raising contrast,
  darkening shadows and lowering saturation, on the original negative, the interpositive, the
  internegative or the print ([Kodak, processing techniques](https://www.kodak.com/en/motion/page/processing-techniques/)).
- **ENR (Technicolor Rome)**: on the **print**, a black-and-white developer between bleach and fix
  redevelops a controlled amount of silver. Its strength is read with an infrared densitometer, to
  which the dyes are transparent: ENR 40/60/80 are silver densities of 0.40/0.60/0.80, not
  percentages ([American Cinematographer, Nov. 1998](https://theasc.com/magazine/nov98/soupdujour/pg2.htm)).
- **NEC, Noir en Couleur (LTC)**: the same retention on the **interpositive**, so that every print
  struck from it carries the look at no cost per print (patent FR2726379A1, filed 1994; used on
  *La Cité des enfants perdus*, 1995; [Film Atlas](https://www.filmatlas.com/entry/623),
  [AC Nov. 1998](https://theasc.com/magazine/nov98/soupdujour/pg3.htm)). Its designers aimed at
  contrast and midtones more than at blacker blacks.
- **Flashing**: a small uniform exposure given to the negative before development, often through a
  filter. It adds the same quantity of light to every point, so it lifts the shadows, where it is a
  large share of the exposure, and barely moves the highlights.

The three American Cinematographer pages cited above returned HTTP 404 on 2026-12-20; the claims
taken from them (the ENR density scale, NEC's aims) were not re-read since.

The module offers the two stages that come before the print, chosen by `stage`:

- **interpositive** (the default, NEC): dense where the scene is dark, so the silver darkens the
  shadows.
- **original negative** (bleach bypass on the camera negative): dense where the scene is bright, so
  the silver brightens and separates the highlights.

The print stage (ENR, CCE) is not offered. Its silver sits after the print's own curve, so it acts
on display densities; a module placed before the tone mapper can only reproduce it as an
interpositive with a long `range`, and it would duplicate that stage. That is also why the module
is scene-referred and placed before the tone mapper.

## The model

Per pixel, in linear RGB, with `white = 0.1845 × 2^white_ev`:

0. **Flash (optional).** `x_f = x + F`, the same vector for every pixel. `F` is the filter: the
   `flash_hue` at a fixed purity (`SILVER_FLASH_PURITY`, HSV saturation 0.5 in linear Rec.709),
   taken to the working space through XYZ D50 and scaled so its luminance is `flash × 0.1845`.
   The panel paints the hue at full saturation on the tint slider, not the filter itself, which at
   that purity is too pale on screen to read the hue from. Everything below works on `x_f`.
1. **Density per channel.** It stands for the dye density of that channel's layer:
   - Interpositive, a positive: `depth_c = log2(white / max(x_c, 2^-32))`, dense where the scene is
     dark, clear at and above white;
   - Negative: `depth_c = log2(max(x_c, 2^-32) / base)`, with `base = white × 2^-range`, dense where
     the scene is bright, clear below its base.
2. **Toe and shoulder.** `toe = (depth + sqrt(depth² + 1)) / 2` rounds the start at the reference,
   so the tone curve's slope has no kink there (a kink shows as a band in smooth gradients). On the
   interpositive, `range × tanh(toe / range)` then stops the growth at the density range, its D-max
   in the deep shadows. A negative's shoulder lies above the scene's white, beyond what the print
   shows, so the negative keeps the toe alone and its silver grows linearly with log exposure.
3. **Silver.** `s = silver × mean_c(layer silver)`, in EV of light. Silver is developed where the
   dyes are, in each layer, and it is neutral: the three layers' silver add up into one density
   that acts on all channels alike. The layers weigh the same, which nothing measured confirms.
4. **Edge effect (optional).** `s' = max(s + edge × (s − blur(s)), 0)`: the adjacency effect of
   the development, whose developer exhausts next to dense areas and stays fresh next to thin ones.
   `edge` goes up to 200 % and the slider's course stops at 100 %; higher values are typed. Only the
   silver gets it, see [below](#how-far-the-edge-effect-reaches-on-film) for what that leaves out.
5. **Application.** `out_c = L_c × 2^(p × (s' − h)) × (Y + chroma × (x_f − Y))_c`, where `p` is −1
   on the interpositive (the silver darkens the print) and +1 on the negative (a denser negative
   prints lighter), `Y` is the working profile's luminance and
   `chroma = 1 − desaturation × (1 − 2^(−s'))`. The rest is the printer timing, which keeps one
   tone in place, white at a `hold` of 0 and middle grey at 1, in between proportionally in EV:
   - `h = s(white + F) + hold × (s(grey + F) − s(white + F))` takes the silver back from that
     tone, as the film received it, flash included;
   - `L_c = 2^−(l_c(white) + hold × (l_c(grey) − l_c(white)))`, with `l_c(t) = log2((t + F_c) / t)`,
     are the three printer lights. They take back, channel by channel, the light the flash added
     to that tone, so it prints at its place and neutral. Without a flash they are all 1.

### Why a gain in the scene equals a density in the interpositive

The interpositive's dye density follows the scene as `D_ip = γ × log10(E_white / E)`, γ being the
slope from scene exposure to interpositive density. A silver density `S = a × D_ip` there reaches
the duplicate negative and the print as if the scene had been `a × D_ip / γ` darker in log10 units,
which is `a × log10(E_white / E)`: γ cancels, and the result is the power law
`E' = E × (E / E_white)^a` below white. That is the module with the toe and the shoulder removed.
This rests on the internegative copying the interpositive with unity gamma, as intermediate stocks
are designed to; it is inferred, not taken from a source.

The same argument on the negative, dense as `γ × log10(E / E_base)`, gives `E' = E × (E / E_base)^a`
above the base, a gain this time: a denser negative lets less light through to the interpositive,
which then prints lighter. Before printer timing, the two stages are the same power law with
different anchors; what tells them apart is where the silver starts and stops (white and the
interpositive's D-max, against the negative's base and no shoulder in view).

### What is physics and what is a look

- **Physics, as far as the model goes:** the neutral gain, its growth with density, the
  interpositive's saturation, the edge effect up to about 30 %, and the flash as light added to
  the exposure. The flash's purity is a design choice of this version: the panel offers a hue and a
  strength, and how far the tint reaches up the tones follows from the strength alone (at 10 % of
  grey, the flash is 9 % of the light at middle grey and 62 % at −4 EV).
- **A look:** `desaturation`, labelled *additional desaturation* in the panel because it is added
  on top of the model rather than produced by it. Neutral density multiplies the three channels by the same factor, so
  in linear RGB it keeps the colour ratios exactly. The desaturation the labs report comes from
  later stages (the print's own D-max compressing channels pushed together, the viewer's adaptation)
  that this module does not model. Hence it defaults to 0 and its tooltip says so.
- **A lab decision:** `hold`. A lab times the printer lights after seeing the denser film; `hold`
  picks which point the timing keeps in place: white at 0 %, middle grey at 100 %, in between
  proportionally. The lights are timed per channel, as a printer's three lights are, so the kept
  tone loses the flash's tint as well as its extra light, and the tint stays below it. The flash
  alone, at 10 % of grey: untimed it lifts −4 EV by 1.38 EV, grey by 0.14 EV and white by 0.01 EV;
  timed on grey, by 1.24, 0 and −0.13 EV; timed on white, by 1.37, 0.13 and 0 EV. The flash is
  therefore a shadow effect at any `hold`: the timing moves every tone by the same EV, and the
  flash outweighs the scene only in the shadows. Anchored at the point where the silver starts instead, the negative stage would
  print everything above its base brighter, by 1.5 EV at grey and 2.5 EV at white at the defaults. It is applied after the silver, which the exposure module,
  placed before it, cannot do: raising exposure there also moves the silver.
  The default, 0, suits the interpositive, whose untimed print keeps its white. It does not suit
  the negative: held at white, its denser highlights push every tone under white down, the
  shadows by 2.49 EV at the defaults against 1.49 EV held at grey (table below), and a lab times
  a negative on grey or skin. The negative presets therefore set `hold` to 100 %.

### How far the edge effect reaches on film

*Established 2026-12-29, on top of `425ad2d026`.*

Developing a dense area exhausts the developer and releases inhibitors, bromide and iodide, which
diffuse sideways in the gelatin and slow the development next to it, while fresh developer diffuses
the other way. `radius` is the reach of that diffusion and `edge` its strength.

**Measured on film.** [US patent 4857448](https://patents.google.com/patent/US4857448A/en) tabulates
the MTF of four colour negative coatings developed in C-41, at 2.5, 5, 10 and 20 cycles/mm, over 14
rows of mean density in all; most values are above 100 %. The module's own formula was fitted to it
by least squares, `MTF(f) = exp(−(f / f0)²) × (1 + A × (1 − exp(−2π²σ²f²)))`, where the first factor
stands for the light spread of the film, `A` for `edge` and `σ` for `radius`:

- **Reach:** one σ for the 14 rows gives 68 µm, with an rms error of 0.024; σ from 54 to 90 µm stays
  within 25 % of the smallest squared error.
- **Strength:** fitted row by row, `A` is between 0.05 and 0.30 in 13 rows of 14, and 0.02 in the
  last. An `edge` above about 30 % is therefore a look.

**In pixels**, the reach depends on the film the image stands for: `radius = 68 µm × image width in
pixels / film width in µm`. In a 24 Mpx image:

| Film | Frame | `radius` |
|---|---|---|
| Super 35 | 24.9 mm wide, 6000 px | 16 px |
| 135 | 24×36 mm | 11 px |
| 120 | 6×4.5 | 7 px |
| 120 | 6×6 | 6 px |
| 120 | 6×7 and 6×9 | 5 px |

The default, 11 px, is the reach on 24×36 in a 24 Mpx image, in the module and in its presets.

**What it leaves out.** The coatings measured hold DIR couplers, which release inhibitors on purpose
to sharpen edges, and they were bleached: nothing measured here is the edge effect of retained
silver. ENR develops its silver in a bath of its own, so an effect on the silver alone fits it. When
a bleach is skipped, the silver comes from the same development as the dyes, and the effect should
reach both; the module still gives it to the silver alone. That last point is inferred, not sourced.

**Stronger than film.** On a 24 Mpx photograph, with the interpositive at `silver` 50 % and `hold`
100 %, `edge` 200 % at 8 px adds 1.2 times the edge contrast of 100 % at 16 px (1.1 times for the
negative at 100 %), on halos 12 px wide instead of 19 px. Those widths are where the halo exceeds
0.1 EV, on one side of a simulated 2 EV edge blurred by 1 px. At `edge` 200 %, 8 and 16 px, on both
stages, CPU against OpenCL (GeForce GTX 1050 Ti) differs by at most 20 to 41 levels of 65535 on the
16-bit export at 1200 px, against 10 with the module off.

### What the defaults do

`stage` interpositive, `silver` 25 %, `white` +4 EV (filmic's default white relative exposure),
`range` 10 EV, everything else 0. Shift and local contrast (output EV per input EV), scene
exposure relative to middle grey:

| scene | interpositive: shift | contrast | negative: shift | contrast |
|---|---|---|---|---|
| +6 EV | +0.10 EV | ×1.01 | +0.50 EV | ×1.25 |
| +4 EV (white) | 0.00 EV | ×1.12 | 0.00 EV | ×1.25 |
| +2 EV | −0.40 EV | ×1.23 | −0.50 EV | ×1.25 |
| 0 EV (grey) | −0.84 EV | ×1.21 | −1.00 EV | ×1.25 |
| −4 EV | −1.54 EV | ×1.14 | −1.98 EV | ×1.24 |
| −10 EV | −2.09 EV | ×1.05 | −2.49 EV | ×1.00 |

The interpositive puts its contrast just below white and leaves what is above white nearly alone;
the negative spreads it evenly from its base (−6 EV here) up through white and beyond, which is
the harder highlights of a bleach-bypassed negative. With `hold` at 100 %, each column moves up so
that grey reads 0: by 0.84 EV for the interpositive, 1.00 EV for the negative. With `range` 4 EV on
the interpositive, the contrast peaks at ×1.18 at +2 EV and the shadows only shift: −0.84 EV at
−4 EV, −0.87 EV at −10 EV, contrast ×1.02 and ×1.00. That is the "midtones rather than blacks"
setting.

### Pickers

`white` and `range` each take an area picker. Both read the module's input before the flash, a
separate exposure and not part of the scene, and per channel, as every module picker does
([color-picker.md](color-picker.md)):

- `white = log2(brightest channel of the area's maximum / 0.1845)`, clamped to 0–10 EV, as filmic
  sets its white relative exposure. A specular highlight in the area puts white above the
  subject's, as it does in filmic. The 0 of `white` is middle grey; colorbalancergb's white
  fulcrum and the white level of colorequal and colorprimaries count from 1.0 instead, so `white`
  +4 EV is the same scene value as a fulcrum or level of +1.56 EV.
- `range = white − log2(darkest channel of the area's minimum / 0.1845)`, clamped to 1–20 EV, so
  it is picked after `white`. On the negative it puts the base at the darkest point of the area,
  which is what a base is: no silver below it. On the interpositive it is a convention that puts
  the end of the silver at that point, and picking it replaces a preset's `range` (NEC's 4 EV).

Each declares the extreme it reads (`dt_color_picker_set_extremes()`, the maximum for `white`, the
minimum for `range`) and names the channel it kept (`dt_iop_color_picker_set_deciding_channel()`),
so that with the extremes displayed the darkroom marks with a + the pixel that set the value, and
with smaller crosses the extremes of the two other channels.

### Presets

Each preset is named after the process it stands for and keeps the defaults for what it does not
name. None is calibrated on film: the amounts are round values, a full and a half retention.

| Preset | `stage` | `silver` | `range` | `hold` |
|---|---|---|---|---|
| bleach bypass, negative | original negative | 100 % | 10 EV | 100 % |
| half bleach bypass, negative | original negative | 50 % | 10 EV | 100 % |
| NEC, interpositive | interpositive | 50 % | 4 EV | 0 % |

What is sourced is the stage of each process and, for the negative, that a lab times the print
on grey. NEC's `range` of 4 EV follows the one thing said of its aims, contrast and midtones
rather than blacker blacks, a qualitative claim from a page that no longer answers (above). Its
`hold` of 0 % is the untimed print, which keeps the interpositive's white; no source says how its
prints were timed.

There is no ENR or CCE preset: those processes work on the print, a stage the module does not
offer.

## Implementation notes

- **Two passes, on both paths.** `silverretention_silver` writes a one-channel map,
  `dt_gaussian_blur()` / `dt_gaussian_blur_cl()` blur it when the edge effect is on, and
  `silverretention_apply` reads it. Without edge effect the map is bound as its own blurred copy,
  which cancels the edge term, so there is one code path.
- **The edge radius is in full-resolution pixels**, divided by `dt_dev_get_module_scale()`. Below
  half a pixel of the current pipe the effect is skipped, rather than blurred at a radius that
  would exaggerate it. The ROI is not extended: across tiles, `tiling->overlap` (4 σ) carries the
  neighbours, but at the border of the darkroom viewport the blur sees only what is inside it.
- **OpenCL uses `log2`, `exp2` and `tanh`, not the `native_*` ones**, whose precision is the
  driver's ([opencl-math-accuracy.md](opencl-math-accuracy.md)). The CPU uses the same formulas and
  the same 2^-32 floor.
- **The luminance is the working profile's matrix row**, without its tone curve: the model assumes
  a linear working space.
- **The module is split in two files.** `silverretention.c` holds the params, `process`,
  `process_cl`, `commit_params` and the tiling, and names no GTK, GDK, cairo or pango symbol;
  `silverretention_gui.c` holds the panel, its pickers and the presets. What both use, middle grey
  and the params, which the presets of the panel fill in, are declared in `silverretention.h`; the
  introspection scanner follows first-party headers, so it reads the params there. That is the
  shape Phase 3 of
  [gtk-decoupling.md](gtk-decoupling.md) plans for every IOP, and the toolkit counter in
  `tools/check_module_boundaries.sh` does not count the `_gui.c` half.
- **What was measured, 2026-12-20, on a 24 Mpx NEF exported by `ansel-cli` at 1200 px.** A
  temporary probe dumped the module's input and output on the CPU path, before `stage`, the flash
  and the white anchor of `hold` existed: on 22,281 sampled pixels the output matched the formula
  of that time within 3.1e-7 relative, at the defaults and at `silver` 40 %, `white` +3 EV,
  `range` 8 EV, `hold` 50 %, `desaturation` 30 %. When `stage` and the flash were added, with
  `hold` still anchored as before, the interpositive without flash exported bit-identical to the
  previous build on both paths. At 1200 px the module takes 4.3 ms on the GPU (10.8 ms with the
  edge blur) and 32 ms on the CPU (51 ms), measured before the stage and flash were added. Tiling
  was not exercised.
- **CPU against OpenCL, 2026-12-29, on top of `c958cdf1db`, with the printer lights timed per
  channel.** A 24 Mpx NEF exported by `ansel-cli` at 1200 px to a 16-bit PPM, with the module alone
  in the history, once with `--disable-opencl` and once on a GeForce GTX 1050 Ti. Over ten settings
  covering both stages, `hold` 0, 50 and 100 %, the edge effect, the desaturation and two flash
  tints, the largest difference is 4 to 26 levels of 65535, against 10 with the module off, and
  99.9 % of the values differ by at most 1 level.
- **Order.** In all five order tables right after `crystgrain`. For orders deserialized from
  edits older than the module, `dt_ioppr_insert_missing_modules()` inserts it before whatever
  follows the last `crystgrain` instance (`filmicrgb` in the legacy and v3.0 orders, `finalscale`
  in Ansel's).

## From an ENR value to `silver` (inferred)

An ENR value V is the silver density, read in infrared, in the darkest patch of a **print**. Read
the same way on an interpositive, it would give `V / 100 = a × D_ip(max)`. In the module's terms
that maximum is `silver × range` EV of scene light, and one EV is `0.301 × γ` of interpositive
density, so `silver ≈ (V / 100) / (0.301 × γ × range)`. With γ = 0.6 and `range` 10 EV, ENR 60
gives about 33 %. Two caveats make this a starting point, not a conversion: ENR is a print process,
whose silver sits after the print curve and not before it, and γ is an assumed value.

## Calibration protocol

Written for the interpositive stage, whose cleanest data come from the interpositive itself; for
the negative stage, the same steps apply to two camera negatives, with the base in place of white
and no shoulder in the fit.

1. **Strips.** Film a transmission step wedge (e.g. 21 steps of 0.15 D) or a bracketed grey card
   on camera negative, with known exposure per step. Make two interpositives from it in the same
   lab run, same stock and batch: one processed normally, one with the retention. If a colour chart
   is filmed on the same roll, the desaturation can be fitted too.
2. **Densities.** On each interpositive, read every step's status M density per channel, and, if
   available, its infrared density (the silver alone). The slope of the normal strip's density
   against log10 of step exposure is γ.
3. **Silver per step, in scene EV.** `s_i = S_i / (0.301 × γ)`, where `S_i` is the infrared density
   of the retained strip, or, without an IR densitometer, the visual density difference between
   the two strips at the same step.
4. **Fit.** Against `depth_i = log2(E_white / E_i)`, least-squares fit
   `s_i = silver × range × tanh(toe(depth_i) / range)` for `silver`, `range` and `white`. `white`
   is where `s_i` falls to the noise. The slope of `s_i` near white gives `silver` directly and is
   a check on the fit.
5. **Validate on scans.** Scan the normal and the retained strip (or a print of each) with the same
   linear raw settings, apply the fitted module to the normal scan, and compare step by step; a
   residual under 0.05 D across the wedge says the toe and shoulder shapes hold. On a colour chart,
   fit `desaturation` to the ratio of the chroma of the two scans.
6. **Edge effect.** Film a sharp edge (knife edge or bar target), trace it with a microdensitometer
   or a high-resolution scan of both strips, and read the overshoot of the retained one: its width,
   in pixels of the image the module will process, is `radius`; its height over the silver step is
   `edge`. Compare with the reach and strength of [colour negatives](#how-far-the-edge-effect-reaches-on-film).

Scanned negatives need nothing special: `negadoctor` inverts them early in the pipe, so the module
sees scene-referred RGB like any other image.

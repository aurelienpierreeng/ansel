<!-- Provenance: every finding carries the commit it was established against. -->

# negadoctor (`src/iop/negadoctor.c`)

> Findings about the negative inversion module that cost real work to establish: its densities and black
> points, the wands, the print on a paper, how far a scan reads densities, and dodge and burn. They moved here from
> [`iop-notes.md`](iop-notes.md) on 2026-12-03, on top of `8d9a4a2c83`, unchanged but for the headings.
>
> Each finding below is dated with the commit that established it. A finding is only as good as its hash:
> before acting on one older than the code you are changing, re-measure it — and re-date it here when you
> do. Where an earlier version of a claim was **wrong**, that is recorded rather than quietly corrected.

## D max is v1's alone

*On top of `5d562f394f`, 2026-12-08. Measured on `861669dc07`, the same commit before the branch was rebased onto
`masks-module-owned-shapes`, which changed only the type flag of the dodge shapes, not what is rendered.*

Only v1's print of a negative reads the `D_max` param. Everything else reads densities on the scale of
`DT_PRINT_REFERENCE_D_MAX`, Cineon's 2.046 D (`film.h`), which the papers' contrasts and the wands' constants are
written in. Two helpers say which:

- `dt_iop_negadoctor_black_point_unit()`: the density the black points (`B[c]`, `dt_iop_negadoctor_black_point()`) are stored as fractions of, and
  the densities are read in. `D_max` in v1 on a negative, 2.046 on a v2 negative and on any slide.
- `dt_iop_negadoctor_print_density_scale()`: what the corrected density is counted in. 1 on a negative, which is printed from the
  fractions; the unit on a slide, which shows its densities as they are.

`dt_iop_negadoctor_data_from_params()` folds both into the coefficients, so that the corrected density `_corrected_density()`
gives is `wb_high[c] · scale / unit · (B[c] · unit − D[c])`. `process()`, `process_cl()` and every picker go
through the same `d->wb_high` and `d->offset`. Each picker that goes back from a corrected density to a black
point (the black point and white balance pickers) divides by `wb_high[c] · scale`, and each one that reads a
density as a fraction divides by the unit. The black point sliders' bauhaus factor is the unit too, so they show
densities in D in either version.

v2's `D_max` is not read at all. Its slider and section show with v1 on a negative alone. `toggle_stock_controls()`
is called again when the version changes, and `_density_sliders_update()` runs again on a change of version or of
film stock. Switching versions keeps the black points' densities: v1 → v2 multiplies the fractions by
`D_max / 2.046`, v2 → v1 divides the farthest one by it for the bias and keeps the others' ratios to it as the
shadows color cast.

- MULTIGRADE's `paper_contrast` is `DT_PRINT_REFERENCE_D_MAX` (below, *The film's densities*).
- Without a paper, dodge and burn moves the corrected density by `log10 F` on the same scale as the light:
  `shift_scale` is `1 / 2.046` on a v2 negative, 1 on a slide, in v1 and on a paper, whose log exposure takes the
  light itself. The kernel takes it as its last argument.
- The wand's grey is 0.43 D of the film clearer than the white, in the layer that the contrasts raise least
  (`_grey_shift()`, below, *The wand's grey is as far from the white in the three layers*).

Until this change, v2 stored its black points as fractions of the `D_max` param, its slider hidden: a colour
negative's print moved with a value the user could no longer see. A v2 sidecar written then with `D_max` away
from 2.046 and black points away from 0 now prints those black points at other densities. v2 had not shipped,
so its params version stays.

**Measured** with `ansel-cli` on a synthetic float TIFF (1024 × 768) rendered to linear Rec. 2020, the sidecars
written by a script:
- against a build of the same patch with `D_max` as the v2 unit, fifteen of seventeen settings render bit for
  bit alike on the CPU: v2 colour negatives without a paper, with a saturation, on paper primaries and on two
  full paper profiles; slides shown, under the Scanlight with Velvia, and on both Cibachromes; black and white
  negatives without a paper and on MULTIGRADE at D max 1.6 to 2.4; a v1 negative;
- a colour negative on Kodak Endura Premier with non-zero black points, at D max 1.6 and 2.4, moved by 0.028 and
  0.022 at most, and now renders bit for bit as at D max 2.046;
- that build against `5d562f394f` (measured on `35f423bcaa`, the same commit before two rebases) rendered
  eleven v2 settings and a v1 negative bit for bit alike on the CPU at D max 2.046;
- OpenCL on a GTX 1060 and the CPU differ by at most 9.8e-7 over the seventeen settings.

The pickers were not run in the GUI, and dodge and burn was not rendered with shapes.

## The shadows color cast scales the bias in v1; v2 has one black point per channel

*Found on top of `6a9005ef9c`, 2026-11-13; v2's black points on top of the same commit, 2026-11-14; the black point picker's pixel on top of `8e77b45cff`, 2026-11-14; what the black points and the illuminant gain do to each tone on top of `8e77b45cff`, 2026-11-15; v2's saturation, the layer contrast pickers and the split of the black points' color and level on top of `b13472e7f4`, 2026-11-16; the labels by the neutral and black point pickers, and the pair setting the gains alone, on top of `218e6d865f`, 2026-11-17; the wand on a white, on top of `cdfa91b84f`, 2026-11-18; the saturation from the gloss alone on top of `44bb51da9f`, 2026-11-18; the wand's paper black on top of `ca95c58d7e`, 2026-11-18; the wand's saturation at 0, no longer from the gloss, on top of `8d9a4a2c83`, 2026-12-03.*

`process()` prints `exposure · (1 + black) − exposure · 10^(wb_high[c] · (B[c] − D[c] / D_max))`,
`D[c]` being the density above the film base, `D_max` standing for `dt_iop_negadoctor_black_point_unit()` (above): the param in v1,
2.046 in v2. The density printed at the paper black
(`exposure · black`) is therefore `B[c] · D_max` in each channel, `B[c]` being `dt_iop_negadoctor_black_point()`:
`offset · wb_low[c]` in v1, `black_point[c]` in v2. The `version` param selects it.

In v1, `D_max` is a scale, not a measurement; v2 does not read it (above). The density `D[c] = log10(Dmin[c] / pixel)` is read from the linear
raw without it, and it only divides the layer contrast: `wb_high[c] / D_max` is the gain on the density
(2026-11-29, on top of `fcb42e62cf`). Fixing it at 1 and letting the layer contrasts and the paper gamma absorb it
gives the same image, so a measured `D_max` (2.01 on the blue channel of a trichrome merge, 2.046 by default,
the Cineon range) only moves the values of the sliders. The black points are in true densities only where
`wb_high[c] / D_max = 1`. The tooltip says so in two lines.

The pickers solve against the coefficients `process()` applies: `dt_iop_negadoctor_data_from_params()` derives them
from the params, `commit_params()` and the seven pickers that read the film's densities call it, and the
paper black and print exposure pickers evaluate the density through `_corrected_density()`, the same
expression as `process()`. A picker that rebuilds the formula from the params by itself drifts from
the render. The exposure picker used to leave `wb_high` out of the black point term, an error of
`(wb_high[c] − 1) · B[c]` in corrected density, nil only with `wb_high` at 1: replayed on the module
input of 20250921_0007 (v2, bias 0.135) with `wb_high` 1/1.1/1.25, its densest pixel printed at 0.953
instead of 0.96, and at 0.96 once the term is in. On a black and white negative,
every picker used the three `Dmin` components that the Dmin picker stores, while the render uses only
the first. Measured on 2026-11-12, on top of `6a9005ef9c`, by replaying both versions in Python on a
black and white pick with `Dmin` stored as (1, 0.45, 0.25): with the D max picker built from the
params, the densest pick landed at 1.25 × D max instead of 1; with the exposure picker built the same
way, its print reached 1.012 instead of the 0.96 target.

In v1 a shadows offset moves the black point by `(wb_low[c] − 1) · offset`: nothing at zero bias, and
the other way with a negative bias, such as −0.05 (−0.10 D), the bias default of params v1 and v2.
The default is now 0, Cineon's reference black: code value 95 is the film base, 0.000 D above D-min
in Kodak's recorder aims (H-387). The bias corrects how the film was exposed when shooting, not the scan:
a scan exposure scales D min and the pixel alike and cancels in `log10(D min / pixel)` once the base is
picked on the same scan (measured on 20250921_0007: +1 EV gives the same render). Measured by replaying
`process()` in Python on a grey ramp, with image 18364's D min, D max and gamma, paper black and print
exposure picked once per bias and then kept: a red shadows offset of 1.2 changes the red output at
0.4 D above the base by −0.62 EV at bias +0.134 D, 0 at bias 0 and +0.41 EV at −0.102 D.

In v2 the bias and the cast are one parameter, `black_point[c]`, the density of the blacks above the
film base in each channel, so the cast is a difference between channels rather than a multiplier
that needs a bias. v2 first kept the bias and added a dye density per channel,
`B[c] = offset − shadows_density[c]`: dye in the layer channel c mostly sees, as a color filter in the
enlarger, which the same replay showed to match 0.027 D really added to the film's red density, to
7e-20. A black point slider acts the other way from such a dye: raising it darkens that channel of
the print, so the blacks get the complementary color.

A black point moves the shadows and hardly the rest, so it does not correct the tint of the image: the
print curve `(1 + black − E)^grade` turns a density offset into a large change near the blacks only.
Measured by replaying `process()` in Python (D max 2.05, paper black 0.0755, grade 4, gloss 0.75), a black
point lowered by 0.05 D in one channel raises that channel of the print by 1.93 EV at 0.05 D above the
blacks, 0.59 EV at 0.30 D, 0.21 EV at 0.75 D (Cineon's mid grey) and 0.03 EV at 2.05 D. Under an enlarger
the same filter moves the mid-tones as well, the paper's curve being an S in log exposure.

The illuminant gain `wb_high[c]` is neither a paper tint nor a preflash: it multiplies the slope of the
paper's log exposure against the film's density in one channel, about the black point, so it is a contrast
per layer, which corrects crossed curves and which an enlarger has no control for. Measured by replaying
`process()` in Python (D max 2.05, paper black 0.0755, grade 4, gloss 0.75), gain 1.46 against 1: the print
is the same at the black point and at the paper white (10 D above the blacks), and 2.71, 2.18 and 1.27 times
higher at 0.30, 0.75 and 2.05 D. A tint would scale every value alike, white included; a preflash, a uniform
exposure, is in this model a paper black per channel.

So the gain belongs to the film, its development and the scan, and the light of the scene to the black
points: a cast multiplies the exposure of a layer, which on the straight part of the film's curve adds the same
density to every tone of that channel, and `wb_high[c] · (B[c] − (D[c] + ΔD) / D_max)` is exactly the image of
a black point lowered by `ΔD / D_max`. The gain sliders ("red layer contrast", …) are on the film properties page, under "layer
calibration". In v2 two pickers, "darker neutral" and "lighter neutral", measure them between two neutrals
of different tones: `wb_high[c] ∝ 1 / (D_dense[c] − D_clear[c])`, the two sorted by density whichever picker took
them, normalized so that the smallest is 1, in which a cast cancels. The pair fits a straight line through two
points of each layer's curve, and the line that keeps a whole range closest to a curved one goes through two points
inside it, not through its ends; the tooltips ask for two greys well apart, clear of the black and the white, as
the measurement below found. They set the gains and nothing
else: the gains pivot on the black points, so the frame then shows the cast of its light, which the "white
balance" picker of the corrections page takes out. They first set, in the same gesture, the black points that
print both neutral, `black_point[c] = D_clear[c] / D_max + K / wb_high[c]` with `K` the mean corrected density
of the clearer neutral: the same black points as the white balance picker on it, but it put a property of the frame
into the calibration of the film and did twice what the corrections page does. The first pick is
kept in the GUI data until the second, and forgotten by `gui_update()`. A line under the two pickers says which
one is still to pick, then how far apart the two are in each channel; under 0.05 D in one channel the pair
measures no slope, the parameters stay, and the line names that channel instead. v1 keeps the picker that neutralizes
one area against the black points, `wb_high[c] ∝ 1 / (D[c] − B[c] · D_max)`; it is the same measurement with
the black point as the lower neutral, right only when the black points come from a neutral of the same frame.

Replayed in Python on a synthetic film (layer slopes 0.55 / 0.62 / 0.70, D75 against D55, D max 2.05, paper
black 0.0755, grade 4), on top of `b13472e7f4`, 2026-11-16: on a straight-line film, grey at 18 % and white
at 90 % give gains 1.2727 / 1.129 / 1, the slopes' ratios to four digits, and every neutral from 1 % to 90 %
prints neutral. With a toe (a softplus 0.4 log exposure wide), the gains are off by 0.3 % and the neutrals
from 9 % up within 0.006 EV, the 3 % one 0.08 EV off; the v1 picker, with the black points on the 1 % neutral
in the toe, gives 1.2961 / 1.1437 / 1 and a grey 0.03 EV blue, because the toe takes less of the cast.

In v2 the black points hold two things, which two pickers on the corrections page set apart, each keeping
what the other and the pair of neutrals set, the pair keeping the black points in turn: their color (two degrees of freedom, the cast of the light) and
their level (one). The "white balance" picker sets the color from one neutral area, any tone, with the gains kept:
`black_point[c] = D[c] / D_max + K / wb_high[c]`, `K` the mean over the channels of the
corrected density the area printed with. Every black point moves by `δ[c]`, every pixel's corrected density
in channel c by `wb_high[c] · δ[c]`, whose mean over the channels is 0, so the mean corrected density of every
pixel, the level of the blacks, stays. The black point picker sets the level: all three black points move by
`−K / wb_high[c]`, the same corrected density in every channel, so a neutral stays neutral, `K` being the mean
over the channels of the corrected density of the pixel the print makes dark in all three channels
(`DT_COLOR_PICKER_EXTREMES_MAX_OF_MIN` on the corrected density, see [`color-picker.md`](color-picker.md)),
which then prints at the paper black in the mean of its channels; a line under its slider ("The black point has a
slider of its own" below) gives that pixel's
densities above the film base, in the unit of the black points, from the film base current when it is drawn.
Taking the mean rather than its darkest
channel is what makes the two commute; the paper black picker keeps that channel above the paper.

The black point picker used to give the pixel's three densities to the three black points, so that it
printed neutral at the paper black: the color and the level at once, from a black. Picked after the pair of
neutrals, it undid their color. Measured on top of `b13472e7f4`, 2026-11-16, by replaying `process()` on the
grey ramp of a SpyderCheckr on Portra 400 (image 20261113_0007, D max 1.545, module input exported by
`ansel-cli` with negadoctor off): the pair on the 4th grey and the white gave black points 0.160 / 0.018 /
−0.006 D and the ramp neutral within 0.012 EV between them; the black point picker then set 0.034 / 0.036 /
0.016 D, and the ramp printed red, R/G +0.20 EV on the white, +0.46 on the 4th grey, +0.90 on the black.
A black lies in the toe, where the red layer is flatter than the line through the two neutrals predicts.
With the split, on the same ramp, the black point picker after the pair keeps the white and the 4th grey
neutral to 0.000 EV, and "white balance" then black point gives the same black points as the reverse order to
1e-6 D. With the pair's gains on default black points, "white balance" on the 4th grey gives back the
result of the pair when it set the black points too, which is why it no longer does, and on the black patch +0.08 to +0.19 EV of red over the ramp: a mid grey is the safer neutral.

Which pair calibrates matters on a real film, because its curve is not straight below the mid tones.
Measured on top of `218e6d865f`, 2026-11-17, on the same chart in the GUI (D max 2.046, paper black +22 %,
grade 7.49), the black point picker on the room's shadows (0.021 / 0.035 / 0.017 D), then the print replayed
in Python on the right-hand grey ramp, saturation left out. Gains between the 4th grey and the white,
1.10 / 1.12 / 1, with the white balance on the 4th grey: white to 4th grey within 0.03 EV, then the 5th grey
R/G −0.28 and B/G −0.21 EV, the black −0.91 / −0.77 EV, green; with the white balance on the 5th grey
instead, the error moves into the light tones, +0.10 to +0.19 EV magenta, the black still −0.43 / −0.41 EV.
Gains between the 5th and the 2nd grey, 1.07 / 1.17 / 1 (the GUI line read 0.531 / 0.484 / 0.567 D apart,
the replay 0.531 / 0.484 / 0.568), with the white balance on the 5th grey: the whole ramp from the white
to the 5th grey within 0.09 EV, the black −0.16 / −0.26 EV, and the room's shadows still at the paper black
(mean corrected density −0.0015 D), the pair having left the black points alone. Two neutrals inside the ramp, both clear of its
ends, make the safer pair.

It first took the clearest pixel of the clearest channel, the channel the bias picker keeps, which is
wrong on a saturated color: a red object is clear on the film in blue and green but dense in red.
Measured on top of `8e77b45cff`, 2026-11-14, by dumping the module input of image 51159 (Agfa HDC 200,
D max 2.050) on a box holding a red glass and replaying both rules in Python: the old one took a pixel
of the glass, black points 0.811 / 0.190 / −0.031 D, with 94.8 % of the box printing below the red black
point; the pixel clear in all channels gives 0.016 / 0.033 / 0.033 D, 0.56 % of the box below it in
blue at most. On 20250921_0007 (D max 1.429), on a box of blacks, both rules land within 3 px of each
other and within 0.01 D (0.198 / 0.211 / 0.220 D against 0.192 / 0.207 / 0.228 D). Keeping the rule
but choosing among the three per-channel clearest pixels the one clear in all channels is not enough:
on 300 random boxes of 51159 it differed from the scan of every pixel by more than 0.05 D in 34, by
0.26 D at most.

The paper black picker has the same flaw and the same fix. It takes `black` as the highest, over the
channels, of `0.1 − (1 − 10^corrected density)`; it used to evaluate it on each channel's clearest value,
so a saturated color lifted the blacks to keep its darkest channel above the paper. It now takes the
pixel the print makes dark in all three channels, `DT_COLOR_PICKER_EXTREMES_MAX_OF_MIN` on the corrected
density `_corrected_density()` gives, and evaluates the three channels of that pixel. Measured on top of
`8e77b45cff`, 2026-11-14, on 300 random boxes of the module input of 51159 with the black points picked
as above (`wb_high` 1.461 / 1.085 / 1): the old rule set `black` higher by 0.013 in median, 0.092 at the
95th percentile and 0.214 at most. The black point picker's scale was then `1 / Dmin` alone, not the print's:
`wb_high` and the black points differ between channels, and that pixel's `black` was off from the exact
one by 0.037 at the 95th percentile and 0.136 at most. Both pickers now look on the print's scale, and ask
negadoctor for it
(`_picker_channel_scale()`) at each sample. The helper's C finds the same pixel as the exact rule in
float64 Python on all 1,200 boxes tried (300 per picker, on 51159 and 20250921_0007).

`legacy_params()` maps params v1 and v2 to `DT_NEGADOCTOR_V1`, so older edits render as before, and
fills `black_point[c] = offset · wb_low[c]`; new instances and the built-in presets are v2. Switching
in the GUI converts with the same product one way, which keeps the image. The other way takes the
black point farthest from the base as the bias and divides the others by it, which keeps the image
except where v1 cannot hold it: black points of opposite signs, all at zero but one, or ratios outside
`wb_low`'s 0.05–2. v1 keeps its own sliders, swatch, normalize and shadows picker, hidden in v2.

The paper grade raises the colors with the contrast: `process()` used to raise each channel of the print to
`gamma`, so the ratios between channels, the saturation, grew as fast as the tones. Replayed on the module
input of 20261114_0007_01 (51150, the Agfa HDC 200 tree, with its own input profile) with the wall kept at
the same print value, the 95th percentile of the reds' chroma went from 103 to 110 and 121 at grades 4.5, 6
and 8.47, and the reds outside sRGB from 30 % to 42 % and 56 %. v2 prints `Y^gamma · (RGB / Y)^color_gamma`
instead, `Y` being the luminance of the print in the working RGB, Rec. 2020's when the print goes through a paper's dyes (`_print_luminance()`), and
`color_gamma = gamma · (1 + saturation)`. A neutral has `RGB = Y` and prints as before at any saturation; at
0 the expression is each channel raised to `gamma`, and `process()` takes that path, so that a v2 edit at 0
renders bit for bit as before (measured with `ansel-cli` on 51150, both builds). At grade 8.47 with the colors
kept at grade 4.5 (saturation −47 %), the replay gave a chroma of 55 and 31 % of the reds outside sRGB, and
the same tones as grade 8.47 (L 0 / 72 at the 10th and 90th percentiles). A saturation of −100 % is not a
neutral rendering of the scene but a grey print: at an exponent of 1, the reds fell to a chroma of 9, since
the grade is what gives the negative its colors.

The saturation is stored in `offset`, which v2 does not use: params keep their size, and v2 edits, all at
`offset` 0 when this was written (24 of them in the library this was measured on), keep their render. The
field keeps its name and description, so whatever shows params by their introspection names shows a change of
the v2 saturation as one of "film exposure bias". Switching from v1 to v2 sets it to 0 after building the
black points from it; switching back rebuilds it from the black points. Its slider is a second
`dt_bauhaus_slider_from_params()` on the same field, relabelled and shown in v2 only.

In v2 the wand sets the saturation too (`_auto_saturation()`), and the wand button at the right of the
saturation slider sets it alone. Without a paper it is 0: the grade raises each channel to its power, so the
colors follow the contrast of the tones, as a print's channels each follow the paper's curve, and on a full
paper profile 0 is what spektrafilm's print gives (see the paper section below). With a paper's primaries only,
it makes up for the dyes' desaturation. It used to take the gloss's share out of the grade instead:
`color_gamma = log(0.90 / 0.18) / (print_white − print_grey)`, the grade the wand would take without the gloss,
so the saturation depended on the gloss alone, −4.97 % at 0.75, −18.75 % at 0.5, −34.34 % at 0, 0 from 0.9 up.
The aims say nothing about the colors, so that rule was an extension of them, not a quote, and it tied the colors
to a highlight roll-off; it went on 2026-12-03, on top of `8d9a4a2c83`. The wand still uses the gloss for the
grade and the exposure, which must place the white at 90 % after it.

No saturation removes what makes saturated reds stand out on 51150: their green and blue sit 0.26 and 0.15 D
above the blacks, where the print curve's log slope times the grade is 8.8 and 14.4 per D, against 2.3 at
Cineon's absolute grey (0.75 D) and 2.4 for their red (wand grade 12.92, gloss 0, paper black 0.1017, replayed
in Python on top of `b13472e7f4`, 2026-11-16). That is the shape of the print curve in the shadows, which no
single exponent corrects.

Units: a density is the log10 of a transmission ratio, so 1 D = 10 dB = 3.32 EV; D max and the bias
used to be labelled " dB", ten times off. `offset` and `black_point` are stored as fractions of
`dt_iop_negadoctor_black_point_unit()`, D max in v1 and 2.046 in v2, and shown as densities through the bauhaus factor, in D or in printer points (0.025 log exposure, so
40 to the density unit), as `plugins/darkroom/negadoctor/density_unit` says. Both are true units of what the
sliders hold: `process()` takes `10^corrected = (10^(B[c] · D_max) · 10^(−D[c]))^(wb_high[c] / D_max)` in v1, and
`/ 2.046` in place of `/ D_max` in v2 (above), so the
black point multiplies the light through the negative as a printer's lamp does, and in D it is that
printing log exposure. CC (Kodak color compensating filters, 0.01 D) was offered too and was removed: it
counts the density of a colored filter, whereas the bias is the same in all channels (a neutral filter is
counted in D, as ND) and a black point reads with the sign opposite to the filter it stands for, raising it
being removing filtration. The channels are those of the working RGB, which negadoctor processes in after
the input profile, not Kodak printing density: a value in points is a lab printer's only as far as these
channels are the print stock's sensitivities. Neither the factor nor the unit is a param: whatever sets D max
without its slider callback (its picker, under `dt_gui_freeze_begin()`) calls
`_density_sliders_update()` itself, and `gui_changed()` calls it on a change of D max, version or film stock.

The wand of print properties is an area picker ("Auto tune print"). It first sets the paper black as the paper
black picker would, in that picker's area, the one it last had or the image less a 64 px border until it had
one, which is not shown (`dt_iop_color_picker_measure_max_of_min()`, see
[`color-picker.md`](color-picker.md)); if that area cannot be read, the black stays as it is. On a full paper
profile it reads no area: it takes the paper's D max to the screen's black ("Black, then exposure, then grade"
below). The black comes
first because the white and the grey print on it, and it does not depend on what the wand sets next, so a
second pick of a white finds the same black. Measured in the GUI on top of `ca95c58d7e`, 2026-11-18, with
`-d dev`: once the paper black picker had sampled a 7 × 8 px area of the preview, maximum 0.402525 / 0.16448 /
0.205041, each of the wand's next three picks found that same pixel there; before that picker had an area,
every pick took the default box and found one same pixel. Then it sets print exposure and grade from the film
settings and that black: the brightest point of the area, a white that keeps its detail, prints at 90 %, and a
density 0.43 D clearer at 18 %, Cineon's diffuse white (code 685) and mid grey (code 470) 215 codes of 0.002 D
apart: two equations linear in grade and `log(exposure)`. The brightest point is each channel's densest value
on the film, `DT_COLOR_PICKER_EXTREMES_MIN`, as the print exposure picker takes it, so the area must hold no
light source, specular reflection or dust. The channel that prints it lightest sets both aims, so that no
channel of the white passes 90 %, and the darkroom marks it with the +; a geometric mean over RGB, which the
wand used before, put the lightest channel above 90 %. When the grade is clamped, the white keeps its aim and
the grey misses it. A paper black low enough to print the grey at zero or below in that channel leaves its log
infinite or NaN, and the wand then keeps exposure and grade. Like every area picker, it starts on the whole
image less a 64 px border (`_picker_initialize_geometry_raw()` in `gui/color_picker_proxy.c`), so its first
result takes the image's brightest point, which is right when that point is a white with detail and not a
light source or a reflection.

It used to anchor the grey and white at Cineon's absolute densities, 0.75 and 1.18 D above the blacks, and
printed underexposed frames dark. Measured on two Agfa HDC 200 frames, 51150 and 51154, replayed in Python
from `ansel-cli` float exports with negadoctor off: their integrated densities are 0.41 and 0.26 D and their
diffuse white (a white dog) about 0.6 D, while the roll's fogged leader reads 1.96 D above the base on the
D max picker, against 1.86 D for Cineon's code 1023: the film fills Cineon's scale, so the frames sit 0.35
to 0.6 D under a normal exposure. The absolute aims gave grades 8.99 and 9.86, the dog at L* 45 and 32 and
12 % and 36 % of black pixels; with the grey on the frame's integrated density instead, which the wand did
before it took a white, they give 4.31 and 3.58, the dog at L* 87 and 93 with the shadows open. In the GUI on
51150, with D max 1.99 and the paper black at 0.10, that picker gave grade 4.29 and +0.39 EV, the dog at L* 90
on the screenshot. Anchoring the grey on D max instead (D max − 1.106 D, Cineon's
1023 − 470) puts it at 0.85 D with the leader's value, grades 11.3 and 12.2, the dog at L* 32 and 20: a roll
constant cannot follow the exposure of each frame, which is what the printer's exposure is for. Measured on
top of `b13472e7f4`, 2026-11-16.

The aims crush the shadows wherever they sit: the print curve, `log(output)` against density, is concave
whatever its parameters, so no grade, exposure and black fit grey, white and a shadow point of Cineon's
line together. With the absolute aims, 0.30 D above the blacks printed at 0.001 to 0.003 against 0.033 on
that line.

### The wand's grey is as far from the white in the three layers

*On top of `f93f0d6201`, 2026-12-26.*

Cineon's 0.43 D is a distance between printing densities, where a grey has the same density in the three channels. A
color negative reads so only once the layer contrasts have matched its layers, so `_grey_shift()` counts it on the
corrected density: `0.43 · min(wb_high)` in every channel, which is 0.43 D of the film in the layer that the
contrasts raise least, the one the two neutrals match the others to. With `0.43 · wb_high[c]` instead, 0.43 D of the
film in every layer, the grey was too clear in the raised layers. It was no neutral, the grade came out too soft, and
a neutral grey printed too light. A common factor on the three contrasts moves the grade alone, not the print.

- **Black and white** keeps `0.43 · wb_high[c]`: a single layer of silver holds the grey, equally far from the white in
  the three channels of the scan, and there the contrasts tone the print.
- **A slide** takes `DT_SLIDE_GREY_ABOVE_WHITE`, the same corrected density in the three channels, and a **digital
  image** has the same contrast in its three layers.

**Measured** by calling the wand of `negadoctor_gui.c`, compiled with its sliders' limits stubbed, on a neutral white
1.18 D above the base and a neutral grey 0.75 D above it, both in the hardest layer. The table gives what the grey
prints at, against its 18 % aim, with `0.43 · wb_high[c]`; with `_grey_shift()` it is 18.0 % in every case.

| Layer contrasts | None | Endura's primaries | Endura Premier | Portra Endura |
|---|---|---|---|---|
| 1.34 / 1.07 / 1 (slopes 0.47 / 0.59 / 0.63, Eastman 5245) | 33.0 % | 30.3 % | 26.6 % | 27.3 % |
| 1 / 1.196 / 1.213 | 18.0 % | 20.2 % | 25.0 % | 25.0 % |
| 1 / 1 / 1.34 | 18.0 % | 18.2 % | 19.8 % | 19.7 % |
| equal | 18.0 % | 18.0 % | 18.0 % | 18.0 % |

Without a paper, the error is that of the channel that shows the white lightest, here the first of three equal ones: red.
v1 without a paper gives the same figures. Black and white with and without MULTIGRADE, slides shown and on
Cibachrome, and digital images give the same grade and exposure with either.

On two scanned frames, exported with `ansel-cli` with the settings found on a white of each, the grade goes from 4.799 to
5.433 on Portra Endura (contrasts 1 / 1.196 / 1.213) and from 3.434 to 3.552 on Endura Premier (1 / 1 / 1.34). The
white stays within 0.003 of its luminance, and the tones at 0.25 go to 0.172 and 0.230. The pickers were not run in
the GUI.

### The black point has a slider of its own

*On top of `7ed14483e4`, 2026-12-25.*

In v2 the corrections page has a **black point** slider, **white point** on a slide, from 0 to 5 D above the film
base (the bare light on a slide), with the black point picker on it. It shows the level of the three black points,
the mean of their densities weighted by the contrasts of the layers:
`level = 2.046 · Σ wb_high[c] · black_point[c] / Σ wb_high[c]` (`_black_point_level()`).

That mean and no other, for two reasons. The picker brings the mean corrected density of its pixel to 0,
`Σ wb_high[c] · (black_point[c] − D[c] / 2.046) = 0`, so the slider then shows the same mean of the pixel's
densities `D[c]`: what the picker measured. And the white balance picker keeps the mean corrected density of every
pixel, so it does not move the slider. A plain mean of the three would fail both once the layer contrasts differ.

The slider moves the three black points by the same corrected density (`_black_point_level_set()`), as the picker
does and through the same function, so a neutral stays neutral. A layer contrast moves the slider, since it weighs
the mean, and not the black points. The level is no parameter: it is computed from `black_point[]`, so the params keep
their layout and older edits their render.

- **Below 0.** The slider drags from 0, but shows and takes a level down to −2.046 D. A digital image needs it: its
  virtual negative has its base 4 EV under the mid grey, and the shadows below that read less than 0. Older edits
  may have it too. Clamping the picker at 0 would have changed both.
- **`black_point[]` goes up to 5** (10.2 D), from 1 (2.046 D), which a level of 5 D passes in every channel. Its three
  sliders still drag over ±2.046 D.

Checked in Python on 200,000 random draws of contrasts, black points and pixels: the picker gives the black points it
gave before the slider, the slider shows the pixel's mean, the white balance keeps it, and going to 5 D and back gives the
same black points, all within 1e-14 D.

## Black, then exposure, then grade

*On top of `5d562f394f`, 2026-12-09. Written before any build: nothing below is measured yet.*

In v2 the three print settings are set in that order, in every mode, and none of them moves what the ones before
it set. The pickers and the wand follow it.

- **The black depends on neither the exposure nor the grade.** Without a paper it acts on the light before
  them, and they multiply that light and raise it to a power, which takes no light to 0. A negative's picker
  leaves 0.1 of the light, as it always did. A slide's veil leaves `NEGADOCTOR_SLIDE_FLOOR`, 0.001, of the light
  of its darkest point. It used to leave the root of that floor at the contrast of the moment, so that the point
  showed at 0.001 after the contrast, which tied the veil to the contrast (the slide's print wand, below, has
  what that did). On a paper the black is a veil over the print, after the curve. It used to take the darkest
  point of the area to 0 at the exposure and grade of the moment. It now takes the paper's D max, the curve's
  highest density, to the screen's black: `−10^(−D max)`, since the dyes' rows sum to 1 and keep that neutral.
  It reads nothing from the image, and the exposure and the grade set how dark the print goes, as under an
  enlarger. A MULTIGRADE filter moves the centres of the curve's three CDFs, not their amplitudes, so D max is the
  same through every filter.
- **The exposure picker aims as the wand does.** The brightest point of the area goes to 90 %. Without a paper,
  that is in its lightest channel, before the gloss, through the film's or the paper's dyes. On a paper, it is in
  luminance through curve, dyes and veil, by the wand's bisection (`_paper_ev_for_luminance()`). The picker used
  to aim at 0.96 in the brightest channel: before the grade without a paper, ignoring the paper's dyes with its
  primaries only, and through the veil in the paper's toe on a paper.
- **The grade turns the print about that white.** On a paper it already did (`_paper_at_grade()`). Without a
  paper, the print was `(exposure · light)^grade`, which turns about 1. In v2, `dt_iop_negadoctor_data_from_params()` now puts the
  factor `w^(1/grade − 1/normal)` on the light (`dt_iop_negadoctor_log_pivot()`). Here `w` is the 90 % white before the gloss and
  `normal` the normal grade, 4 on a negative and a contrast of 1 on a slide. The print is
  `w · (exposure · light / w^(1/normal))^grade`: unchanged at the normal grade, and a white that the exposure shows
  at `w` stays there at every grade. The factor is folded into the `exposure` and `black` coefficients, so
  `process()` and the OpenCL kernel are unchanged. With a negative's default gloss of 0.75, `w` is 0.979 and the
  factor at grade 8 is 1.003. On a slide without roll-off, `w` is 0.90 and the factor at a contrast of 1.5 is
  1.036. v1 keeps its print.
- **The wand runs the three steps.** It sets the black, then the exposure the exposure picker gives, then the
  grade that puts the grey at 18 %. Without a paper the grade is the formula it had,
  `(log w − log grey) / (shown grey − shown white)`, and the exposure is `10^(log w / grade − pivot + shown white)`,
  which in v2 is `10^(log w / normal + shown white)` at every grade. A negative and a slide shown now go through one
  function, `_auto_print_without_paper()`, on `_shown_density()`. On a paper the wand still bisects the grade and
  solves the exposure again at each grade, so that the white keeps its aim exactly. The exposure it ends with is
  the picker's at the grade found, and moves little with the grade, which turns the print about the paper's white.

Without a paper the picker and the wand take each channel to the power of the grade, which leaves out v2's
saturation: off the neutral, the saturation moves the white's lightest channel. In v1 the exposure picker aims
at 90 % after the grade too, so there it depends on the grade, and the wand still solves the two together.

## Printing on a paper

*On top of `8d9a4a2c83`, 2026-12-03; Ultra Endura, Ektacolor Edge and the generic paper on top of the same commit,
2026-12-03.*

In v2 on a color negative, `paper profile` (the `print` param) chooses how the print is made, and `paper` which paper:

- **None (working RGB primaries)**: the print above, its grade a power, its channels the working RGB's primaries.
- **Paper primaries only**: the same print, then the paper's dyes alone, before the gloss.
- **Full paper profile**, the default: each channel through the paper's characteristic curve, then its dyes.
  No gloss: the curve's toe takes the highlights to the paper white.

The papers are Kodak Endura Premier, Portra Endura, Supra Endura, Ultra Endura, Ektacolor Edge, Fujicolor
Crystal Archive Type II, and the print films Vision 2383 and Vision Premier 2393: every printing stock spektrafilm
has a profile for, as of its `3bb2c2d`, and a generic paper, which is none of them. The list puts the generic
paper first, then the others by brand then name, the order of the enum's declaration, while the values keep their
numbers, under two section titles: *Negative paper* above the generic paper, *Print film* above the two Vision
films. The black and white negative's list has its none and MULTIGRADE papers under *Negative paper*, the slide's
its none and both Cibachromes under *Positive paper*. A title is a row of the combobox
(`dt_bauhaus_combobox_insert_section()`, inserted before the entry of a value), which is never selected and does
not count in its indexes, so those two lists fall back to none by value, not by index. `DT_PRINT_PAPER_NONE` stays
in the enum without a description, as the identity the print without a paper takes, so the paper list does not
offer it. Every entry of negadoctor's and dodge and burn's lists starts with a capital.
`legacy_params()` gives older edits `print` none: v1 and v2 params, and version 3 blobs without `paper` and
`print`, the one other size version 3 has had on master.

**The dyes.** A paper's three dyes each absorb some of the others' light, and their densities add in each
wavelength, so a 3 × 3 on the channel densities follows them: the print is `10^−(M · D)` in Rec. 2020 primaries,
white at D50, then converted to the working RGB (`_paper_to_work()`). The rows of `M` sum to 1, so a neutral
keeps its density. `tools/derive_negadoctor_paper_matrices.py` fits each `M` to the spectral print of the dyes
under D50 in CIEDE2000, NegPy's data, and spektrafilm's own for Ultra Endura and Ektacolor Edge, which NegPy does
not have; read from spektrafilm, Portra Endura gives NegPy's matrix to 1e-4. The fit's errors are in the comment
above `_paper_density` (`src/iop/negadoctor/film.c`): 0.75 to 1.12 mean, but 3.17 for Ultra Endura, whose spectral grey drifts with its density
when its dyes keep one ratio, to C* 7.1 at 2 D, against 0.9 for Portra Endura; the model keeps the neutral grey.
Against a spectral print balanced to neutral at every density (a diagnostic, not the script's reference) Ultra
Endura is 1.44 mean, 3.85 at the 95th percentile, and its matrix moves by 0.013 at most. In
paper primaries only, the dyes act on the channel densities of the none print, floored at 2^−24 (7.2 D).

**The generic paper** takes the mean of the six papers' matrices (Portra's dyes counted twice, as Supra Endura's
too; the print films left out) and takes out of each dye, each column of `M`, its smallest density, its neutral
part, then scales the rows back to sum to 1, by `k = 0.806`. A density added to the three channels alike only
darkens, so each dye shows the mean's chromaticities: those of the mean's dye at `1 / k` its density, within
2e-16 in xy; compared at the same density, CIELAB hues differ by 0.8° at 0.3 D, 2.8° at 1 D and 7.5° at 2 D. Each
dye reaches the edge of Rec. 2020, one channel at density 0, and taking more out would make it negative. Of the
two-dye colors, the blue reaches it too, the cyan and the magenta having their 0 in the same channel, the blue;
the red and the green keep a neutral part, 0.14 and 0.30 D per D of each dye: for them, the yellow would need its
0 in the blue channel as well, which its hue does not allow, so no 3 × 3 with these hues does better. `det M` goes from 0.371
for the mean to 0.571. The blue channel is the yellow dye alone: the cyan's and magenta's absorption of blue was
all neutral. At density 1 the dyes' chroma is 66 / 91 / 87 for cyan / magenta / yellow, against 57 / 72 / 75 for
the mean and 96 / 118 / 97 for the identity. Its curve is the mean of the six papers' neutral curves, each at the
same log exposure from its mid grey. Both scripts compute it.

**The curve.** `tools/derive_negadoctor_paper_curves.py` computes the visual density of a neutral against log
exposure from spektrafilm's layer curves and dyes, the layers balanced so that the mid grey prints neutral, and
fits three normal CDFs within 0.001 D rms; Ektacolor Edge's needs two, and the fit leaves the third a constant of
0.001 D. The generic paper's mean curve has D max 2.41, an exposure range of 0.98 and a slope of 3.02 at the
grey, fitted within 0.0007 D rms. The log exposure is
`x = grade · K · (D − D_grey) − grade / 4 · log10(exposure / E_0) + (1 − grade / 4) · x_white`, `K = 2.046 / 4`,
`D_grey` the corrected density the defaults print at mid grey without a paper, `E_0` the default exposure, and
`x_white` the log exposure at which the paper prints 90 %, found per paper by bisection in `dt_iop_negadoctor_data_from_params()`.
The grade turns the contrast about the white, as without a paper, and the exposure moves the film's densities
before the grade. At grade 4 this is the formula about the mid grey it replaced, which turned about the grey:
measured with `ansel-cli` on Merlin 0021 (Crystal Archive), grade 4 renders bit for bit as before, and pixels
that print at 0.90 at grade 4 print 0.896 / 0.887 at grades 3 / 6, against 0.747 / 0.992 about the grey.

**The black.** On a full paper profile the paper black is a veil, `(print + black) / (1 + black)`: 0 leaves the
paper's own D max, below 0 goes toward the screen's black. Its picker sets the veil that takes the paper's D max
to 0, whatever the area (see "Black, then exposure, then grade" above); its slider defaults to 0 there and to 0.0755 otherwise. In the other two
modes the black is the none print's; switching modes keeps every slider, so the wand is the way to set them again.

**The wand on a paper** aims at luminances, all three channels through curve, dyes and veil:
`Y = Σ dt_iop_negadoctor_rec2020_to_xyz_d50[1][c] · print[c]`, the white at 0.90 and the grey, clearer by `_grey_shift()`
(above), at 0.18. An inner bisection finds the exposure that prints the white at 0.90 for
a grade, an outer one the grade that prints the grey at 0.18; the white keeps its aim when the grade clamps.
Aiming each channel on its own, as the none wand does, left the white below 0.90 once the dyes mixed the
channels: measured in the GUI on Merlin 0021, the forehead went from L* 90 to 95, and every run printed Y
0.900 / 0.180. In the other two modes the wand is none's.

**The saturation.** On a paper it scales the channel densities about the neutral's after the curve, before
the dyes. Measured against spektrafilm's own print of each layer through its own curve and dyes, on 4000 channel
log exposures up to 0.4 off the neutral's, the saturation closest in CIEDE2000 is 0 within 0.02 for the six first
papers (mean ΔE 0.9 to 2.4; at +50 % on Crystal Archive 4.7), and the chroma ratio of the model to it is 0.96 to
1.00: the wand sets 0. Measured again for all eight with a rewritten script (4000 samples from levels −0.6 to 0.6):
the six within 0.02 again, Ektacolor Edge +0.002, Ultra Endura −0.04, which takes its mean from 2.86 to 2.83;
mean ΔE at 0 is 1.1 to 2.9 with that sampling. The generic paper has no spectral print to measure against:
its wand sets 0 as well, which prints it as defined. In paper primaries only, the dyes divide the channels' density differences about the neutral by
`sqrt(det M)` on average over their directions (the neutral is an eigenvector of eigenvalue 1, so the other two
multiply to `det M`, 0.32 to 0.40, and 0.57 for the generic paper): the wand sets `1 / sqrt(det M) − 1`, +58.7 %
for Crystal Archive to +77.5 % for Ultra Endura (Ektacolor Edge +63.8 %), and +32.3 % for the generic paper. On Merlin 0021 at grade 4, median C* 16.8 for none, 9.5 for primaries at 0, 15.1 at +58.7 %.
spektrafilm's neutrals far from the mid grey carry a tint, up to 6.9 ΔE on Crystal Archive, where the model's
stay neutral.

**Checks.** Paper primaries only matches a Python replay of none, then `M`, then the gloss, to 3e-6, and its
neutrals stay within 5e-4 of none's. CPU and OpenCL (rusticl on llvmpipe) differ by at most 5.8e-4 in each mode,
as much as without a paper. On a full paper profile, Ultra Endura, Ektacolor Edge and the generic paper differ by
9.3e-4, 7.6e-4 and 6.2e-4; in paper primaries only, Ultra Endura and the generic paper by 1.8e-3 and 1.9e-3, both
at the same pixel of Merlin 0021, mean error 9e-8. No NaN in either mode. The generic paper leaves the other
papers' renders bit for bit as they were (Endura Premier, full profile).

### A black and white negative printed on Ilford MULTIGRADE

*On top of `51185caa90`, 2026-12-07.*

In v2 on a black and white negative, *print on* (`g->bw_paper`, the `paper` param) offers none, Ilford
MULTIGRADE FB Classic and Ilford MULTIGRADE RC Deluxe (the 2020 emulsion), `DT_PRINT_PAPER_ILFORD_MULTIGRADE_*`
12 and 13, which have no description in the enum, so the color papers' list does not offer them. Any other value
prints without a paper, as before: an older black and white edit holds Endura Premier, the default, and keeps its
look. `dt_iop_negadoctor_multigrade()` says which paper; the print is then `dt_iop_negadoctor_paper_print()`'s, its dyes the identity and no layer
matrix, so the three channels print alike and the toning of `wb_high` stays.
`src/iop/negadoctor/multigrade.c` holds the papers.

**The model.** Ilford describes MULTIGRADE ("Contrast control for ILFORD MULTIGRADE", 2010) as three emulsions of
one contrast and one speed to blue light, sensitised to green in different amounts: blue light exposes them
together and prints hard, green light exposes them in turn and prints soft, and the filter sets the mix. Through
filter F, emulsion i gets the light `b_F + k_i g_F`, and the paper prints, over its base,
`D(x; F) = Σ_i A_i · (1 + erf((x + log10(b_F + k_i g_F) − m) · s)) / 2`. At one filter that is three normal CDFs
of the log exposure, centred at `m − log10(b_F + k_i g_F)`: the other papers' form, so `dt_iop_negadoctor_paper_curve_density()`
and the kernel print it unchanged, and only `_paper_at_grade()` fills the curve.

**The fit.** `tools/derive_negadoctor_multigrade.py` fits `A_i`, `k_i` (`k_0 = 1`), `m`, `s`, the base and the
blue and green light of filters 00 to 5 to Ilford's curves, kept in `tools/negadoctor_multigrade_curves.json`: FB
Classic's data sheet of October 2013, whose curves are vector paths read from the PDF's drawing; RC Deluxe's of
October 2020, page 3, whose curves are lossless images read from their pixels at 1/129 log exposure and 1/134 D.
Residuals: FB Classic 0.024 D rms, 0.079 D at most on filter 00's shoulder; RC Deluxe 0.019 D rms, 0.11 D at most
on filter 3's toe. The curves of the different filters cross near the speed point, so their order in the toe is the reverse of
their order in the shoulder: that is Ilford's chart, not a reading error.

**The grade is the filter.** On these papers the grade param holds the filter's number + 2
(`DT_NEGADOCTOR_MULTIGRADE_GRADE_000` 0, filter 00 at 1, to `_GRADE_5` 7), so grade 4 stays filter 2, the paper's
normal grade, and a change of paper keeps the print near its contrast. The print's grade slider and the shapes'
split grade show the filters' numbers: offset `DT_NEGADOCTOR_MULTIGRADE_SHOWN` (−2), hard range 0 to 7, and
`dt_negadoctor_multigrade_filter_text()`, which writes 000 for −2 and 00 for −1, as the slider's text
(`dt_bauhaus_slider_set_text_func()`, which a slider calls in place of its format); typed, 000 is −2 and 00 is
−1. Without a MULTIGRADE paper the sliders go back to grades, 1 to 20, and the module reads a grade below 1, left
by a MULTIGRADE paper, as 1: the params' range starts at 0 for filter 000 alone. Between two filters,
`dt_negadoctor_multigrade_light()` mixes their blue and green light linearly, as a half grade or a colour head
gives; beyond 000 or 5 it keeps that filter's light.

**Filter 000** is not Ilford's: filter 00's blue with the most green at which the paper still prints 90 % of its
density range 2 log exposure past its toe (0.04 D), its green 2.10 times filter 00's on FB Classic and 4.31 times
on RC Deluxe. Both papers' range is then 2.00 log exposure, against 1.69 and 1.45 at 00. More green buys little:
the emulsion only blue light exposes falls behind, and the black turns grey (1.38 D 2 log exposure past the toe on
FB Classic at 10 times filter 00's green, 1.31 on RC Deluxe), as with an LED head lit green alone.
The range filter 000 gains is a shelf, not a softer paper: the two emulsions green light exposes are black before
the third starts, and the curve flattens between them. Measured on the model's curve, between the toe and 90 % of
D max, its least gradient over its mean gradient is, on FB Classic, 61 % at filter 0, 33 % at 00 (already a dip,
where the fit misses Ilford's curve most), 13 % at 1.5 times filter 00's green and 5 % at 000, at 1.38 D; on RC
Deluxe 55 %, 48 %, 31 % and 2 %, at 1.31 D. Its steepest gradient stays 1.79 on FB Classic and 1.83 on RC Deluxe
from 00 to 000: the mid tones do not soften. On the Stouffer T2115 on FB Classic (0.15 D a step), the dark greys
print flat at 000. A grade between 000 and 00 mixes their light, and its shelf lies between theirs. Filter 000 is
kept for those grades.
Ilford's curves do not pin filter 000's light: they do not tell how much blue filter 00 lets through. A refit of
RC Deluxe of the same residuals, 0.019 D rms, gave filter 00 almost no blue, and so no softer light;
`tools/derive_negadoctor_multigrade.py` then says so and repeats filter 00. The table keeps the fit whose filter 00
lets through 0.24 blue for 3.07 green. Where filter 000 exists, its range came out at 2.00 log exposure in each fit
tried.

The fitted log exposure ranges, as ISO 6846 measures them, from 0.04 above the base to 90 % of the density range,
against the ISO R Ilford gives:

| filter | 000 | 00 | 0 | 1 | 2 | 3 | 4 | 5 |
|---|---|---|---|---|---|---|---|---|
| FB Classic, R fitted (Ilford's ISO R) | 2.00 (none) | 1.69 (170) | 1.38 (140) | 1.10 (110) | 0.90 (95) | 0.75 (80) | 0.59 (60) | 0.57 (50) |
| RC Deluxe, R fitted (Ilford's ISO R) | 2.00 (none) | 1.45 (160) | 1.27 (130) | 1.01 (110) | 0.81 (90) | 0.72 (70) | 0.59 (60) | 0.52 (50) |

**The film's densities.** The filter gives the contrast. `paper_contrast` is `DT_PRINT_REFERENCE_D_MAX`, 2.046,
which undoes v2's scale (above), and `paper_grade` is 4, so one EV of print exposure is 0.30 log exposure: one
density of the film, its layer contrast `wb_high[1]` included, prints as one log exposure, as under an enlarger,
whatever its D max. On the other papers and without one, the corrected density is the film's over 2.046, and the
grade sets the contrast. Until `5d562f394f`, `paper_contrast` was `D_max / wb_high[1]`, which undid the layer
contrast too, while the grey stayed anchored at a corrected density, so the print moved with D max (measured
above).
A negative of a longer density range than the softest filter's, 000, has no filter soft enough: on a black and
white IT8 whose white is 2.72 D over the base (a slide target read as a negative), the
wand set filter 1.8 at −3.9 EV (before filter 000 existed), the white at 90 % and the grey at 18 %, and the patches more than about 1 D
clearer than the white print black. The print exposure ranges from −5 to +5 EV, in every mode, for such negatives
on a paper: this one needed −3.9.

**The white stays.** Each filter's log exposure moves by the gap between its white and filter 2's,
`paper_white_gap`: the white a filter prints at 90 % prints there through every filter, as the grade turns the
other papers' print about their white, and the exposure picker, which bisects the white's luminance through
`_paper_at_grade()`, finds it there.
Without it, changing the filter moved the white by up to 0.45 log exposure (1.5 EV) between 00 and 5, the print
lightened as the filter hardened, and the wand, which bisects the grade with the white held, ran to its highest
grade.

**Split grade** on these papers uses their own three emulsions (see *Dodge and burn*). On the GPU, `paper` is 2,
and `emulsion[0]` carries the three green shares.

**Checks.** With `ansel-cli` on a black and white IT8 (v2), CPU and OpenCL differ by at most 6.1e-4 on FB Classic
at filters 00, 2 and 5 and 8.1e-4 on RC Deluxe at filter 2, against 0.020 without a paper; no OpenCL error. On
the Stouffer T2115 (a scanned DNG, on top of `51185caa90`, 2026-12-07), at most 4.8e-6 at filters 000, 00, 2.4
and 5. On FB
Classic the white patch prints at 251 (8 bits) through filters 00, 2 and 5, and a mid patch at 85, 62 and 30. At grade 2.59 before the white was
held and the densities unscaled, pixels more than 80 levels from their 5 × 5 median lie only on edges and text, and the noise inside a patch grows with the step
between patches, by the paper's contrast: none 2.4 for a 30-level step, FB Classic 3.9 for 81.

### A digital image printed on a paper

*On top of `5d562f394f`, 2026-12-09.*

The film stock *Digital image (virtual negative)* prints a digital image as the color negative it would have made,
then exactly as a color negative: its paper, curve, dyes, pickers and dodge and burn. Each linear value `E` of the
working RGB becomes the scan `10^-0.75 · (E / 0.18)^-0.615` over a base of 1: a negative on Cineon's aims, of gamma
0.615 (0.43 D between the mid grey and the diffuse white at 90 %), its mid grey 0.75 D above the base (codes 470
and 95). `dt_iop_negadoctor_data_from_params()` sets the power and the gain, `input_power` and `input_gain`, which are 1 on a film,
and forces `Dmin` to 1. The controls of a real film are hidden, and what they hold has no effect: the film base
(`Dmin`, forced to 1), the layer calibration (`dt_iop_negadoctor_layer_contrast()` gives 1 for the three layers, whatever
`wb_high` holds) and the version list, as the digital image is printed by v2 alone: choosing it on v1 switches to
v2 as the version list would, so D max and v1's controls go too. `dt_iop_negadoctor_scan_value()` gives the scan of a value to `process()`, the
pickers and, as `pow`, the kernel; it is `fmaxf(v, THRESHOLD)` itself on a film, so a film's density is the
expression it was. The virtual negative is densest where the image is lightest: `_picked_clearest()` and
`_picked_densest()` swap the picked minima and maxima, and `toggle_stock_controls()` swaps the extremes the
exposure, D max and offset pickers mark, and `gui_changed()` the auto print's, as on a slide. The black and paper black pickers find their pixel through
the channel scale, whose gain carries the power. No spectrum: the paper's exposure is three channel densities, and
the channels of the working RGB print its three layers as a scan's would.

The preset *digital image on a color paper* is the color negative's on Kodak Endura Premier, at grade 3.54 and
exposure 1.119: found by bisection with `ansel-cli` so that a linear 0.18 prints at L\* 49.6 and 0.907 at
L\* 96.2, the Cineon aims, as the print wand sets them from that white.

**Measured** with `ansel-cli` on a synthetic float TIFF (a grey ramp of 1/3 EV steps from −8 to +2.33 EV about
0.18, and 24 colors at L\* 42–81, C\* 16–80), exported to linear Rec. 2020 against the same export with negadoctor
off. Ansel reads a float TIFF without a profile as sRGB-encoded: the chart was encoded so that it decodes to its
values.
- With the preset, the ramp prints at L\* 3.6 (the paper's black) up to −4.7 EV, 9.8 at −2, 31.7 at −0.67, 49.6 at
  0, 68.5 at +0.67 and 93.5 at +2, against 25.3, 40.1, 49.5, 60.4 and 88.0 without a print: the paper's S curve
  and its 6 EV of latitude. Every grey prints with a\* and b\* at 0.0.
- The colors keep their chroma on average (ratio 0.98) and turn by 9.4° on average, up to 20°: blues and
  yellow-greens toward cyan and green, by 11–20°, oranges toward yellow, by 14–16°; the light colors lose chroma
  in the paper's toe. This is the paper, its curve per layer and its dyes, not a spectral simulation of a film.
- With the color negative preset's grade 4 and exposure 0.9245, the mid grey prints at L\* 28.5.
- OpenCL on a GTX 1060 and the CPU differ by at most 1.8e-7.
- With layer contrasts of 1.3 / 1 / 0.8 left in the params, the digital image renders bit for bit as with 1; the
  same contrasts on a color negative move its print by up to 0.36.

A film's print was not measured against a build without this change: it is the same expression by construction.
The pickers were not run in the GUI.

## How far a scan reads densities, measured on a step wedge

*Measured on top of `908083de2b`, 2026-11-18 and 2026-11-19: three shots of the same wedge, the last with
a mask around it.*

The D min, D max and black point pickers take densities from the scan, so they are only as good as the
chain that made it. That chain (a Nikon Z6 over an LED backlight, with an input profile built for that
light) was measured on a Stouffer T2115, a 21-step silver wedge from 0.07 to 2.98 D, against the
densities a lab measured on it. Method: `ansel-cli` float exports (`--icc-type LIN_REC2020
--apply-custom-presets false --core`) with the input profile and negadoctor, crop and exposure off; each
step's central 60 % divided by a shot of the bare light at the same pixels (a flat field); density
`−log10` of that ratio against step 1's; slopes fitted through the origin on steps 2–13, against the lab's
densities above step 1.

- **Green and blue read the lab's densities to about 2 %, up to 2.9 D above the base.** Slopes 1.024 and
  1.015 on the masked shot; green within 0.011 D of that slope up to step 20 (2.75 D above step 1), and
  −0.019 D at step 21. The two unmasked shots gave 1.004 / 0.999 and 1.014 / 1.007: shots differ by 1–2 %,
  in part through the rows measured (below).
- **The mask is what makes the dense steps right.** Unmasked, stray light cost −0.03 D at 2.31 D above
  step 1, −0.10 at 2.61 and −0.28 at 2.91; it reached 0.10–0.12 % of step 1's light at step 21, and 56 % of
  the light in the frame came from the wedge's clear numbers and edges, next to the dense steps, not from
  the printed masks the first analysis had blamed without measuring. Masked: 0.005 % at step 21.
- **The exposure module's default black, −0.000244, flattens the dense end.** It removes a constant
  from every pixel before negadoctor, which costs −0.011 D at 1.89 D above step 1, −0.019 at 2.16 and
  −0.060 at 2.91 on one shot, −0.116 at step 21 on another: a constant weighs more where the raw
  signal is smaller. Without it, Ansel's green and the raw agree within 0.005 D. Scans of negatives
  should set that black to 0.
- **Without the flat field**, the unevenness of the light and the vignetting cost up to −0.05 D in the
  middle of the wedge.
- **Near the edges of the slit, the wedge reads denser, in proportion to its density**: +0.01 D at step 2
  and +0.06–0.07 D at steps 14–20, 70–110 px from the centre of a 260 px band, so the slope goes from
  1.024 at the centre to 1.06–1.07 near the edges. The bare light is flat across the slit to 0.001 D, so
  it is the wedge, not the light: most likely the silver scatters light, and a point near an edge has
  fewer lit neighbours to receive it from. Not verified by a separate shot. Measure in the centre of a
  wide slit.
- **Red reads 3.1–4.1 % denser than green on every shot**, slope 1.061 on the masked one, and in the raw
  as much (1.031–1.041 R/G across the shots), so not Ansel. Inside each step the red excess does not
  move with position (+0.000 ± 0.001 D per 1000 px, against −0.016 to −0.020 from one step to the next),
  so it follows density, not light; a linear chain cannot make a neutral absorber denser in one channel,
  so the wedge's silver is denser at 665 nm than at 525 and 455 nm, which a lab sheet giving one density
  per step cannot show. It does not carry over to a colour negative, which holds dyes, not silver, and
  the layer calibration absorbs any per-channel density factor.
- **Step 1 reads 0.066–0.091 D from the bare light**, against 0.07 on the lab sheet. Not explained.

What this does not establish: the wedge is neutral silver, so it shows that the chain measures light
correctly in each channel, not that the camera's channels see a negative's dyes as a densitometer's
Status M filters do. D max values published in Status M, or Cineon's limits, therefore do not land
exactly on what the picker reads. Manufacturers publish curves, not a D max per stock, and Cineon's
figures are encoding limits: 1.856 D above the base (code 1023 − 95) and 2.046 D with the base, the
default of `D_max`, while the D max picker measures above the base. The only list of D max values that
holds is one measured on one's own chain, roll by roll, which a preset of the module already keeps with
D min and the layer calibration.

## A colour slide, shown without inversion

*Found on top of `9d3c1731cd`, 2026-12-04.*

The film stock `DT_FILMSTOCK_SLIDE` shows the light through the slide instead of printing it:
`exposure / (1 − black) · (10^(2.046 · corrected) − black)`, where `corrected` is the density
`_corrected_density()` already gives a negative, at the scale `dt_iop_negadoctor_print_density_scale()` = 2.046 that
`dt_iop_negadoctor_data_from_params()` folds into `wb_high` and the offset (above). The film's D max
has no part in it: a channel shows `T / Dmin` raised to its layer contrast and multiplied by `10^(black point · 2.046)`.
`Dmin` is therefore the light the slide is read from, the bare light through an empty part of the holder, and
not a film base: on a slide, *on top of `e580837db2`*, its section and sliders are named **color of the bare
light** and **bare light red / green / blue**.
The black points become the densities shown at white. The black is a veil taken off the light, keeping the
white. There is no D max. The print wand sets the veil, the exposure and the contrast (below). The paper grade is a contrast: `gamma / DT_SLIDE_GRADE`
(4, the papers' normal grade, so a film stock switched from a negative keeps its contrast) raises the light to
its power, which scales the densities about the white. The slider shows it divided by 4. The OpenCL kernel
takes the slide unchanged: `process_cl()` passes it the coefficients and the sign folded into
`exposure` and `black`.

Most of the wands carry over without a line changed. The single neutral and the neutral pair set the same
corrected density in every channel, which is neutral in either direction. The black point picker looks for
the pixel transparent in all three channels, which is the white of a slide. Only the veil and exposure wands
have a slide branch. The veil's picker compares the channels on the opposite scale, so that it finds the
pixel the slide shows dark. The exposure picker reads the brightest point instead of the densest.

**The print wand on a slide shown without a print.** *On top of `5d562f394f`, 2026-12-09.*
The wand sets the veil first, as its own picker sets it in that picker's area (`_slide_veil()`, which the veil
picker calls too). Then it sets the exposure and the contrast with the aims of the Cibachrome wand (below), in
`_auto_print_without_paper()`, as a negative's ("Black, then exposure, then grade" above). The white is the brightest point of the area, each channel's clearest value,
shown at 90 %. The grey is `DT_SLIDE_GREY_ABOVE_WHITE` = 0.75 D denser in each channel, shown at 18 %. Both aims
are taken before the roll-off, in the channel that shows the white lightest through the film's dyes. The slide
shows `(exposure · u)^contrast`, `u = (10^corrected − veil) / (1 − veil)`, then `10^-(M · D)`. Because the rows of
`M` sum to 1, a channel shows `log10 = contrast · (log10(exposure) − e)`, where `e` is `-log10(u)` taken through
`M`. The white and the grey thus give two equations, linear in contrast and in `contrast · log10(exposure)`, which
are solved as a negative's wand without a paper solves them. The saturation goes to 0.

Replayed in Python against `process()`'s pixel path, with Velvia under the Scanlight and without a film, roll-off
at 100 % and 90 %, three white/dark pairs (white 0.2–0.92, darkest 0.0004–0.02): the white shows at 0.9000 and
the grey at 0.1800 in the deciding channel. The contrast found lies between 0.907 and 0.937 from a starting
contrast of 1: the films put the grey 0.75 D above the white, while 90 % / 18 % is 0.70 D apart.
The measurements in this paragraph were taken in a first version, `_auto_print_slide()`, whose veil aimed for the
root of `NEGADOCTOR_SLIDE_FLOOR` at the contrast of the moment, before the veil was made independent of the
contrast. **The veil then depended on the contrast the slide had before the click.** From a contrast of 1, the slide preset's, a second click moves the
contrast by 0.001–0.003 and the exposure by less than 0.001 EV. From a contrast of 3, the floor's root, 0.1, is
above the darkest point's light: the veil goes to −0.10 to −0.11 and the darkest point shows at 0.064–0.092, a
grey; a second click moves the contrast by 0.28–0.68. From 0.25, the veil takes all the light of the darkest point,
which shows at 0.

Measured with `ansel-cli` on a synthetic float TIFF of known transmittances, rendered to linear Rec. 2020:
against the identity setting, a red layer contrast of 2 squares the red (0.21404 → 0.04581). A green black
point of 0.3 D multiplies the green by 10^0.3. A veil of 1 % gives (T − 0.01) / 0.99. A D min of 0.5
doubles the light, clipped at 1 by the gloss at 100 %. An exposure of 0.5 halves it. OpenCL matches the
CPU within 1.2e-7. Two negative settings, with and without a paper, render bit for bit as before the slide
existed.

What a narrow-band scan of a slide needs, simulated on top of `9d3c1731cd`, 2026-12-04, with spektrafilm's
spectral dye densities (`channel_density`, CC BY-SA 4.0) for Provia 100F, Velvia 100, Ektachrome 100 and
Kodachrome 64. Method: 3000 dye mixes up to 2 D around each film's D50 neutral. The colour each mix shows
under D50, with its base as the white, is compared in CIEDE2000 with what slide mode shows from the
densities that Gaussian LEDs of 25 nm FWHM read, taken as linear Rec. 2020. Results are mean / 95th
percentile:

| scan read as | Provia | Velvia | Ektachrome | Kodachrome |
|---|---|---|---|---|
| Rec. 2020 primaries, LEDs at 665 / 525 / 455 nm | 6.1 / 10.5 | 8.2 / 12.8 | 7.7 / 12.0 | 7.2 / 10.7 |
| plus the best per-channel gains (the layer calibration) | 6.0 / 10.5 | 5.9 / 10.7 | 6.3 / 11.6 | 6.6 / 10.3 |
| plus the film's own 3 × 3 in density | 0.7 / 1.6 | 1.3 / 2.9 | 1.0 / 2.2 | 1.2 / 2.7 |
| plus the mean of the four 3 × 3 (mean only) | 1.7 | 3.4 | 2.6 | 4.3 |

The layer calibration cannot correct a narrow-band slide scan; a 3 × 3 per film can. The red row takes
0.3–0.4 of the green density in every film, because the eye's red sees the magenta's tail, which a 665 nm
LED misses. A matrix does not carry from one film to another: Kodachrome's dyes are the furthest from the
rest. With the red LED at 630 nm instead, each film's own matrix still reaches 0.7–1.3, but the matrices
change, so they must be fitted to the LEDs actually used. A scan under white light does not need these
matrices: the camera's input profile already sees the dyes as colours.

*On top of `9d3c1731cd`, 2026-12-04.* The four films' matrices are in `_film_shown` (in `_paper_density` until
`e580837db2`; in `src/iop/negadoctor/film.c` since 2026-12-07, below), fitted by `tools/derive_negadoctor_slide_matrices.py` for those LEDs. Each row sums to 1 and the
matrix acts on the densities the neutral wand balances, which make the film's D50 neutral read equal densities in
the three channels. Equal densities therefore stay neutral and the neutral wands keep their meaning. With that
constraint the fit loses almost nothing: on a second draw, Provia 0.74 / 1.75, Velvia 1.36 / 3.14, Ektachrome 1.08
/ 2.50 and Kodachrome 1.26 / 3.09, against 5.9–6.6 / 10.4–11.7 balanced without one.

*On top of `e580837db2`, 2026-12-04.* A slide's film is the trailing `film` field,
`dt_slide_film_t`, which the **film** list under the film stock writes; only a slide shows it. A slide
also prints on a paper (below), and the film is needed for that too, so the two are separate lists. Until
`e580837db2` the film was values 10 to 13 of the `paper` field, in one list with the print, because a new trailing
field gives version 3 a third size, which `legacy_params()` cannot tell from the other two: it is not given the
blob's size. Version 3 had not shipped, so the blobs with the paper and the print but not the film are read as
the version 3 from before the paper: they lose their paper and print. On the slide the film's matrix takes the
place of the paper's dyes alone (`d->dyes`), after the contrast. The exposure picker aims the brightest channel shown
through them at 90 %, before the roll-off, as the print wand aims its white. Because the rows sum to 1, the exposure scales all three channels alike.

Measured with `ansel-cli` on the synthetic TIFF, CPU and OpenCL:
- contrast 1 renders bit for bit as the slide did before it had a contrast;
- contrast 2 squares the light, within 1.2e-7;
- Provia, and Kodachrome at contrast 2, match `10^-(M · D)` computed from the contrast 1 render within 1.3e-7
  (2.1e-7 on OpenCL);
- a colour negative whose paper field holds a slide film prints bit for bit as without a paper;
- the two negative settings still render bit for bit as before the slide existed.

### The light source

*On top of `51185caa90`, 2026-12-05.* The film's matrices hold for one set of LEDs only, so a slide also names
the light it is scanned under: the `lightsource` field, `dt_scan_lightsource_t`, before `film`. It takes five
values: white light (the default), the Scanlight, CineStill's CS-LITE+, Cute New Design's RGB lights and, since
2026-12-27 (on top of `4753c5a2c1`), Tone Photographic's toneScan RGB System.
`_film_shown` and `_film_print` are indexed `[lightsource][film]`. `dt_slide_film_known()`, which `_slide_film()`
calls, gives no film under white light, because the camera's input profile already sees the dyes as colours; it
also gives none for a light or a film this build does not know. A version 3 blob with the film but not the light
has a fourth size, which `legacy_params()` cannot tell from the others either. It loses its paper, its print and
its film.

`src/iop/negadoctor/film.c` and `film.h` hold what negadoctor knows of the slide films and of the papers, as a
small library: the `film`, `lightsource` and `paper` enums of the params, the two film matrix tables with
`dt_slide_film_shown()` and `dt_slide_film_print()`, which give the identity where the film is not known,
the slide's grey above its white, the papers' dyes, `_paper_density`, with `dt_print_paper_dyes()`, which
gives the identity for none, a MULTIGRADE paper and a paper this build does not know, their characteristic
curves, `_paper_curve`, with `dt_print_paper_curve()`, which gives the flat curve at 0 D for the same, and the
constants of how a paper is exposed at a grade: `DT_PRINT_LOG_EXPOSURE_PER_GRADE`, its grey density,
exposure, white and speed point, the black without a paper, `DT_SLIDE_GRADE` and
`DT_CIBACHROME_MASK`. `NEGADOCTOR_SLIDE_FLOOR`, the light the veil leaves a slide's darkest point, `NEGADOCTOR_PAPER_FLOOR`, the
saturation's bound, and `dt_iop_negadoctor_rec2020_to_xyz_d50` stay in `negadoctor.c`: they describe no film and no paper. The
library's names do not name the module: `dt_slide_film_*`, `dt_scan_lightsource_*`, `dt_print_paper_*`, `DT_PRINT_*`,
`DT_SLIDE_*` and `DT_CIBACHROME_MASK`; `dt_film_*` is taken, by the film rolls of `src/common/film.h`. The
MULTIGRADE curves, which the filter changes, stay in `multigrade.c`, and `dt_iop_negadoctor_paper_curve_density()` and
`_paper_log_exposure()` in `negadoctor.c`: they read whichever curve `d` holds, a paper's or a MULTIGRADE filter's, and the first runs per pixel.
The introspection scanner follows the header's include, so the enums keep their lists. The film tables moved on
top of `51185caa90`, 2026-12-07: `ansel-cli` exports of the Velvia IT8, shown under the Scanlight with Velvia and
under the CS-LITE+ with Kodachrome, shown under white light with a film set, and printed on both Cibachromes with
three films, are identical before and after (`oiiotool --diff`, CPU). The curves moved the same day: CPU exports of
a colour negative on Endura Premier, Ektacolor Edge, the generic paper, Vision Premier 2393 and
Crystal Archive with its primaries only, of a slide on both Cibachromes and of a black and white negative on both
MULTIGRADE papers are identical before and after too. The dyes moved last: the same exports, with Ultra Endura and
the generic paper on their primaries only and a slide shown with Kodachrome under the CS-LITE+ added, are
identical to those before the film tables moved, and so are they once the constants had moved too.

What each light is, as far as published:

| light | R / G / B peaks, nm | widths, nm | source |
|---|---|---|---|
| Scanlight, v4 and big (jackw01) | 665 / 525 / 455 | 25, assumed | the project's pages; its BOM names Honglitronic HL-AS-2835D15FC, Tongjia TJ-S2835UG5W8TLC2G and TJ-S2835UG5W8TLC6B, whose data sheets were not found |
| CineStill CS-LITE+ SpectraColor | 626 / 538 / 460 | 25 / 27 / 27 | read from a spectrometer plot of its "50000K" setting, published by a user (0.5 nm a pixel); CineStill publishes none |
| Cute New Design RGB Pro and RGB Light Air | 650 / 540 / 450 | 25, assumed | the maker's pages, ±2 nm |
| toneScan RGB System (Tone Photographic) | 660 / 530 / 448 | 25, assumed | the maker's page, which gives no width |

The CS-LITE+ plot shows three narrow peaks, despite its "multispectral" description. The blue trails toward
480–500 nm, and the trough at 510 nm stays at 4 % of the blue peak. Neither is modelled. Valoi's lights, the
Skier Sunray, Negative Supply's and Kaiser's panels are white light. The toneScan has a white panel too: a slide
shot under it is scanned under white light.

**How much a matrix carries from one light to another**, measured with `derive_negadoctor_slide_matrices.py`'s
own `fit()`, `check()`, `fit_print()` and `check_print()`. Each light's films were fitted on draw 1 and checked
on draw 2, against the scan under another light. Shown, CIEDE2000 mean over the four films:

| scanned under | no matrix | its own | the Scanlight's | the CS-LITE+'s | Cute New's | the toneScan's |
|---|---|---|---|---|---|---|
| Scanlight | 5.9–6.6 | 0.74–1.36 | | 1.85–2.24 | 1.46–1.75 | 0.93–1.46 |
| CS-LITE+ | 4.2–5.3 | 0.73–1.33 | 1.63–2.26 | | 1.08–1.60 | 1.42–1.79 |
| Cute New | 5.2–6.4 | 0.76–1.41 | 1.49–2.03 | 1.28–1.78 | | 1.08–1.56 |
| toneScan | 5.8–6.5 | 0.76–1.37 | 0.96–1.53 | 1.61–1.91 | 1.12–1.48 | |

Next, the Scanlight's matrices were kept while one parameter of the light moved, against matrices refitted to the
moved light. The CIEDE2000 mean they add:

| moved | added |
|---|---|
| red to 645, 655 or 675 nm | 0.00–0.08 |
| red to 635 nm | 0.07–0.22 |
| all widths to 15 or 35 nm | 0.07–0.19 |
| blue to 445 or 465 nm | 0.03–0.32 |
| green to 535 nm | 0.20–0.52 |
| green to 515 nm | 0.52–0.95 |

The green's peak moves the matrices the most and the red's the least. Earlier in this work it was guessed that
the red mattered most, since it is the LED that misses the magenta's tail; the measurement says otherwise. The
light list's tooltip therefore says to choose, for another RGB light, the one whose green is closest. The
toneScan's widths, which its maker does not give, matter as little: LEDs 15 or 35 nm wide add 0.03–0.12 to its
matrices' mean.

The print, rms density of the paper's worst layer against `check_print()`'s target:

| scanned under | no P | its own | the Scanlight's | the CS-LITE+'s | Cute New's | the toneScan's |
|---|---|---|---|---|---|---|
| Scanlight | 0.035–0.045 | 0.019–0.036 | | 0.062–0.085 | 0.023–0.035 | 0.016–0.033 |
| CS-LITE+ | 0.035–0.052 | 0.025–0.041 | 0.042–0.062 | | 0.034–0.050 | 0.036–0.059 |
| Cute New | 0.038–0.057 | 0.026–0.045 | 0.045–0.064 | 0.049–0.070 | | 0.036–0.053 |
| toneScan | 0.033–0.046 | 0.022–0.039 | 0.030–0.047 | 0.059–0.082 | 0.021–0.037 | |

In 26 of the 48 cases (two lights and a film), another light's P prints further from the target than no P at all. The worst
case is the CS-LITE+'s P on the Scanlight's scan of Ektachrome, 0.043 D worse. Cute New's P on the Scanlight's
and the toneScan's scans, and the toneScan's on the Scanlight's, are the exceptions: they print closer on every
film. A P is therefore only reliable under its own light. All of this is simulated (spektrafilm's
dyes, Gaussian LEDs); only the Scanlight has been checked on a real IT8 (below).

Measured with `ansel-cli` on a synthetic float TIFF (32 × 32 patches of transmittance `10^-D`, D up to 2.5),
each build reading blobs in its own layout:
- the Scanlight with Velvia or Kodachrome, shown, and with Velvia or Provia printed on either Cibachrome, render
  bit for bit as the same film did before the light existed;
- white light with Velvia set renders bit for bit as no film, shown and printed;
- the slide and print without a film, and a colour negative on Endura, render bit for bit as before;
- a blob with the film but not the light renders as no film, as `legacy_params()` intends;
- on OpenCL, the CS-LITE+ shown and Cute New printed differ from the CPU by 6.0e-7 and 5.2e-7 at most;
- the CS-LITE+'s Velvia differs from the Scanlight's by up to 0.066 (0.011 mean).

### Measured on a scanned IT8

*On top of `9d3c1731cd`, 2026-12-04.* An IT8.7/1 target on Velvia 100 (Wolf Faust, batch N210213, its CGATS giving
L\*a\*b\* under D50 relative to the light, film base included) was scanned with a Nikon Z6 under an RGB LED light,
once with the three LEDs lit and once per LED, merged into a DNG (**File > Merge trichrome shots**; that merge, the
LED correction and the flat field below come from the trichrome and flat field work, applied uncommitted on top for
this test). The bare light was shot the same two ways. Patches were found by Argyll's `scanin` with `it8.cht`. The
merged scan, divided by the bare light, gives channel densities that follow the target's own `D_RED / D_GREEN /
D_BLUE` at r = 0.990–0.993 (slopes 1.01, 0.84, 0.81). The densest grey reads 2.7–2.8 D for 3.3: flare. CIEDE2000
over the 264 colour patches, mean / 95th percentile / max, the three density gains (the neutral) fitted on the 24
greys:

| trichrome scan | colour | greys |
|---|---|---|
| no matrix | 6.99 / 13.33 / 18.8 | 1.90 |
| Velvia matrix | 2.39 / 5.15 / 7.4 | 1.17 |
| Provia matrix | 2.78 / 5.94 / 10.2 | 1.13 |
| free 3 × 3 fitted on all 288 patches (the bound) | 2.14 / 4.75 / 6.5 | 1.69 |

The matrix fitted to the target is close to the simulated Velvia one: rows `0.666 0.315 −0.017`,
`0.096 0.918 −0.029`, `0.005 0.020 0.904`. The simulation therefore holds on real film and LEDs, and what
remains is the model's limit, not the matrix's: the densest saturated patches come out 2 units of chroma
short. A veil does not help: 0.001 of the light brings the densest grey to 0.2 ΔE but raises the colours'
mean. The `ansel-cli` export of the same scan through flat field and slide mode, with exposure 1, white
points and veil 0 and the fitted neutral `wb_high` 0.979 / 0.997 / 0.927, gives 2.40 / 5.18 for Velvia and
6.97 / 13.25 without a matrix: the module reproduces the model.

The neutral pickers of the layer calibration, **darker neutral** on GS1 and **lighter neutral** on GS22, set
`wb_high` to 1.000 / 1.058 / 1.013 in the GUI, as computed offline from the same patches. Exported with white
points and veil 0 and exposure 0 EV, that gives 3.10 / 5.35 / 7.9, greys 2.95, and is 7 % dark (GS0 0.70 in
green against 0.73). At +0.1 EV it gives 2.65, greys 2.75. The 0.25 left against the fitted neutral is the
target's greys, which its CGATS gives warm (b\* up to +5 on the light ones, a\* down to −1.4) and the pickers
make neutral.

The shot with the three LEDs lit, read as the camera's raw colours divided by the bare light's, gives
6.89 / 14.16 with the Velvia matrix: the sensor's crosstalk swamps it. Unmixed by the three single-LED shots
of the bare light (as **File > Apply RGB LED correction** does), it gives 2.56 mean. On three dense magentas
(green above 2.2 D), however, the green comes out at 0, because the leak of red and blue into it is larger than
what is left of it. Those three reach 20–26 ΔE; without them the mean is 2.33. The trichrome scan reads
0.005 there.

White points that bring the clear base to white and neutral move the result away from the CGATS, which keeps
the base's tint. With such a setting (0.045 / 0.065 / 0.104), the Velvia export measured 5.0 against 3.7 with
a lower exposure. Such a setting is a rendering choice, not an error of the mode.

### Printed on Cibachrome, approximate

*On top of `720d6ba9c3`, 2026-12-04; Classic's own dyes and curve figures, and the measurements below, on top of
`e580837db2`, the same day.* A slide can be printed on Ilfochrome Classic (Cibachrome), the positive paper made for
slides. On top of `e580837db2`, the slide's **print on** list chooses it, under the paper's section, next to the
**film** list (above): none, or two entries, the second with a soft toe and shoulder (below). The list writes the
`paper` field, where the print is `DT_PRINT_PAPER_ILFOCHROME_CLASSIC`, value 10, or
`DT_PRINT_PAPER_ILFOCHROME_CLASSIC_SOFT`, value 11 (14 and 15 until then), without a `$DESCRIPTION`, so that
the negative's paper list does not offer them; a slide leaves the `print` field alone. The paper's curve and dyes
are that value in `_paper_curve` and `_paper_density` (`film.c`). `dt_iop_negadoctor_is_paper()` keeps it out of a negative's print, and
leaving the slide puts the default paper back. The print goes through the papers' path, `dt_iop_negadoctor_paper_print()`. The log
exposure is `x_white + contrast · (P · D + log10(exposure))`. Here `D` is the slide's density, unscaled, `P` the
film's matrix to the paper's layers (below), and `x_white` the log exposure at which the paper prints 90 %, so the
slide's white prints at the paper's white. The curve falls with the exposure: its CDFs have negative widths, and
`_paper_log_exposure()` finds which way the curve goes before bisecting. The veil and exposure wands take the
paper's branch, and so does the print wand: `_paper_at_grade()` gives the slide's
log exposure for a contrast and an exposure as it gives a negative's paper for a grade, so the wand's bisections run
unchanged. Its white is the brightest point of its area, each channel's clearest value, taken as a 90 % white, and
its grey the density `DT_SLIDE_GREY_ABOVE_WHITE` = 0.75 above it in each channel: where a normally
exposed slide shows the scene's mid grey, 18 % (below). The Cineon aims a negative's wand takes are densities of a
normally exposed negative, which a slide is not. It sets the veil first, as its picker does, from the paper's D max,
and the saturation to `DT_CIBACHROME_SATURATION` ("The saturation a Cibachrome starts with", below).

**The slide's grey, from the films' data sheets.** *On top of `51185caa90`, 2026-12-07.* The wand first took the
grey at `log10(0.90 / 0.18)` = 0.70 above the white, the density the slide shows at 18 % when it shows its white
at 90 %: the print matched the slide as it is seen, not the scene. The data sheets put the scene's grey 0.71 to
0.78 above its white. ISO 2240 rates a reversal film between the points 0.20 and 2.00 above its minimum density,
with a slope of 1.4 to 1.8 between them, at the exposure halfway between them in log, `H_m`, the speed being
`10 / H_m`. Kodak's Ektachrome 100D sheet marks the 18 % grey card's normal exposure on its curves, 0.03 in log
from that sheet's `H_m`, and the white card 2 1/3 stops (0.70 in log) above it. Taking the grey at `H_m` and the
white 0.70 above, on the curves digitized from the sheets (Status A, the median of the three on the monochrome
plots):

| Film (sheet) | white 90 % | grey 18 % | grey − white | grey − clear film |
|---|---|---|---|---|
| Ektachrome 100D (5294/7294), green (red / blue) | 0.35 | 1.07 | 0.73 (0.74 / 0.66) | 0.84 |
| Ektachrome E100VS (E-163) | 0.27 | 0.98 | 0.71 | 0.82 |
| Ektachrome E100G (E-4024) | 0.28 | 0.99 | 0.71 | 0.84 |
| Provia 100F (RDP III bulletin) | 0.22 | 0.99 | 0.77 | 0.90 |
| Velvia (RVP, AF3-960E) | 0.28 | 1.06 | 0.78 | 0.93 |
| Velvia 50 (RVP 50 bulletin) | 0.29 | 1.06 | 0.77 | 0.92 |
| Kodachrome 64 (E-55) | 0.35 | 1.11 | 0.75 | 0.91 |

The mean is 0.75, within 0.04 of each film; a grey placed a third of a stop off moves the gap by about 0.1, more
than the films differ, so one value serves every film. Velvia 100's and the current E100's sheets were not found:
Velvia 50 and RVP, E100G and E100VS stand for them. The clear film, 0.82 to 0.93 under the grey, is not a 90 %
white, and the tooltip asks for an area without it.

The exposure moves the slide's densities before the contrast, as it moves a negative's before the grade on a
paper, so the contrast turns the print about the white the exposure set. It used to come after the contrast,
`contrast · (P · D) + log10(exposure) + x_white`, which turned the print about the bare light, and the tooltip
asked for the exposure to be set again after each change of contrast. Measured on top of `51185caa90`,
2026-12-07, with `ansel-cli` on the Velvia IT8 (exposure +1 EV, linear Rec. 2020): the pixels that print at
0.907 (luminance) at contrast 1 print at 0.944 / 0.794 at contrasts 0.75 / 1.5 before, +0.06 / −0.19 EV, and
at 0.908 / 0.901 after. At contrast 1, or at an exposure of 0 EV, the print is bit for bit as before, and so is a
slide without a print, whose exposure already came before the contrast, inside its power: there the pixels at
0.890 print at 0.914 / 0.848, as a negative's print without a paper turned about 1 rather than 0.90. In v2 both now
turn about the white ("Black, then exposure, then grade" above). CPU and
OpenCL agree within 1.1e-4.

It is approximate because Ilford publishes Classic's dyes, but not its curve:
- **The dyes are those of Ilford's technical data sheets** of November 1992 for four Classic papers: TDS 300
  (CP H.1M), 302 (CL M.1K), 303 (CP M.1M) and 304 (CP M.44M). Page 3 of each gives the spectral densities of the
  image dyes, normalised to each peak, and the layers' spectral sensitivities. The dyes are the same on the four
  sheets within 0.016; the sensitivities differ only on CP H.1M, the high contrast paper. The figures are drawn as
  vectors, so their curves are read exactly: `pdftocairo -svg` gives each curve's coordinates, calibrated on the
  frame (400 nm, 0) and the major ticks (500, 600 and 700 nm; 0.5 and 1 D, or 1 to 3 log S). The frame's far
  edges then fall at 720 nm and 1.2 D or 4 log S, as drawn. Yellow peaks at 425 nm, magenta at 570 nm and cyan at
  625 nm; the layers' sensitivities peak at 430, 545 and 650 nm. `tools/negadoctor_ilfochrome_classic_dyes.csv`
  has CL M.1K's dyes at 5 nm. `tools/derive_negadoctor_paper_matrices.py --ilfochrome` fits the matrix from them
  as it fits the other papers': 1.77 / 4.11 against 6.73 / 12.07 without it.
- **The curve comes from CL M.1K's three figures,** the medium contrast paper made for slides (TDS 302; CP M.1M
  and CP M.44M give the same): a density range of 2.10, a slope of 1.20 in the midtones and a copy range of 2.00
  log exposure. The sheet does not say between which densities the copy range is measured: it is taken here from
  2 % to 98 % of D max. A logistic cannot meet both the slope and the range: at a slope of 1.20 it spans 3.4 log
  exposure between those points. `tools/derive_negadoctor_paper_curves.py --ilfochrome` builds a curve that is
  linear in the middle with a short toe and shoulder, and fits it within 0.004 D: the fit has a D max of 2.099, a
  copy range of 2.001 and a slope of 1.218. The August 2003 sheet of the DeLuxe papers (TDS 307) gives density
  range, slope and copy range for CLM.1K as 2.05, 1.15 and 2.05, and for CPS.1K, of normal contrast, as 2.0, 1.40
  and 1.8.
- **Its masking layer is a fitted yellow mask,** on top of `e580837db2` ("Cibachrome's masking layer", below); no
  other exchange between its layers is modelled.

**Found wrong.** Until `e580837db2`, this section said that Ilford publishes neither Classic's curve nor its dyes.
The print took instead the dyes and sensitivities of Ilfochrome Micrographic, read off a 1-bit scan of page 15 of
its technical information sheet, and the figures of Classic's films CT.F7 and CC.F7 (TDS 305, August 2003:
density range 2.4, slope 1.3, copy range 2.2; its March 2001 edition gives 2.3, 1.3 and 1.9). Of the dyes, only the
cyan differs much. Classic's peaks at 625 nm and falls to 0.33 at 700 nm, where Micrographic's is still at 0.79.
It also absorbs half as much green: 0.19 against 0.36 at 560 nm. Printed through each set of dyes in
`derive_negadoctor_paper_matrices.py`'s spectral model:
- a cyan of 1.5 D differs by 14.2 CIEDE2000 (hue 234° against 204°);
- a green of cyan and yellow differs by 7.0, the other dyes and pairs by 0.8 to 2.9;
- the script's test draw differs by 2.33 on average, 4.59 at the 95th percentile.

The cyans that turned 22° towards blue in the earlier check came from Micrographic's cyan. The span of a logistic
was wrong too: the text gave 3.8 log exposure for a slope of 1.3 and a D max of 2.4, where it is 3.59.

**The print skips the matrix that shows the film.** That matrix gives the colours the eye sees, not what the
paper's layers read: their sensitivities peak at 430, 545 and 650 nm, close to the LEDs' 455, 525 and 665 nm. Until
`e580837db2` the print therefore took the scan's densities as they are; it now takes them to the paper's layers
through the film's own matrix for the print (*The film in the print*, below). The check used the IT8 slide spectra,
fitted to its CGATS with spektrafilm's Velvia 100 dyes. Each spectrum was exposed under illuminant A through CL
M.1K's sensitivities and printed with its dyes and the curve above, three layer offsets balancing the grey GS9.
Prints driven instead by the LED densities, with per-channel gains, were then compared with that spectral print: -
the LED densities alone, gains fitted on the greys: 1.03 mean, 2.94 at the 95th percentile; - the LED densities
through the Velvia matrix: 4.38 mean.

With Micrographic's data, the same check gave 1.00 / 2.66 and 4.28.

That spectral print, against the slide's CGATS colours (GS9 neutral, the slide's white at L\* 95; medians over
the patches of chroma above 30):
- the greys follow an S curve, and turn red in the shadows: a\* +2.4 to +2.9 below L\* 13;
- reds gain 9 % of chroma; yellows lose 14 %, greens 18 %, magentas 15 % and blues 25 %;
- magentas turn 8.5° towards red, oranges 7° towards red and blues 9° towards cyan; cyans keep their hue.

The `ansel-cli` export of the scanned IT8 in this mode was measured with `scanin`. The settings were the
pickers' neutral (1.000 / 1.058 / 1.013), white points and veil 0, contrast 1 and exposure 0 EV. The neutral
pickers balance densities, so they do not depend on the paper's dyes. `scanin` is given `-G 1.0`: without it, it
misplaced the patches by half a row on the first export of this mode. The option changes only the recognition:
the values it reads stay within 0.003. Results:
- the greys go from L\* 88.6 / 49.9 / 15.4 on the slide to 90.3 / 47.1 / 10.3, and the black stops at 7.2;
- against the spectral print, its three layer offsets balanced on the export's greys, the export is 2.71 mean,
  4.6 at the 95th percentile and 5.7 at most;
- the greys are 2.78 apart, in tint and not in tone: their L\* agree within 1.1. The spectral print's shadows are
  red because Classic's dyes are: in equal amounts, neutral at a density of 1, they reach a\* +1.1 at 1.5 and +2.8
  at 2.1, while the paper's matrix prints equal densities neutral at every density. The export's lightest greys
  are pink, a\* +2.7 at GS0 (+1.9 with Micrographic's data).

With Micrographic's data and the films' figures, the export's greys printed at 91.3 / 48.1 / 8.3, its black at
3.6, and it was 2.65 mean, 5.0 at the 95th percentile and 8.3 at most from its spectral print, greys 1.72 apart.

Rendering regressions:
- The slide without a print, and two negative settings (generic paper; a paper's dyes alone), render bit for bit as
  before.
- CPU and OpenCL differ by up to 2.8e-3, by more than 1e-4 on 82 of 22 million pixels. 77 of them differ as much
  on the slide without a print, so this comes from the modules before negadoctor.

### Printed on Cibachrome with a soft toe and shoulder

*On top of `e580837db2`, 2026-12-04.* The slide's **print on** list has a second Cibachrome, **Cibachrome, soft toe
and shoulder (approximate)**: value 11, `DT_PRINT_PAPER_ILFOCHROME_CLASSIC_SOFT`. It is the same paper: its
row in `_paper_density` repeats value 10's, and `dt_iop_negadoctor_slide_print()` takes either value. Only its curve differs.

That curve keeps Ilford's three figures and reads the copy range between other points. TDS 302 does not say
between which densities its 2.00 log exposure are measured, and the first curve takes 2 % and 98 % of D max. The
second takes the points of ISO 6846:1992 (§ 6.2), which measures a black and white paper's log exposure range from
"a density of 0,04 above D_min" to "a density which is 0,90 D_N", D_N being D max − D min (its figure 1). The same
form, `DMAX · (1/2 - u / (2 (1 + |u|^p)^(1/p)))`, meets 2.00 between those points at p = 4.70:

| | short, value 10 | soft, value 11 |
|---|---|---|
| p | 7.59 | 4.70 |
| log exposure from 2 % to 98 % of D max | 2.00 | 2.42 |
| log exposure between ISO 6846's points | 1.73 | 2.00 |
| slope at the middle, as fitted | 1.22 | 1.18 |
| fit of the three CDFs | 0.004 D | 0.002 D |

Both have Ilford's density range of 2.10 and its slope of 1.20 in the midtones. Which reading is Ilford's is not
known: ISO 6846 is for black and white papers, and Classic's sheets define none of their three figures.
`tools/derive_negadoctor_paper_curves.py --ilfochrome` prints both curves.

**A published curve does not support it.** Fig. 594 of a French treatise of photographic chemistry (§ 669,
*Procédé Cibachrome*), after A. Meyer (J. Phot. Sci., March 1972, pp. 81–86), has the curve of a dye bleach layer
coated with an undyed emulsion, the construction of each of Cibachrome's three layers (curve C). It was digitized
from a photograph of the page. The log exposure axis is read between its ticks, which the photograph spaces up to
11 % closer near the binding, and the densities from the axis line, which the page bows by 30 pixels. The same form
fits it within 0.005 D at p = 7.3, with a density range of 1.64 and a slope of 0.68; p = 4.7 fits it at 0.007 D,
p = 3 at 0.010 D. In its own units the curve is as sharp as the short one: it only looks soft on the page because
its slope is about half CL M.1K's. The soft curve rests on the ISO reading alone.

Measured on the IT8 as the short curve was, the print taking the scan's densities as they are:
- The spectral print, its white at L\* 95 as negadoctor places it, prints the greys lighter: GS9 at L\* 65.6
  against 53.6 on the short curve. The toe is longer, so the slide's white sits farther out on it. With the
  exposure 0.18 log exposure lower (−0.60 EV), GS9 prints at 53.6 again; the slide's white then prints at L\* 90.6
  instead of 95, and the dark greys a little lighter, GS18 at 13.4 against 12.8.
- The LED densities alone, gains fitted on the greys, against that spectral print: 1.01 mean, 2.62 at the 95th
  percentile; through the Velvia matrix that shows the film, 4.12. That matrix does not belong in the print.
- The `ansel-cli` export, settings as above: the greys go from L\* 88.6 / 49.9 / 15.4 on the slide to 93.2 / 59.7 /
  15.1, and the black stops at 7.4. Against its spectral print, offsets balanced on the export's greys, it is 2.69
  mean, 5.0 at the 95th percentile and 6.2 at most, the greys 2.33 apart.
- At an exposure of 0.66 (−0.60 EV), the greys print at 87.2 / 48.2 / 11.5, against 90.3 / 47.1 / 10.3 on the short
  curve at 0 EV; 2.61 mean, 4.5 at the 95th percentile and 5.4 at most from its spectral print.

Rendering regressions:
- The short Cibachrome, the slide without a print and two negative settings render bit for bit as before, the short
  Cibachrome as the export measured above.
- CPU and OpenCL differ on the soft print by up to 3.8e-3, by more than 1e-4 on 91 of 22 million pixels, against 82
  on the short one. 74 of them differ as much on the slide without a print. On the other 17, the slide's own
  difference is already 5e-5 to 1e-4, against a median of 1e-7 elsewhere: it comes from the modules before
  negadoctor, and the print's curve amplifies it.

### The film in the print

*On top of `e580837db2`, 2026-12-04.* With a film in the **film** list, the print takes the scan to the paper's
layers first: `D_paper = P · D` in `dt_iop_negadoctor_paper_print()`, and in the OpenCL kernel, before the paper's curve; `P` is
`dt_slide_film_print()`, the identity without a film, so the print without one is unchanged. Each LED reads its own dye and a
part of the other two, which absorb at its wavelength too, and each layer of the paper reads its own part of them:
per unit of each Velvia dye, the green LED reads 0.085 of the cyan and 0.091 of the yellow, the paper's green layer
0.125 and 0.065; the red LED 0.009 of the magenta, the paper's red layer 0.048. The gains of the layer calibration
scale each channel and cannot move density from one to another: a 3 × 3 can, and it depends on the film's dyes. `P
= Dp · Ds⁻¹` is the slide's three layers from the scan, then the paper's densities from them: the densities one
unit of each dye gives in the paper's layers (CL M.1K's sensitivities, TDS 302, under CIE A, in
`tools/negadoctor_ilfochrome_classic_sensitivities.csv`) and in the LEDs' bands, balanced on the film's D50 neutral
as the neutral wand balances the scan, rows scaled to sum 1. `tools/derive_negadoctor_slide_matrices.py` computes
it for each film, with the matrices that show them. Velvia's is `0.952 0.046 0.002`, `0.032 0.994 −0.026`, `0.014
−0.017 1.003`.

Measured against the spectral print of the IT8 (above), the prints driven by the LED densities, three gains fitted
on the greys, CIEDE2000 mean / 95th percentile:

| driven by | short curve | soft curve |
|---|---|---|
| the scan as it is | 1.03 / 2.94 | 1.01 / 2.63 |
| Velvia's `P` | 0.53 / 1.76 | 0.62 / 1.97 |
| the unit dyes' `P` without its rows scaled, gains fitted on all patches | 0.54 / 1.52 | |
| the free 3 × 3 fitted on all patches (the bound) | 0.48 / 1.31 | 0.54 / 1.64 |
| the LED densities read as Status A instead, gains fitted on all patches | 1.15 / 3.20 | |

**Found wrong.** `P` was first fitted in least squares on the paper's densities over the script's draw of 3000 dye
mixes up to 2 D. It took the densest colours, where a layer's broad band stops adding densities and which the
paper's shoulder packs anyway, at the cost of the highlights and midtones: 1.05 / 2.79 on the IT8, no better than
the scan as it is, while its rms on the draw fell from 0.042 to 0.017 D in red. The unit dyes' `P`, worse on that
rms (0.023 D), gives 0.53.

Status A was measured as the interface the paper reads, from Giorgianni and Madden's figure (*Digital Color
Management*, p. 335, digitized in a GPL repository; peaks 624, 532 and 442 nm). On the IT8 it serves the paper as
the LED densities do, 1.15 against 1.03. A matrix fitted from Status A to the paper's densities on Velvia carries
better to the other films than one fitted from the LED densities: rms of the worst layer 0.07–0.09 D against
0.09–0.18 D on Provia, Ektachrome and Kodachrome. The scan is not Status A, though, and taking it there depends on
the film's dyes too: Status A adds a convention, not a step the film's matrix spares.

The `ansel-cli` export, settings as above, against the spectral print, mean / 95th percentile / max, greys:
- short curve: 2.71 / 4.61 / 5.7, greys 2.78, without a film; 2.59 / 4.96 / 6.1, greys 2.74, with Velvia;
- soft curve: 2.69 / 5.04 / 6.2, greys 2.33, without a film; 2.54 / 5.03 / 6.4, greys 2.29, with Velvia.

The gain the model shows mostly disappears in the export: its error is dominated by the paper's dye matrix (1.77 /
4.11 against the paper's spectral dyes, above) and the light greys' pink, which the film's matrix does not touch.
The greys print within 0.1 L\* of the print without a film.

Rendering regressions, against the build before the film field, with the blobs written in each build's layout:
- the slide without a print and with the Velvia film, the two Cibachrome prints without a film and two negative
  settings render bit for bit as before;
- CPU and OpenCL differ on the Velvia print by up to 2.7e-3, by more than 1e-4 on 81 of 22 million pixels, 77 of
  which differ as much on the slide without a print: it comes from the modules before negadoctor.

### Cibachrome's masking layer

*On top of `e580837db2`, 2026-12-05.* The print desaturated blues, greens and magentas, which suggested a wrong
colour space. It is not one: on the IT8, the export's chroma follows its spectral print's within 4 % (median
ratio 1.04). The spectral print itself is less saturated than the slide, median chroma ratio over the patches of
chroma above 30 (red, orange, yellow, green, cyan, blue, violet): 1.09, 0.98, 0.86, 0.82, 0.90, 0.75, 0.85.

**Classic's dyes are not the limit.** Free dye amounts, fitted to each patch, print 197 of the 264 patches within 1
CIEDE2000 of the slide (1.36 mean, 5.83 at the 95th percentile, chroma ratios 0.99 to 1.00), on a paper black of
L\* 8.3. Changing one cause at a time in the spectral print, chroma ratios in the same order:

| spectral print | red | orange | yellow | green | cyan | blue | violet |
|---|---|---|---|---|---|---|---|
| as above | 1.09 | 0.98 | 0.86 | 0.82 | 0.90 | 0.75 | 0.85 |
| each dye without its absorption outside its own third of the spectrum | 1.26 | 1.16 | 1.03 | 1.14 | 0.97 | 1.21 | 1.13 |
| each layer exposed by its own slide dye only | 1.19 | 1.04 | 0.91 | 0.99 | 0.95 | 0.78 | 0.96 |
| a straight curve instead of the toe and shoulder | 1.07 | 0.91 | 0.85 | 0.78 | 0.83 | 0.68 | 0.80 |
| both of the first two | 1.38 | 1.26 | 1.06 | 1.32 | 1.03 | 1.31 | 1.32 |

The paper dyes' unwanted absorptions are the main cause, the magenta's in the blue above all; the layers' exposure
by the other slide dyes (normalised crosstalk `[[1, 0.048, 0.006], [0.125, 1, 0.065], [0.047, 0.065, 1]]`) comes
second, and the curve adds saturation rather than taking it.

**Cibachrome has a mask for it.** *Introduction to Basic Color Photography*, a US Army course (SS0514, pages 5-10
and 5-11, undated), describes "all the Cibachrome materials" as nine layers, one of them a mask: "The masking layer
(6) between the blue and green sensitive layers controls the bleaching process of the yellow dye in the blue
sensitive emulsion layer depending on the exposure of the green and red sensitive layers. With this interlayer
effect, a mask is formed which improves the color rendition." No source gives its strength.

**Fitted on the IT8.** A 3 × 3 on the developed densities, after the curve and before the dyes, rows summing to 1,
was fitted to the slide's a\*b\* at the print's own L\* (the print keeps its tone), CIEDE2000 over the colour
patches, mean / 95th percentile, short curve:

| | mean / p95 | red | orange | yellow | green | cyan | blue | violet |
|---|---|---|---|---|---|---|---|---|
| no mask | 3.87 / 8.97 | 1.09 | 0.98 | 0.86 | 0.82 | 0.90 | 0.75 | 0.85 |
| Ansel's saturation at its best, +0.122 | 3.69 / 8.21 | 1.20 | 1.09 | 0.92 | 0.90 | 0.95 | 0.86 | 0.95 |
| a free 3 × 3 | 2.76 / 6.64 | 1.08 | 1.08 | 1.01 | 0.93 | 0.94 | 1.02 | 1.08 |
| its yellow row alone, `(-0.009, -0.290, 1.299)` | 2.79 / 6.90 | 1.09 | 1.08 | 0.99 | 0.90 | 0.93 | 1.01 | 1.06 |
| the yellow from the green layer alone, `(0, -0.294, 1.294)` | 2.79 / 6.92 | 1.08 | 1.08 | 0.99 | 0.90 | 0.92 | 1.00 | 1.07 |

The free 3 × 3 is `[[0.995, -0.002, 0.006], [-0.014, 1.036, -0.021], [-0.017, -0.287, 1.304]]`: almost all of it
is the yellow layer bleached less where the green layer was exposed, the mask and the direction the manual
describes. The saturation cannot do it: it saturates every hue, and pushes the reds, already above the slide's,
as it brings up the blues. On the soft curve the green's share fits at −0.274 (4.41 → 3.67). The mask is the
paper's and not its curve's, so one value serves both: k = −0.254 minimises the sum of the two means, 2.78 / 7.01
on the short curve and 3.66 / 8.23 on the soft one, within 0.01 of each curve's own.

`DT_CIBACHROME_MASK` is that k. `dt_iop_negadoctor_data_from_params()` folds the mask into the print's dye matrix, `M · K`
with `K` the identity whose yellow row is `(0, k, 1 − k)`: the print's yellow layer takes `(1 − k) · D_blue + k ·
D_green`. The mask needs nothing in the OpenCL kernel. It comes after the paper's saturation, which
`dt_iop_negadoctor_paper_print()` applies before the dyes; at a saturation of 0, as fitted.

The `ansel-cli` export of the IT8, settings as in "Printed on Cibachrome", without a film and with Velvia's `P`
("The film in the print"), chroma ratios to the slide and CIEDE2000 to the slide's CGATS over the colour patches:

| export | red | orange | yellow | green | cyan | blue | violet | to the slide |
|---|---|---|---|---|---|---|---|---|
| short curve, no mask | 1.05 | 1.04 | 0.82 | 0.81 | 0.91 | 0.62 | 0.72 | 6.4 |
| short curve, mask | 1.03 | 1.11 | 0.95 | 0.93 | 0.94 | 0.78 | 0.83 | 5.5 |
| soft curve, no mask | 1.06 | 1.04 | 0.82 | 0.88 | 1.08 | 0.66 | 0.79 | 7.1 |
| soft curve, mask | 1.05 | 1.11 | 0.95 | 0.96 | 1.10 | 0.82 | 0.90 | 6.3 |
| short curve, Velvia, no mask | 0.97 | 0.99 | 0.83 | 0.83 | 0.87 | 0.62 | 0.69 | 6.0 |
| short curve, Velvia, mask | 0.96 | 1.05 | 0.97 | 0.92 | 0.90 | 0.79 | 0.83 | 5.1 |
| soft curve, Velvia, no mask | 0.98 | 1.00 | 0.85 | 0.86 | 1.02 | 0.66 | 0.78 | 6.9 |
| soft curve, Velvia, mask | 0.98 | 1.08 | 0.96 | 0.99 | 1.04 | 0.83 | 0.87 | 6.1 |

The hues move back towards the slide's too: blues from −15.7° to −9.2°, magentas from +17.1° to +6.4° on the short
curve without a film, −12.9° to −7.0° and +14.2° to +3.2° with Velvia. Against the spectral print with the same
mask, offsets balanced on its greys, the export is 2.84 / 4.81 on the short curve and 2.80 / 5.07 on the soft one
without a film, 2.70 / 5.04 and 2.64 / 5.27 with Velvia, against 2.71, 2.69, 2.59 and 2.54 without a mask. Where
the yellow and magenta layers' densities differ, the mask scales the difference by 1 − k = 1.254, so the export's
greys, already yellow at the pickers' neutral, turn yellower: b\* +3.4 to +4.2 at GS9, +4.5 to +5.5 at GS6 without
a film, L\* unchanged. The other measurements of this section and the three before it were made without the mask.

Rendering regressions, against the build of "The film in the print": the slide without a print, the slide with the
Velvia film and two negative settings render bit for bit as before; the prints without a film render bit for bit as
the single list's with the mask, in its layout. CPU and OpenCL differ on the Velvia prints by up to 2.7e-3 on the
short curve and 3.8e-3 on the soft one, by more than 1e-3 on 5 pixels each.

### The saturation a Cibachrome starts with

*On top of `7ed14483e4`, 2026-12-25.* `DT_CIBACHROME_SATURATION`, 0.15, is a look: the prints lacked saturation in use,
and there is no print of a target on Cibachrome to measure the paper on. It is the value of the saturation slider,
not a factor under it, so 0 % still prints the curve, the mask and the dyes alone, and an edit already made keeps
its print. The print wand and the saturation's own set it, it is the slider's default on a Cibachrome, and
choosing one in **print on** sets it, as leaving it sets 0, unless the saturation was changed by hand. v1, whose
bias is in that field, is left alone.

The value was chosen on the print's model in Python, 350 draws of channel densities, 0.1 to 1.8 D over the white and
up to 0.35 or 0.7 D off the neutral, at the wand's contrast with the mask, against the slide as the module shows it
without a print. The table gives the median chroma ratio at 0 and at 0.15, and the saturation that takes it to 1,
for the two spreads:

| | ratio at 0 | ratio at 0.15 | evened at |
|---|---|---|---|
| no film, short curve | 0.79 / 0.80 | 0.91 / 0.90 | 0.27 / 0.28 |
| no film, soft curve | 0.88 / 0.86 | 1.00 / 0.96 | 0.16 / 0.20 |
| Velvia under the Scanlight, short curve | 1.05 / 1.05 | 1.21 / 1.21 | −0.05 / −0.05 |
| Velvia under the Scanlight, soft curve | 1.25 / 1.18 | 1.43 / 1.33 | −0.20 / −0.16 |

With a film, that model prints more chroma than the IT8's export: 1.03 to 1.17 by hue on the short curve with
Velvia, against 0.79 to 1.05 measured to the slide's CGATS (above). Those measured ratios average 0.92 on the short
curve and 0.96 on the soft one; at the model's rate, about 0.11 of ratio per 0.1 of saturation, 0.08 and 0.04 would
even them. 0.15 is a value between these and the prints without a film, so it leaves the short curve without a film
under the slide and takes the prints with a film over it, the reds and oranges first. It has not been measured on an export.

## Dodge and burn

*On top of `51185caa90`, 2026-12-06.*

The *dodge and burn* section of the corrections page does what a hand or a card does under the enlarger: it
changes the light a part of the print gets, and nothing else. `src/iop/negadoctor/dodge.c` computes its map and
names no toolkit type; `dodge_gui.c` holds the section (2026-12-20); `negadoctor.c` only reads the map. Its shapes
show on the image while the section is unfolded on the page shown. A picker that is on hides them and takes the
clicks; choosing a shape to draw, selecting one in the list or pressing the edit button turns the picker off
(2026-12-26).

**The model.** Each shape multiplies the light of its area by `k_c = 2^EV · 10^-filter_c`: a positive strength
burns, a negative one dodges. The slider runs from −3 to +3 EV, its soft range from −2 to +2, and a new shape takes
+0.5, a burn; there is no dodge or burn button. `filter_c` is the density of a color filter held over it on layer `c` (cyan on the red-sensitive layer,
magenta on the green, yellow on the blue), set in CC (10 CC = 0.10 D) or as a hue and a density. Shapes add
their light, `F_c = 1 + Σ opacity · mask · (k_c − 1)`, as two hands do over the same paper, the feathered
edges included; a hand never takes all the light away, `F_c ≥ 10^-3`. The map holds `log10 F_c`.

**Where the light goes.** Exactly where the print exposure goes, so a burn of 1 EV is the print exposure
lowered by 1 EV in its area:

- on a negative's paper, the paper's log exposure `x_c` moves by `0.25 · grade · log10 F_c`, as
  `_paper_offset()` moves it with the exposure — the grade stretches the log exposure about the white, grade 4
  being 1 — and with the opposite sign, the exposure slider lightening the print;
- on Cibachrome, `x_c` moves by `contrast · log10 F_c`, as the exposure moves it there;
- without a paper (a black and white negative, a color negative through the dyes alone or neither, a slide
  shown), the corrected density moves by `shift_scale · log10 F_c` before the print, `−(exposure ·
  10^(corrected + shift_scale · log10 F) + black)`, `shift_scale` being `1 / 2.046` on a v2 negative (above): the
  shape multiplies the light through the film. More light darkens a negative's print and lightens a slide.

An exposure module before negadoctor is not the same: it scales the scan's transmission, which the
corrected density reads through `wb_high[c] / D_max` (`/ 2.046` in v2), a different factor in each channel — a color cast — and
its pickers read the shifted scan.

**The shapes.** They are drawn in the module's own mask group (`blend_params->mask_id`, as retouch does):
`IOP_FLAGS_INTERNAL_MASKS`, without `IOP_FLAGS_SUPPORTS_BLENDING`. The module does not blend: the group and the
contours are the shapes', and blending would read them for its own mask. What a blending module's group gets, one
with internal masks gets too: its shapes enter the hash, follow a copy of the module, and leave it when deleted;
`dt_masks_set_edit_mode()` shows them without a blending panel. An edit whose stored blend params switch blending
on renders without it (2026-12-26). A shape is `DT_MASKS_NON_CLONE`, so no other module's mask shows it. Its
member's opacity and inversion apply; the group's union, intersection and difference do not, each shape
adding its own light. What each does lives in `p->dodge.shapes[]`, 64 slots in the group's order, matched by
form id.

**An inverted shape** acts everywhere but in its area: `DT_MASKS_STATE_INVERSE` on the shape's member of the group,
toggled from the list or the menu of a shape as the eye toggles the hidden state. Its mask is `1 − mask`, before the
contours refine it. It lights the parts of the image its area does not reach, so a shape out of the ROI is skipped only
when it is not inverted: a view zoomed in elsewhere shows what the whole image does (2026-12-26).

**The contours** refine the mask of every shape, one set of settings for all of them: blur, feathering along the
edges of a guide, and a tone curve. They are `blend_params`' own (`blur_radius`, `feathering_radius`,
`feathering_guide`, `brightness`, `contrast`), which every module stores whether it blends or not, so the module's
params do not grow and an edit made before keeps everything. `dt_develop_blend_refine_mask()` does it for blending on
the CPU and for the map, and `dt_iop_gui_contours_init()` builds the sliders of both panels. Two consequences
(2026-12-26):

- the guide is always the scan, `ivoid`: the output is the print the map is computed for, so the panel offers the
  input only;
- each shape's mask is refined on its own, since each carries its own factor: the cost is per shape. The opacity of a
  member applies after, so that the tone curve bends the mask whatever the opacity.

**A hidden shape.** The eye in the list toggles `DT_MASKS_STATE_HIDDEN` on the shape's member of the group,
with `dt_masks_group_set_member_operation()`; it is the forms' state, so history and undo carry it with
them, and it enters the masks hash, so the pipe recomputes. `dt_masks_group_ungroup()`, which builds the group
the image shows for every caller of `dt_masks_set_edit_mode()`, leaves a hidden member out: it is not drawn
and the pointer cannot take it. Rendering a group does not read the bit; the dodge map skips a hidden member,
which is what hides its effect.

**Split-grade.** A shape with `own_grade` (the *split grade* box) gives or takes its light through a grade of its own, as a
multigrade filter does. One curve stretched by the grade cannot add two exposures made at two grades, so the
paper is taken as two emulsions, soft at grade `NEGADOCTOR_DODGE_SOFT_GRADE` (2) and hard at
`NEGADOCTOR_DODGE_HARD_GRADE` (8), in the print's grade units. A filter of grade `g` gives the hard one the share
`w(g) = ln(g/2) / ln(8/2)`, held in [0.02, 0.98], and the soft one `1 − w`; each share is doubled, so that at
equal shares each emulsion gets the print's light. The light adds up in each emulsion on its own:
`M_e,c = 1 + Σ opacity · mask · (k_c − 1) · r_e`, `r_e = share_e(g) / share_e(G)`, `G` the print's grade. Light
held back takes `min(r_e, 1)`: a dodge holds back light while that grade's light is given, and takes from an
emulsion no more than that light gave it. Each emulsion is the paper at its own grade, turned about the paper's
ISO speed point, the log exposure at which it prints 0.6 over its base, where the filters of the normal range
keep their speed: `x_e = x_p + (g_e/G) · (x + scale · (s + log10 2·share_e(G)) − x_p)`. Without a paper there is
no toe to turn about, and each emulsion is the print at its grade. The densities of the two emulsions add up,
and `_split_shift()` finds by bisection, between the two emulsions' shifts, the shift that prints the same sum
at the print's grade. That shift goes where `log10 F` goes. Where both emulsions get the same light, the shift is
theirs: without a shape of its own grade, or with one at the print's grade, the print is the one of a single
grade, and `dodge_split` is false so neither the hard emulsion's map nor the bisection runs. On the GPU,
`dodged` is 2 and the kernel solves the same equation.

**Split grade on MULTIGRADE.** These papers have three emulsions of their own, so the two virtual ones give way to
the filter's two lights: the soft map is the factor on the green light, the hard map the one on the blue, and a
shape's ratio on each is its filter's light over the print's, `dt_negadoctor_dodge_emulsions()` returning the
filter's green and blue light. A slower filter gives less light at the same EV, as under the enlarger. Emulsion
`i` gets `share_i · 10^ls + (1 − share_i) · 10^lh` times the print's light, `share_i` the green part of what the
print's filter gives it, and `_split_shift()` finds the shift `s` at which the paper, lit `10^s` alike, prints the
same density. Each emulsion's light lies between `10^ls` and `10^lh`, so the target lies between the densities at
the two ends and the curve rises with `s`: the bisection has no pole to fall into.

The emulsions' grades and the speed point are modelling choices, not measurements of a paper. What they give,
on the generic paper at grade 4, computed with a Python replica of `dt_iop_negadoctor_data_from_params()` and `_split_shift()`, as the change of the
print's density for one shape of 1 EV at the shape's grade 2, 4 and 8:

| base density | burn at 2 | at 4 | at 8 | dodge at 2 | at 4 | at 8 |
|---|---|---|---|---|---|---|
| 0.00 | +0.106 | +0.029 | +0.001 | −0.001 | −0.001 | −0.000 |
| 0.07 | +0.336 | +0.387 | +0.681 | −0.069 | −0.069 | −0.006 |
| 0.28 | +0.337 | +0.785 | +0.924 | −0.182 | −0.245 | −0.077 |
| 0.74 | +0.362 | +1.027 | +0.696 | −0.154 | −0.587 | −0.377 |
| 1.46 | +0.752 | +0.730 | +0.271 | −0.287 | −0.970 | −0.790 |
| 2.03 | +0.352 | +0.310 | +0.049 | −0.501 | −0.928 | −0.648 |

A soft burn greys the paper's white where the print's grade leaves it, and a hard one leaves it white and
darkens the midtones. A print at grade 4 already gives the hard emulsion enough light to block the deep
shadows, so a hard burn darkens them little: on a softer print it darkens them more.

**A shape the params do not know yet takes the settings below the shapes.** A shape drawn is committed to history with the forms
before `post_history_commit()` runs, which is where the module's params take it in: the history item made by
the drawing has no slot for it. The map, and the panel, give such a shape those settings (`dodge.ev`,
`dodge.filter`), which are what it was drawn with, so the history item and the next one agree.
A slot whose shape left the group is ignored, and dropped at the next resync.

**The panel.** Selecting a shape, in the list or on the image, loads its settings into the tool; a change
of the tool then goes to that shape only for the setting that changed (`shown` keeps what the widgets last
showed). Starting to draw deselects it, so the tool sets the shapes about to be drawn. While a creation is
armed, a tool setting is committed with `dt_dev_history_commit_item_from_gui()` (the sliders carry
`"dt-masks-tool-setting"`), which keeps the creation armed. The canvas selection from the list goes through
`dt_masks_gui_select_member()`, which blend_gui.c and the end of a creation session use too. The end of a
creation releases the shape buttons and selects the last shape drawn: `dt_masks_form_exit_creation()` selects it
on the image and tells the module (`dt_masks_select_form()`), which selects it in the list. Showing or hiding the
shapes (another tab, the edit button, a row of the list, the focus lost) first ends a creation of the module,
`dt_masks_module_is_creating()`, through that same exit, since `dt_masks_set_edit_mode()` alone drops the creation
and leaves its button pressed.

**The map on the GPU.** The masks are rasterised on the CPU; `process_cl()` draws the map in a host buffer
and uploads it, and the kernel reads it only when `dodged` is set. A feathering radius reads the scan back from the
device to guide it. `tiling_callback()` counts the map and one mask only when the group has shapes, and an overlap of
`4 · (feathering radius + blur radius)` at the ROI's scale: the guided filter averages twice over a window of twice
its radius, and the blur reaches 4 sigma.

**Stored params.** `dodge` is appended to version 3, which had not shipped: a version 3 blob without it is
read by `legacy_params()` as one from before the paper, as the other two intermediate sizes are, and loses
its paper. So is a blob of `5d562f394f`'s, whose dodge params still had a `tool` field before `ev` and in each
shape: `legacy_params()` is not given the blob's size, so it cannot tell that layout from the others.

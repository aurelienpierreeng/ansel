<!-- Provenance: every finding carries the commit it was established against. -->

# negadoctor (`src/iop/negadoctor.c`)

> Findings about the negative inversion module that cost real work to establish: its densities and black
> points, the wands, the print on a paper, and how far a scan reads densities. They moved here from
> [`iop-notes.md`](iop-notes.md) on 2026-12-03, on top of `8d9a4a2c83`, unchanged but for the headings.
>
> Each finding below is dated with the commit that established it. A finding is only as good as its hash:
> before acting on one older than the code you are changing, re-measure it — and re-date it here when you
> do. Where an earlier version of a claim was **wrong**, that is recorded rather than quietly corrected.

## The shadows color cast scales the bias in v1; v2 has one black point per channel

*Found on top of `6a9005ef9c`, 2026-11-13; v2's black points on top of the same commit, 2026-11-14; the black point picker's pixel on top of `8e77b45cff`, 2026-11-14; what the black points and the illuminant gain do to each tone on top of `8e77b45cff`, 2026-11-15; v2's saturation, the layer contrast pickers and the split of the black points' color and level on top of `b13472e7f4`, 2026-11-16; the labels by the neutral and black point pickers, and the pair setting the gains alone, on top of `218e6d865f`, 2026-11-17; the wand on a white, on top of `cdfa91b84f`, 2026-11-18; the saturation from the gloss alone on top of `44bb51da9f`, 2026-11-18; the wand's paper black on top of `ca95c58d7e`, 2026-11-18; the wand's saturation at 0, no longer from the gloss, on top of `8d9a4a2c83`, 2026-12-03.*

`process()` prints `exposure · (1 + black) − exposure · 10^(wb_high[c] · (B[c] − D[c] / D_max))`,
`D[c]` being the density above the film base. The density printed at the paper black
(`exposure · black`) is therefore `B[c] · D_max` in each channel, `B[c]` being `_black_point()`:
`offset · wb_low[c]` in v1, `black_point[c]` in v2. The `version` param selects it.

`D_max` is a scale, not a measurement. The density `D[c] = log10(Dmin[c] / pixel)` is read from the linear
raw without it, and it only divides the layer contrast: `wb_high[c] / D_max` is the gain on the density
(2026-11-29, on top of `fcb42e62cf`). Fixing it at 1 and letting the layer contrasts and the paper gamma absorb it
gives the same image, so a measured `D_max` (2.01 on the blue channel of a trichrome merge, 2.046 by default,
the Cineon range) only moves the values of the sliders. The black points are in true densities only where
`wb_high[c] / D_max = 1`. The tooltip says so in two lines.

The pickers solve against the coefficients `process()` applies: `_data_from_params()` derives them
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
which then prints at the paper black in the mean of its channels; the label after it gives that pixel's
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
D max and shown as densities through the bauhaus factor, in D or in printer points (0.025 log exposure, so
40 to the density unit), as `plugins/darkroom/negadoctor/density_unit` says. Both are true units of what the
sliders hold: `process()` takes `10^corrected = (10^(B[c] · D_max) · 10^(−D[c]))^(wb_high[c] / D_max)`, so the
black point multiplies the light through the negative as a printer's lamp does, and in D it is that
printing log exposure. CC (Kodak color compensating filters, 0.01 D) was offered too and was removed: it
counts the density of a colored filter, whereas the bias is the same in all channels (a neutral filter is
counted in D, as ND) and a black point reads with the sign opposite to the filter it stands for, raising it
being removing filtration. The channels are those of the working RGB, which negadoctor processes in after
the input profile, not Kodak printing density: a value in points is a lab printer's only as far as these
channels are the print stock's sensitivities. Neither the factor nor the unit is a param: whatever sets D max
without its slider callback (its picker, under `dt_gui_freeze_begin()`) calls
`_density_sliders_update()` itself.

The wand of print properties is an area picker ("Auto tune print"). It first sets the paper black as the paper
black picker would, in that picker's area, the one it last had or the image less a 64 px border until it had
one, which is not shown (`dt_iop_color_picker_measure_max_of_min()`, see
[`color-picker.md`](color-picker.md)); if that area cannot be read, the black stays as it is. The black comes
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

## Printing on a paper

*On top of `8d9a4a2c83`, 2026-12-03; Ultra Endura, Ektacolor Edge and the generic paper on top of the same commit,
2026-12-03.*

In v2 on a color negative, `paper profile` (the `print` param) chooses how the print is made, and `paper` which paper:

- **none (working RGB primaries)**: the print above, its grade a power, its channels the working RGB's primaries.
- **paper primaries only**: the same print, then the paper's dyes alone, before the gloss.
- **full paper profile**, the default: each channel through the paper's characteristic curve, then its dyes.
  No gloss: the curve's toe takes the highlights to the paper white.

The papers are Kodak Endura Premier, Portra Endura, Supra Endura, Ultra Endura, Ektacolor Edge, Fujicolor
Crystal Archive Type II, and the print films Vision 2383 and Vision Premier 2393: every printing stock spektrafilm
has a profile for, as of its `3bb2c2d`, and a generic paper, which is none of them. The list puts the generic
paper first, then the others by brand then name, the order of the enum's declaration, while the values keep their
numbers. `DT_NEGADOCTOR_PAPER_NONE` stays in the enum without a
description, as the identity the print without a paper takes, so the paper list does not offer it.
`legacy_params()` gives older edits `print` none: v1 and v2 params, and version 3 blobs without `paper` and
`print`, the one other size version 3 has had on master.

**The dyes.** A paper's three dyes each absorb some of the others' light, and their densities add in each
wavelength, so a 3 × 3 on the channel densities follows them: the print is `10^−(M · D)` in Rec. 2020 primaries,
white at D50, then converted to the working RGB (`_paper_to_work()`). The rows of `M` sum to 1, so a neutral
keeps its density. `tools/derive_negadoctor_paper_matrices.py` fits each `M` to the spectral print of the dyes
under D50 in CIEDE2000, NegPy's data, and spektrafilm's own for Ultra Endura and Ektacolor Edge, which NegPy does
not have; read from spektrafilm, Portra Endura gives NegPy's matrix to 1e-4. The fit's errors are in the comment
above `_paper_density`: 0.75 to 1.12 mean, but 3.17 for Ultra Endura, whose spectral grey drifts with its density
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
`x_white` the log exposure at which the paper prints 90 %, found per paper by bisection in `_data_from_params()`.
The grade turns the contrast about the white, as without a paper, and the exposure moves the film's densities
before the grade. At grade 4 this is the formula about the mid grey it replaced, which turned about the grey:
measured with `ansel-cli` on Merlin 0021 (Crystal Archive), grade 4 renders bit for bit as before, and pixels
that print at 0.90 at grade 4 print 0.896 / 0.887 at grades 3 / 6, against 0.747 / 0.992 about the grey.

**The black.** On a full paper profile the paper black is a veil, `(print + black) / (1 + black)`: 0 leaves the
paper's own D max, below 0 goes toward the screen's black. Its picker sets the veil that takes the darkest
channel of the picked pixel to 0; its slider defaults to 0 there and to 0.0755 otherwise. In the other two
modes the black is the none print's; switching modes keeps every slider, so the wand is the way to set them again.

**The wand on a paper** aims at luminances, all three channels through curve, dyes and veil:
`Y = Σ _rec2020_to_xyz_d50[1][c] · print[c]`, the white at 0.90 and the grey, 0.43 film D clearer in each
channel (`wb_high[c] · 0.43`), at 0.18. An inner bisection finds the exposure that prints the white at 0.90 for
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
`exposure / (1 − black) · (10^(D_max · corrected) − black)`, where `corrected` is the density
`_corrected_density()` already gives a negative. The density stays at a negative's scale, divided by
`D_max`, because the pickers solve against that, and `process()` multiplies it back. `D_max` therefore
drops out: a channel shows `T / Dmin` raised to its layer contrast and multiplied by `10^(black point · D_max)`.
The black points become the densities shown at white. The black is a veil taken off the light, keeping the
white. There is no D max or print wand. The paper grade is a contrast: `gamma / NEGADOCTOR_SLIDE_GRADE`
(4, the papers' normal grade, so a film stock switched from a negative keeps its contrast) raises the light to
its power, which scales the densities about the white. The slider shows it divided by 4. The OpenCL kernel
takes the slide unchanged: `process_cl()` passes it the scaled coefficients and the sign folded into
`exposure` and `black`.

Most of the wands carry over without a line changed. The single neutral and the neutral pair set the same
corrected density in every channel, which is neutral in either direction. The black point picker looks for
the pixel transparent in all three channels, which is the white of a slide. Only the veil and exposure wands
have a slide branch. The veil's picker compares the channels on the opposite scale, so that it finds the
pixel the slide shows dark. The exposure picker reads the brightest point instead of the densest.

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

*On top of `9d3c1731cd`, 2026-12-04.* The four films' matrices are in `_paper_density`, fitted by
`tools/derive_negadoctor_slide_matrices.py` for those LEDs. Each row sums to 1 and the matrix acts on the
densities the neutral wand balances, which make the film's D50 neutral read equal densities in the three
channels. Equal densities therefore stay neutral and the neutral wands keep their meaning. With that
constraint the fit loses almost nothing: on a second draw, Provia 0.74 / 1.75, Velvia 1.36 / 3.14,
Ektachrome 1.08 / 2.50 and Kodachrome 1.26 / 3.09, against 5.9–6.6 / 10.4–11.7 balanced without one.

A slide's film is stored in the `paper` field, as values 10 to 13 of `dt_iop_negadoctor_paper_t`. A slide
has no paper, and a new trailing field would give version 3, which has not shipped, a third size, which
`legacy_params()` cannot tell from the other two because it is not given the blob's size. These values have
no `$DESCRIPTION`, so the paper list built from the params does not offer them. A list of its own, which
only a slide shows, writes them. `_is_paper()` keeps them out of a negative's print, whose curves stop at the
papers. When the film stock leaves the slide, the field goes back to the default paper. On the slide they
take the place of the paper's dyes alone (`d->dyes`), after the contrast, and the kernel runs unchanged. The
exposure wand aims the brightest channel shown through them at 0.96. Because the rows sum to 1, the exposure
scales all three channels alike.

Measured with `ansel-cli` on the synthetic TIFF, CPU and OpenCL:
- contrast 1 renders bit for bit as the slide did before it had a contrast;
- contrast 2 squares the light, within 1.2e-7;
- Provia, and Kodachrome at contrast 2, match `10^-(M · D)` computed from the contrast 1 render within 1.3e-7
  (2.1e-7 on OpenCL);
- a colour negative whose paper field holds a slide film prints bit for bit as without a paper;
- the two negative settings still render bit for bit as before the slide existed.

### Measured on a scanned IT8

*On top of `9d3c1731cd`, 2026-12-04.* An IT8.7/1 target on Velvia 100 (Wolf Faust, batch N210213, its
CGATS giving L\*a\*b\* under D50 relative to the light, film base included) was scanned with a Nikon Z6 under an
RGB LED light, once with the three LEDs lit and once per LED, merged into a DNG (**File > Merge trichrome
shots**; that merge, the LED correction and the flat field below come from the trichrome and flat field work,
applied uncommitted on top for this test). The bare light was shot the same two ways. Patches were found by Argyll's `scanin` with `it8.cht`.
The merged scan, divided by the bare light, gives channel densities that follow the target's own
`D_RED / D_GREEN / D_BLUE` at r = 0.990–0.993 (slopes 1.01, 0.84, 0.81). The densest grey reads 2.7–2.8 D for
3.3: flare. CIEDE2000 over the 264 colour patches, mean / 95th percentile / max, the three density gains (the
neutral) fitted on the 24 greys:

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

*On top of `720d6ba9c3`, 2026-12-04.* A slide can be printed on Ilfochrome Classic (Cibachrome), the positive paper
made for slides. It is the last entry of the slide's list, **film or print**, after the four films: the print
does not use the film's matrix (below), so a film and a print are one choice, not two. The list writes the
`paper` field, where the print is `DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC`, value 14, without a `$DESCRIPTION`
like the films; a slide leaves the `print` field alone. The paper's curve and dyes are that value in
`_paper_curve` and `_paper_density`. `_is_paper()` keeps it out of a negative's print, and leaving the slide puts
the default paper back, as for a film. The print goes through the papers' path, `_paper_print()`, and
the OpenCL kernel is unchanged. The log exposure is `contrast · D + log10(exposure) + x_white`. Here `D` is the
slide's density, unscaled, and `x_white` the log exposure at which the paper prints 90 %, so the slide's white
prints at the paper's white. The curve falls with the exposure: its CDFs have negative widths, and
`_paper_log_exposure()` finds which way the curve goes before bisecting. The veil and exposure wands take the
paper's branch.

It is approximate because Ilford publishes neither Classic's curve nor its dyes:
- **The dyes are Ilfochrome Micrographic's.** Page 15 of its technical information sheet has them as a figure,
  normalised to each peak. They were read off the 1-bit scan at 300 dpi, within about 0.01 D and 1 nm: yellow
  peaks at 425 nm, magenta at 570 nm, and cyan at 635 nm with a second peak at 686 nm. Micrographic uses the same
  silver dye bleach chemistry as Classic, but nothing says its dyes are Classic's.
  `tools/derive_negadoctor_paper_matrices.py --ilfochrome` fits the matrix from them as it fits the other papers'
  (1.53 / 3.68 against 7.57 / 15.40 without it), from `tools/negadoctor_ilfochrome_micrographic_dyes.csv`, the
  values read off the figure.
- **The curve comes from three figures:** D max 2.4, a slope of 1.3 in the midtones and a copy range of 2.2 log
  exposure. A logistic cannot meet both the slope and the range.
  `tools/derive_negadoctor_paper_curves.py --ilfochrome` builds a curve that is linear in the middle with a short
  toe and shoulder, and fits it within 0.005 D.
- **Classic's integral masking layers are not modelled,** nor is any exchange between its layers.

**The print skips the slide film's matrix.** It takes the scan's densities directly, because the paper's
layers read the slide much as narrow LEDs do. The same page gives their sensitivities: peaks at 445, 550 and
650 nm, against LEDs at 455, 525 and 665 nm. The check used the IT8 slide spectra, fitted to its CGATS with
spektrafilm's Velvia 100 dyes. Each spectrum was exposed under illuminant A through Micrographic's sensitivities
and printed with its dyes and the curve above, three layer offsets balancing the grey GS9. Prints driven instead
by the LED densities, with per-channel gains, were then compared with that spectral print:
- the LED densities alone, gains fitted on the greys: 1.00 mean, 2.66 at the 95th percentile;
- the LED densities through the Velvia matrix: 4.28 mean.

That spectral print, against the slide's CGATS colours (GS9 neutral, the slide's white at L\* 95):
- the greys follow an S curve;
- reds and oranges gain 9–14 % of chroma, greens lose 23 %;
- cyans turn 22° towards blue, magentas 10° towards red.

The `ansel-cli` export of the scanned IT8 in this mode was measured with `scanin`. The settings were the
pickers' neutral (1.000 / 1.058 / 1.013), white points and veil 0, contrast 1 and exposure 0 EV. `scanin`
misplaced the patches by half a row on this export until it was given `-G 1.0`, which changes only the
recognition: the values it reads stay within 0.003. Results:
- the greys go from L\* 88.6 / 49.9 / 15.4 on the slide to 91.3 / 48.1 / 8.3, and the black stops at 3.6;
- the export is 2.65 mean, 5.0 at the 95th percentile, from the spectral print with its three layer offsets
  balanced on the export's greys, which are 1.72 apart.

Rendering regressions:
- The slide without a print, and two negative settings (generic paper; a paper's dyes alone), render bit for bit as
  before.
- CPU and OpenCL differ by up to 2.7e-3 on 86 of 22 million pixels. The same pixels differ on the slide without a
  print, so this comes from the modules before negadoctor.

/*
    This file is part of the Ansel project.
    Copyright (C) 2020 Aldric Renaudin.
    Copyright (C) 2020, 2022-2023, 2025-2026 Aurélien PIERRE.
    Copyright (C) 2020-2022 Diederik Ter Rahe.
    Copyright (C) 2020, 2022 Pascal Obry.
    Copyright (C) 2020-2021 Ralf Brown.
    Copyright (C) 2020 Tobias Ellinghaus.
    Copyright (C) 2021 Chris Elston.
    Copyright (C) 2021 Dan Torop.
    Copyright (C) 2021 Hubert Kowalski.
    Copyright (C) 2022 Hanno Schwalm.
    Copyright (C) 2022 Martin Bařinka.
    Copyright (C) 2022 Philipp Lutz.
    Copyright (C) 2023, 2025-2026 Guillaume Stutin.
    Copyright (C) 2023 Luca Zulberti.
    
    Ansel is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.
    
    Ansel is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.
    
    You should have received a copy of the GNU General Public License
    along with Ansel.  If not, see <http://www.gnu.org/licenses/>.
*/

/** @file iop/negadoctor.h
 *
 * @brief What the two halves of the negadoctor module share, negadoctor.c and negadoctor_gui.c: the params, which the
 * operator renders and the panel edits and the functions that both call.
 */

#ifndef DT_IOP_NEGADOCTOR_H
#define DT_IOP_NEGADOCTOR_H

#include "iop/negadoctor/dodge.h"
#include "iop/negadoctor/film.h"

#include <glib.h>

typedef enum dt_iop_negadoctor_filmstock_t
{
  // What kind of emulsion are we working on ?
  DT_FILMSTOCK_NB = 0,   // $DESCRIPTION: "Black and white negative"
  DT_FILMSTOCK_COLOR = 1, // $DESCRIPTION: "Color negative"
  DT_FILMSTOCK_SLIDE = 2, // $DESCRIPTION: "Color slide (no inversion)"
  DT_FILMSTOCK_DIGITAL = 3 // $DESCRIPTION: "Digital image (virtual negative)"
} dt_iop_negadoctor_filmstock_t;

// How the shadows color cast moves the black point of each channel
typedef enum dt_iop_negadoctor_version_t
{
  DT_NEGADOCTOR_V1 = 0, // $DESCRIPTION: "V1 (shadows scale the bias)"
  DT_NEGADOCTOR_V2 = 1  // $DESCRIPTION: "V2 (a black point per channel)"
} dt_iop_negadoctor_version_t;

// How v2 prints a color negative: as the working RGB's primaries, its grade a power; the same print shown through a
// paper's dyes alone; or through the paper's curve and its dyes.
typedef enum dt_iop_negadoctor_print_t
{
  DT_NEGADOCTOR_PRINT_NONE = 0,      // $DESCRIPTION: "None (working RGB primaries)"
  DT_NEGADOCTOR_PRINT_PRIMARIES = 1, // $DESCRIPTION: "Paper primaries only"
  DT_NEGADOCTOR_PRINT_PAPER = 2      // $DESCRIPTION: "Full paper profile"
} dt_iop_negadoctor_print_t;

typedef struct dt_iop_negadoctor_params_t
{
  dt_iop_negadoctor_filmstock_t film_stock; /* $DEFAULT: DT_FILMSTOCK_COLOR $DESCRIPTION: "film stock" */
  float Dmin[4];                            /* color of film substrate
                                               $MIN: 0.00001 $MAX: 1.5 $DEFAULT: 1.0 */
  float wb_high[4];                         /* white balance RGB coeffs (illuminant)
                                               $MIN: 0.05 $MAX: 2 $DEFAULT: 1.0 */
  float wb_low[4];                          /* white balance RGB offsets (base light)
                                               $MIN: 0.05 $MAX: 2 $DEFAULT: 1.0 */
  float D_max;                              /* max density of film
                                               $MIN: 0.1 $MAX: 6 $DEFAULT: 2.046 */
  float offset;                             /* inversion offset in v1; in v2, which has no use for it, the saturation of
                                               the print relative to the paper grade
                                               $MIN: -1.0 $MAX: 1.0 $DEFAULT: 0.0 $DESCRIPTION: "film exposure bias" */
  float black;                              /* display black level; with a paper, the veil the print adds to its
                                               black, as a share of its white
                                               $MIN: -0.5 $MAX: 0.5 $DEFAULT: 0.0 $DESCRIPTION: "paper black (density correction)" */
  float gamma;                              /* display gamma; below 1 only on a MULTIGRADE paper, filter 000
                                               $MIN: 0.0 $MAX: 20.0 $DEFAULT: 4.0 $DESCRIPTION: "paper grade (gamma)" */
  float soft_clip;                          /* highlights roll-off
                                               $MIN: 0.0001 $MAX: 1.0 $DEFAULT: 0.75 $DESCRIPTION: "paper gloss (specular highlights)" */
  float exposure;                           /* extra exposure
                                               $MIN: -5.0 $MAX: 5.0 $DEFAULT: 0.9245 $DESCRIPTION: "print exposure adjustment" */
  dt_iop_negadoctor_version_t version;      /* $DEFAULT: DT_NEGADOCTOR_V2 $DESCRIPTION: "version" */
  float black_point[4];                     /* v2 density of the blacks above the film base in each channel, as a fraction
                                               of Cineon's D max, 2.046 D: the bias and the shadows color cast in one.
                                               The maximum lets the three share a density of 5 D and keep their color
                                               $MIN: -1.0 $MAX: 5.0 $DEFAULT: 0.0 */
  dt_print_paper_t paper;                   /* v2 color negative: the paper whose dyes show the print; a slide:
                                               Ilfochrome Classic to print it on, none for any other value; v2
                                               black and white negative: a MULTIGRADE paper to print it on, none
                                               for any other value
                                               $DEFAULT: DT_PRINT_PAPER_KODAK_ENDURA_PREMIER $DESCRIPTION: "paper" */
  dt_iop_negadoctor_print_t print;          /* v2 color negative: without a paper, through its dyes alone, or its curve and dyes
                                               $DEFAULT: DT_NEGADOCTOR_PRINT_PAPER $DESCRIPTION: "paper profile" */
  dt_scan_lightsource_t lightsource;        /* a slide: the light it is scanned under, white or the RGB LEDs its
                                               film's matrices are computed for
                                               $DEFAULT: DT_SCAN_LIGHTSOURCE_WHITE $DESCRIPTION: "light source" */
  dt_slide_film_t film;                     /* a slide under RGB LEDs: the film scanned, whose dyes show its scan,
                                               or take it to the paper's layers when it is printed
                                               $DEFAULT: DT_SLIDE_FILM_NONE $DESCRIPTION: "film" */
  dt_iop_negadoctor_dodge_params_t dodge;  /* dodge and burn: the tool, and what each shape of the module's
                                               mask group does to the light of its area */
} dt_iop_negadoctor_params_t;

typedef struct dt_iop_negadoctor_data_t
{
  // the density, corrected
  float input_power;                      // the scan from the input, gain · input^power: 1 and 1 on a film, a
  float input_gain;                       //   digital image's virtual negative otherwise
  dt_aligned_pixel_t Dmin;                // color of film substrate
  dt_aligned_pixel_t wb_high;             // white balance RGB coeffs / Dmax
  dt_aligned_pixel_t offset;              // inversion offset

  // the print without a paper
  float exposure;                         // the print, -(exposure · 10^corrected + black): the
  float black;                            //   negative's, or the slide's light, made negative
  float gamma;                            // display gamma
  float color_gamma;                      // power of the channels' ratios to the luminance, gamma unless v2
                                          //   saturates
  float soft_clip;                        // highlights roll-off
  float soft_clip_comp;                   // 1 - softclip, complement to 1

  // what the print goes through
  gboolean paper;                         // whether the print goes through a paper's curve and dyes, then to the
                                          //   working RGB
  gboolean slide_print;                   // whether that paper prints a slide, Cibachrome, at the slide's contrast
  gboolean dyes;                          // whether the print made as without a paper goes through a paper's dyes
                                          //   alone
  dt_negadoctor_multigrade_t multigrade;  // the MULTIGRADE paper the print is on, whose filter the grade picks
  dt_colormatrix_t paper_density;         // the paper's dye densities from the print's channel densities
  dt_colormatrix_t print_density;         // a slide printed: the paper's layers' densities from the scan's

  // the paper
  dt_aligned_pixel_t paper_amplitude;     // the paper's curve: the amplitudes, centers and 1 / (sigma sqrt 2) of its
  dt_aligned_pixel_t paper_center;        //   three normal CDFs
  dt_aligned_pixel_t paper_scale;
  float paper_contrast;                   // the paper's log exposure from the corrected density:
  float paper_exposure;                   //   x = contrast · D + exposure
  float paper_white;                      // the log exposure at which the paper prints the white the grade turns about
  float paper_white_gap;                  // on a MULTIGRADE paper, how far the filter's white is from filter 2's
  float paper_grade;                      // the grade the paper's log exposure takes: the print's, or 4 on a
                                          //   MULTIGRADE paper, whose filter gives the contrast
  float paper_saturation;                 // the channels' densities from the neutral's, 1 + the v2 saturation
  float paper_black;                      // the veil added to the print, as a share of its white

  // dodge and burn
  float shift_scale;                      // without a paper, the corrected density per log10 of the light they give
  float dodge_scale;                      // on a paper, its log exposure from log10 of the light dodge and burn
                                          //   give a layer: as the print exposure moves it
  float grade;                            // the print's grade, which a shape's own grade is told from
  gboolean dodge_split;                   // whether a shape lights the soft and the hard emulsion differently
  dt_aligned_pixel_t emulsion[2];         // the soft and the hard emulsion: on a paper, the contrast, exposure
                                          //   and scale of its log exposure x = contrast · layer + exposure
                                          //   + scale · shift; without one, its grade and the log10 of its
                                          //   share of the light; last, 1 when the density rises with
                                          //   the light's shift and 0 when it falls. On a MULTIGRADE paper,
                                          //   the green and the blue light: the share of green in each
                                          //   emulsion's light then 1, and the contrast, exposure and scale
  dt_iop_negadoctor_dodge_params_t dodge; // what each shape does
} dt_iop_negadoctor_data_t;

#define NEGADOCTOR_WHITE_PRINT 0.90f

/** Rec. 2020 primaries, white at D50 (Bradford), to XYZ D50: the RGB the paper matrices print in */
extern const dt_colormatrix_t dt_iop_negadoctor_rec2020_to_xyz_d50;

/** Whether the input is a digital image, which the module prints as the color negative it would have made */
gboolean dt_iop_negadoctor_digital(const dt_iop_negadoctor_params_t *const p);

/** The contrast of layer c: a digital image's virtual negative has the same in all three, whatever the hidden
 * sliders hold */
float dt_iop_negadoctor_layer_contrast(const dt_iop_negadoctor_params_t *const p, const int c);

/** The density each channel prints at the paper black, as a fraction of dt_iop_negadoctor_black_point_unit(): in
 * v1 the bias, which the shadows color cast scales; in v2 one black point per channel, which holds both. */
float dt_iop_negadoctor_black_point(const dt_iop_negadoctor_params_t *const p, const int c);

/** The density the black points are fractions of, and the densities are read in. v1's print of a negative divides
 * the densities by the film's D max, which sets its contrast. Anything else reads them on the scale of Cineon's
 * D max, which the papers' contrasts are written in, and the film's D max has no part in it. */
float dt_iop_negadoctor_black_point_unit(const dt_iop_negadoctor_params_t *const p);

/** What the corrected density is counted in, in that unit: a slide shows its densities as they are, a negative is
 * printed from the fractions */
float dt_iop_negadoctor_print_density_scale(const dt_iop_negadoctor_params_t *const p);

/** Whether the module prints a color negative: a scanned one, or a digital image's virtual one */
gboolean dt_iop_negadoctor_color_negative(const dt_iop_negadoctor_params_t *const p);

/** Whether the paper field holds a negative's paper, and not none or the paper a slide prints on */
gboolean dt_iop_negadoctor_is_paper(const dt_print_paper_t paper);

/** Whether v2 shows this color negative through a paper's dyes */
gboolean dt_iop_negadoctor_paper_dyes(const dt_iop_negadoctor_params_t *const p);

/** The MULTIGRADE paper v2 prints this black and white negative on, none when it prints without a paper */
dt_negadoctor_multigrade_t dt_iop_negadoctor_multigrade(const dt_iop_negadoctor_params_t *const p);

/** Whether this slide is printed on Ilfochrome Classic, through its curve, short or soft, and its dyes. Its film
 * takes the scan to the paper's layers (dt_slide_film_print()), and not through the dyes the eye sees. */
gboolean dt_iop_negadoctor_slide_print(const dt_iop_negadoctor_params_t *const p);

/** Whether v2 prints this color negative on a paper, through its curve and its dyes, or this black and white one
 * on a MULTIGRADE paper. With the paper's primaries alone, the print is made as without a paper, its grade a
 * power and its gloss, and only its dyes show it. */
gboolean dt_iop_negadoctor_paper_mode(const dt_iop_negadoctor_params_t *const p);

/** The paper's density of a neutral at the log exposure x from the one that prints the mid grey */
float dt_iop_negadoctor_paper_curve_density(const dt_iop_negadoctor_data_t *const d, const float x);

/** A paper at the print's grade and exposure: its contrast, white and exposure, and the scale dodge and burn's
 * shift takes on its log exposure. */
void dt_iop_negadoctor_paper_at_grade(dt_iop_negadoctor_data_t *const d, const float grade, const float exposure);

/** The print value before the paper gloss that the gloss turns into `print`, which must be below 1. */
float dt_iop_negadoctor_unglossed(const float print, const float soft_clip);

/** log10 of the factor v2 puts on the light of a print without a paper, at the grade `gamma` as process() raises
 * to it, so that the grade turns the print about the white the wand and the exposure picker aim at, as on a paper,
 * and not about 1: the print is w · (light / w^(1/normal))^gamma, w that white before the gloss and normal the
 * papers' normal grade, at which the factor is 1. The exposure that shows a white at w then shows it there at
 * every grade, and the grade only moves what is darker or lighter. v1 keeps the print light^gamma. */
float dt_iop_negadoctor_log_pivot(const dt_iop_negadoctor_params_t *const p, const float gamma);

/** The coefficients process() applies. The pickers solve against these same ones, so what they set is what
 * the image shows. */
void dt_iop_negadoctor_data_from_params(const dt_iop_negadoctor_params_t *const p, dt_iop_negadoctor_data_t *const d);

/** The scan of input value v: v itself on a film, threshold to -32 EV, and a digital image's virtual negative */
float dt_iop_negadoctor_scan_value(const dt_iop_negadoctor_data_t *const d, const float v);

/** The density of the paper's dyes in channel c for the print's channel densities D: row c of M · D */
float dt_iop_negadoctor_dye_density(const dt_iop_negadoctor_data_t *const d, const dt_aligned_pixel_t D, const int c);

/** The print on a paper, in Rec. 2020, from the corrected densities: a slide's taken to the paper's layers, each
 * channel through the paper's curve, its log exposure moved by dodge and burn's shift, log10 of the factor on its
 * light, the saturation on the channels' densities about the neutral's, the paper's dyes, then the veil. */
void dt_iop_negadoctor_paper_print(const dt_iop_negadoctor_data_t *const d, const dt_aligned_pixel_t corrected,
                                   const dt_aligned_pixel_t shift, const float *const shift_hard,
                                   dt_aligned_pixel_t print);

#endif // DT_IOP_NEGADOCTOR_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

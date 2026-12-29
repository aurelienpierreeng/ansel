/*
    This file is part of Ansel,
    Copyright (C) 2026 Guillaume Stutin.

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


/** @file iop/negadoctor/film.h
 *
 * @brief The slide films and the papers negadoctor knows, as their spectral profiles and data sheets describe
 * them: the matrix that shows a slide's scan under narrow RGB LEDs as the eye sees the slide, the one that takes
 * that scan to the layers of the Cibachrome paper it prints on, where a normally exposed slide puts the scene's
 * mid grey, each paper's dyes and the characteristic curve it prints a neutral through, and how a paper is exposed
 * at a grade.
 *
 * @details The film, the light and the paper are the module's params, which list them in these enums' order:
 * their descriptions are the lists' entries. A film's matrices exist for each narrow RGB light and none under
 * white light, which the camera's input profile already sees as colors. The MULTIGRADE papers' curves, which
 * their filter changes, are in multigrade.c. See doc/negadoctor.md.
 */

#ifndef DT_IOP_NEGADOCTOR_FILM_H
#define DT_IOP_NEGADOCTOR_FILM_H

// The film of a slide, whose dyes show its scan under narrow RGB LEDs as the eye sees it, and take that scan to
// the layers of the paper it prints on
typedef enum dt_slide_film_t
{
  DT_SLIDE_FILM_NONE = 0,                   // $DESCRIPTION: "None"
  DT_SLIDE_FILM_FUJICHROME_PROVIA_100F = 1, // $DESCRIPTION: "Fujichrome Provia 100F"
  DT_SLIDE_FILM_FUJICHROME_VELVIA_100 = 2,  // $DESCRIPTION: "Fujichrome Velvia 100"
  DT_SLIDE_FILM_KODAK_EKTACHROME_E100 = 3,  // $DESCRIPTION: "Kodak Ektachrome E100"
  DT_SLIDE_FILM_KODACHROME_64 = 4           // $DESCRIPTION: "Kodachrome 64"
} dt_slide_film_t;

// The light a slide is scanned under: white, which the camera's input profile sees as colors, or narrow RGB LEDs,
// for whose peaks its film's matrices are computed
typedef enum dt_scan_lightsource_t
{
  DT_SCAN_LIGHTSOURCE_WHITE = 0,       // $DESCRIPTION: "White light"
  DT_SCAN_LIGHTSOURCE_SCANLIGHT = 1,   // $DESCRIPTION: "Scanlight RGB (665, 525, 455 nm)"
  DT_SCAN_LIGHTSOURCE_CSLITE_PLUS = 2, // $DESCRIPTION: "CineStill CS-LITE+ (626, 538, 460 nm)"
  DT_SCAN_LIGHTSOURCE_CUTENEW = 3,     // $DESCRIPTION: "Cute New Design RGB (650, 540, 450 nm)"
  DT_SCAN_LIGHTSOURCE_TONESCAN = 4     // $DESCRIPTION: "toneScan RGB (660, 530, 448 nm)"
} dt_scan_lightsource_t;

// The paper v2 prints on: its curve and the colors its three dyes show. None, which the paper list does not offer,
// is the identity the print without a paper takes. The list shows the papers in the order declared here: the
// generic paper, then the others by brand then name; the values are stored in the params and keep their numbers.
typedef enum dt_print_paper_t
{
  DT_PRINT_PAPER_NONE = 0,
  DT_PRINT_PAPER_GENERIC = 9,                   // $DESCRIPTION: "Generic paper"
  DT_PRINT_PAPER_FUJICOLOR_CRYSTAL_ARCHIVE = 3, // $DESCRIPTION: "Fujicolor Crystal Archive"
  DT_PRINT_PAPER_KODAK_EKTACOLOR_EDGE = 8,      // $DESCRIPTION: "Kodak Ektacolor Edge"
  DT_PRINT_PAPER_KODAK_ENDURA_PREMIER = 1,      // $DESCRIPTION: "Kodak Endura Premier"
  DT_PRINT_PAPER_KODAK_PORTRA_ENDURA = 2,       // $DESCRIPTION: "Kodak Portra Endura"
  DT_PRINT_PAPER_KODAK_SUPRA_ENDURA = 6,        // $DESCRIPTION: "Kodak Supra Endura"
  DT_PRINT_PAPER_KODAK_ULTRA_ENDURA = 7,        // $DESCRIPTION: "Kodak Ultra Endura"
  DT_PRINT_PAPER_KODAK_VISION_2383 = 4,         // $DESCRIPTION: "Kodak Vision 2383 print film"
  DT_PRINT_PAPER_KODAK_VISION_PREMIER_2393 = 5, // $DESCRIPTION: "Kodak Vision Premier 2393 print film"
  // The positive paper a slide prints on, with a short or a soft toe and shoulder: the slide's print list offers
  // them, the paper list does not, as they have no description.
  DT_PRINT_PAPER_ILFOCHROME_CLASSIC = 10,
  DT_PRINT_PAPER_ILFOCHROME_CLASSIC_SOFT = 11,
  // The black and white papers a black and white negative prints on, which its own print list offers: Ilford's
  // MULTIGRADE, whose filter the grade picks
  DT_PRINT_PAPER_ILFORD_MULTIGRADE_FB_CLASSIC = 12,
  DT_PRINT_PAPER_ILFORD_MULTIGRADE_RC_DELUXE = 13
} dt_print_paper_t;

// The density above its 90 % white at which a normally exposed slide shows the scene's mid grey, 18 %. The
// data sheets' curves of Ektachrome 100D, E100VS and E100G, Provia 100F, Velvia, Velvia 50 and Kodachrome 64 give
// 0.71 to 0.78, Ektachrome the lowest and Fujichrome the highest, between the exposure ISO 2240 rates the film at,
// H_m = 10 / ISO, which Kodak's Ektachrome 100D sheet marks as the 18 % grey card's, and 2 1/3 stops above it, 0.70
// in log exposure, its white card. A grey a third of a stop off moves the gap by 0.1, more than the films differ.
// The clear film, 0.82 to 0.93 under the grey, is not a 90 % white. doc/negadoctor.md has the table.
#define DT_SLIDE_GREY_ABOVE_WHITE 0.75f

// v2 reads a negative's densities on the scale of Cineon's D max: the corrected density is -1 at 2.046 D above the
// film base, whatever the film's own D max, and a paper reads it back as that density.
#define DT_PRINT_REFERENCE_D_MAX 2.046f

// The log exposure of the paper from the corrected density D:
//   x = grade · K · (D - D_grey) - grade / 4 · log10(exposure / E_0) + (1 - grade / 4) · x_white
// Grade 4 prints one density of the film as one log exposure, as an enlarger does: K = 2.046 / 4.
// D_grey is the corrected density the default settings print at mid grey without a paper,
// log10(1 + 0.0755 - 0.18^(1/4) / 0.9245), and E_0 the default exposure, so that at grade 4 a paper prints it at mid
// grey too. x_white is the log exposure at which the paper prints the white, 90 %: the density printed there does
// not depend on the grade, which turns the contrast about the white, as it does without a paper. The exposure
// moves the film's densities before the grade, as it does without a paper too: a larger one prints lighter, by
// one log exposure per log10 at grade 4.
#define DT_PRINT_LOG_EXPOSURE_PER_GRADE (DT_PRINT_REFERENCE_D_MAX / 4.0f)
#define DT_PRINT_GREY_DENSITY -0.4306835f
#define DT_PRINT_EXPOSURE 0.9245f
#define DT_PRINT_WHITE 0.90f
// The density of a paper's ISO speed point, 0.6 over its base, which its curve starts from
#define DT_PRINT_SPEED_DENSITY 0.6f

// The paper black without a paper, which with a paper is 0: the print's own black, its D max
#define DT_PRINT_BLACK_WITHOUT_PAPER 0.0755f
// The paper grade at which a slide shows its densities as they are: the papers' normal grade. A slide's contrast
// is the grade over it, a factor on its densities that keeps the white.
#define DT_SLIDE_GRADE 4.0f
// Cibachrome's masking layer, between its blue and green sensitive layers, bleaches less of the yellow dye where
// the green and red layers were exposed (the Cibachrome materials as an Army manual describes them, SS0514, pages
// 5-10 and 5-11): the print's yellow layer takes (1 - k) D_blue + k D_green, its row summing to 1, so a neutral
// keeps its density. It offsets the magenta dye's absorption in the blue, which leaves the blues at 0.75 of the
// slide's chroma and the greens at 0.82. Nothing gives its strength: k is fitted on the Velvia IT8 printed
// spectrally through Classic's dyes and sensitivities, both curves together, to the slide's a*b* at the print's
// L*, CIEDE2000 over the colored patches: from 3.87 to 2.78 on the short curve, 4.41 to 3.66 on the soft one. The
// red layer's share fits within 0.02 of 0, and a free 3 × 3 gains 0.02 at most. doc/negadoctor.md, "Cibachrome's
// masking layer", has the measurements.
#define DT_CIBACHROME_MASK -0.254f
// The saturation a print on Cibachrome starts with, a look and not a measurement of the paper: no print of a target
// was there to measure. At 0 the print has less chroma than the slide, without a film above all, 0.8 of it on the
// short curve. The saturation that evens it runs from 0.04 to 0.28 with the film and the curve: 0.15 sits between
// them. doc/negadoctor.md, "The saturation a Cibachrome starts with", has the figures.
#define DT_CIBACHROME_SATURATION 0.15f

/**
 * @brief @p film when its matrices exist under @p lightsource: none under white light, and for a film or a light
 * this build does not know.
 */
dt_slide_film_t dt_slide_film_known(dt_scan_lightsource_t lightsource, dt_slide_film_t film);

/**
 * @brief The matrix that shows the scan of @p film under @p lightsource as the slide under D50, D_shown = M · D,
 * rows summing to 1: the identity when the film is not known there (dt_slide_film_known()).
 */
const float (*dt_slide_film_shown(dt_scan_lightsource_t lightsource, dt_slide_film_t film))[3];

/**
 * @brief The matrix that takes the scan of @p film under @p lightsource to the layers of Ilfochrome Classic,
 * D_paper = P · D, rows summing to 1: the identity when the film is not known there, the print then taking the
 * scan as it is.
 */
const float (*dt_slide_film_print(dt_scan_lightsource_t lightsource, dt_slide_film_t film))[3];

/**
 * @brief The matrix of @p paper's dyes on the print's channel densities, M · D, whose 10^-(M · D) is the print's
 * color in Rec. 2020 primaries, the paper white at D50, rows summing to 1: the identity for none, a MULTIGRADE
 * paper and a paper this build does not know, the print then showing its channels as Rec. 2020's primaries.
 */
const float (*dt_print_paper_dyes(dt_print_paper_t paper))[3];

/**
 * @brief The characteristic curve @p paper prints a neutral through: the amplitude, center and
 * 1 / (sigma sqrt 2) of each of its three normal CDFs of the log exposure, from the one that prints the mid grey,
 * 18 %. A flat curve at 0 D for none, a MULTIGRADE paper (dt_negadoctor_multigrade_curve()) and a paper this
 * build does not know.
 */
void dt_print_paper_curve(dt_print_paper_t paper, float amplitude[3], float center[3], float scale[3]);

#endif

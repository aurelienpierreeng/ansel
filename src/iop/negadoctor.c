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
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "caches/pixelpipe_cache_alloc.h"
#include "common/logging.h"
#include "common/module_versioning.h"
#include "common/opencl.h"
#include "develop/blend.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_math.h"
#include "develop/iop_profile.h"
#include "develop/tiling.h"
#include "iop/iop_api.h"
#include "iop/negadoctor/dodge.h"
#include "iop/negadoctor/film.h"
#include "iop/negadoctor/multigrade.h"
#include "math/matrices.h"
#include "math/openmp_maths.h"
#include "system/macros.h"
#include "system/mem_alloc.h"
#include "system/openmp.h"
#include "system/simd.h"
#include "system/target_clones.h"

#include <glib.h>
#include <math.h>
#include <stdlib.h>
#include "iop/negadoctor.h"

/** DOCUMENTATION
 *
 * This module allows to invert scanned negatives and simulate their print on paper, based on Kodak Cineon
 * densitometry algorithm. It is better than the old invert module because it takes into account the Dmax of the film
 * and allows white balance adjustments, as well as paper grade (gamma) simulation. It also allows density correction
 * in log space, to account for the exposure settings of the scanner. Finally, it is applied after input colour profiling,
 * which means the inversion happens after the scanner or the camera got color-corrected, while the old invert module
 * invert the RAW, non-demosaiced, file before any colour correction.
 *
 * References :
 *
 *  - https://www.kodak.com/uploadedfiles/motion/US_plugins_acrobat_en_motion_education_sensitometry_workbook.pdf
 *  - http://www.digital-intermediate.co.uk/film/pdf/Cineon.pdf
 *  - https://lists.gnu.org/archive/html/openexr-devel/2005-03/msg00009.html
 **/

DT_MODULE_INTROSPECTION(3, dt_iop_negadoctor_params_t)

#define THRESHOLD 2.3283064365386963e-10f // -32 EV

// The darkest neutral a print is computed for, 2^-24: 7.2 D, past any paper's D max
#define NEGADOCTOR_PAPER_FLOOR 5.9604645e-8f

// Split-grade, how precisely the shift is solved: 2^-20 of the gap between the emulsions' own
#define NEGADOCTOR_SPLIT_STEPS 20

// Rec. 2020 primaries, white at D50 (Bradford), to XYZ D50: the RGB the paper matrices print in
const dt_colormatrix_t dt_iop_negadoctor_rec2020_to_xyz_d50 = { { 0.6735155f, 0.1656973f, 0.1250829f, 0.0f },
                                                      { 0.2790590f, 0.6753180f, 0.0456230f, 0.0f },
                                                      { -0.0019324f, 0.0299778f, 0.7970592f, 0.0f } };


// A digital image printed as the color negative it would have made, on Cineon's aims: a negative of gamma 0.615,
// 0.43 D between the mid grey and the diffuse white at 90 %, its mid grey 0.75 D above the film base (codes 470
// and 95). Its transmission over the base is 10^-0.75 · (E / 0.18)^-0.615, E the image's linear value.
#define NEGADOCTOR_DIGITAL_GAMMA 0.6152f
#define NEGADOCTOR_DIGITAL_GREY 0.18f
#define NEGADOCTOR_DIGITAL_GREY_DENSITY 0.75f


typedef struct dt_iop_negadoctor_global_data_t
{
  int kernel_negadoctor;
} dt_iop_negadoctor_global_data_t;


dt_iop_negadoctor_dodge_params_t *dt_negadoctor_dodge_params(dt_iop_module_t *self)
{
  return &((dt_iop_negadoctor_params_t *)self->params)->dodge;
}


const char *name()
{
  return _("ne_gadoctor");
}

const char *aliases()
{
  return _("film|invert|negative|scan");
}

const char **description(struct dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("invert film negative scans and simulate printing on paper"),
                                      _("corrective and creative"),
                                      _("linear, RGB, display-referred"),
                                      _("non-linear, RGB"),
                                      _("non-linear, RGB, display-referred"));
}

int flags()
{
  // dodge and burn draws its shapes in the module's own mask group, without blending
  return IOP_FLAGS_INCLUDE_IN_STYLES | IOP_FLAGS_ALLOW_TILING | IOP_FLAGS_ONE_INSTANCE | IOP_FLAGS_INTERNAL_MASKS;
}


int default_group()
{
  return IOP_GROUP_FILM;
}


int default_colorspace(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

int legacy_params(dt_iop_module_t *self, const void *const old_params, const int old_version,
                  void *new_params, const int new_version)
{
  typedef struct dt_iop_negadoctor_params_v2_t
  {
    dt_iop_negadoctor_filmstock_t film_stock;
    float Dmin[4];
    float wb_high[4];
    float wb_low[4];
    float D_max;
    float offset;
    float black;
    float gamma;
    float soft_clip;
    float exposure;
  } dt_iop_negadoctor_params_v2_t;

  if(new_version != 3 || old_version < 1 || old_version > 3) return 1;

  dt_iop_negadoctor_params_t *n = (dt_iop_negadoctor_params_t *)new_params;
  const dt_iop_negadoctor_params_t *d = (dt_iop_negadoctor_params_t *)self->default_params;
  *n = *d; // start with a fresh copy of default parameters

  // Version 3 before the paper is version 3 without the trailing `paper`, `print`, `light`, `film` and `dodge`. The
  // history only hands a blob of the current version here when its size differs, so the edit keeps its v2 print,
  // with the channels as the working RGB's primaries, as it was made. Version 3 had three other sizes, with the paper
  // and the print but not the film, with the film but not the light, and without dodge and burn, which it cannot
  // tell from that one: it had not shipped, and loses its paper.
  if(old_version == 3)
  {
    memcpy(n, old_params, offsetof(dt_iop_negadoctor_params_t, paper));
    n->print = DT_NEGADOCTOR_PRINT_NONE;
    return 0;
  }

  // version 3 appends to version 2
  if(old_version == 2) memcpy(n, old_params, sizeof(dt_iop_negadoctor_params_v2_t));

  if(old_version == 1)
  {
    typedef struct dt_iop_negadoctor_params_v1_t
    {
      dt_iop_negadoctor_filmstock_t film_stock;
      dt_aligned_pixel_t Dmin;                // color of film substrate
      dt_aligned_pixel_t wb_high;             // white balance RGB coeffs (illuminant)
      dt_aligned_pixel_t wb_low;              // white balance RGB offsets (base light)
      float D_max;                            // max density of film
      float offset;                           // inversion offset
      float black;                            // display black level
      float gamma;                            // display gamma
      float soft_clip;                        // highlights roll-off
      float exposure;                         // extra exposure
    } dt_iop_negadoctor_params_v1_t;

    const dt_iop_negadoctor_params_v1_t *o = (const dt_iop_negadoctor_params_v1_t *)old_params;

    // WARNING: when copying the arrays in a for loop, gcc wrongly assumed
    //          that n and o were aligned and used AVX instructions for me,
    //          which segfaulted. let's hope this doesn't get optimized too much.
    n->film_stock = o->film_stock;
    n->Dmin[0] = o->Dmin[0];
    n->Dmin[1] = o->Dmin[1];
    n->Dmin[2] = o->Dmin[2];
    n->Dmin[3] = o->Dmin[3];
    n->wb_high[0] = o->wb_high[0];
    n->wb_high[1] = o->wb_high[1];
    n->wb_high[2] = o->wb_high[2];
    n->wb_high[3] = o->wb_high[3];
    n->wb_low[0] = o->wb_low[0];
    n->wb_low[1] = o->wb_low[1];
    n->wb_low[2] = o->wb_low[2];
    n->wb_low[3] = o->wb_low[3];
    n->D_max = o->D_max;
    n->offset = o->offset;
    n->black = o->black;
    n->gamma = o->gamma;
    n->soft_clip = o->soft_clip;
    n->exposure = o->exposure;
  }

  // older edits keep the shadows color cast that scales the bias, whose black points v2 would start from
  n->version = DT_NEGADOCTOR_V1;
  for(int c = 0; c < 4; c++) n->black_point[c] = n->offset * n->wb_low[c];
  // and the channels as the working RGB's primaries, which v1 has no other way to print
  n->print = DT_NEGADOCTOR_PRINT_NONE;
  return 0;
}


/* ------------------------------------------------------------------------------------------------------------
 * What the params print: the film, the paper and the way through them
 * ------------------------------------------------------------------------------------------------------------ */

inline gboolean dt_iop_negadoctor_digital(const dt_iop_negadoctor_params_t *const p)
{
  return p->film_stock == DT_FILMSTOCK_DIGITAL;
}

inline float dt_iop_negadoctor_layer_contrast(const dt_iop_negadoctor_params_t *const p, const int c)
{
  return (dt_iop_negadoctor_digital(p) && c < 3) ? 1.0f : p->wb_high[c];
}

inline float dt_iop_negadoctor_black_point(const dt_iop_negadoctor_params_t *const p, const int c)
{
  return (p->version == DT_NEGADOCTOR_V1) ? p->offset * p->wb_low[c] : p->black_point[c];
}

inline float dt_iop_negadoctor_black_point_unit(const dt_iop_negadoctor_params_t *const p)
{
  return (p->version == DT_NEGADOCTOR_V1 && p->film_stock != DT_FILMSTOCK_SLIDE) ? p->D_max
                                                                               : DT_PRINT_REFERENCE_D_MAX;
}

inline float dt_iop_negadoctor_print_density_scale(const dt_iop_negadoctor_params_t *const p)
{
  return (p->film_stock == DT_FILMSTOCK_SLIDE) ? dt_iop_negadoctor_black_point_unit(p) : 1.0f;
}

inline gboolean dt_iop_negadoctor_color_negative(const dt_iop_negadoctor_params_t *const p)
{
  return p->film_stock == DT_FILMSTOCK_COLOR || dt_iop_negadoctor_digital(p);
}


inline gboolean dt_iop_negadoctor_is_paper(const dt_print_paper_t paper)
{
  return paper > DT_PRINT_PAPER_NONE && paper < DT_PRINT_PAPER_ILFOCHROME_CLASSIC;
}

inline gboolean dt_iop_negadoctor_paper_dyes(const dt_iop_negadoctor_params_t *const p)
{
  return p->version == DT_NEGADOCTOR_V2 && dt_iop_negadoctor_color_negative(p) && p->print != DT_NEGADOCTOR_PRINT_NONE
         && dt_iop_negadoctor_is_paper(p->paper);
}

inline dt_negadoctor_multigrade_t dt_iop_negadoctor_multigrade(const dt_iop_negadoctor_params_t *const p)
{
  if(p->version != DT_NEGADOCTOR_V2 || p->film_stock != DT_FILMSTOCK_NB) return DT_NEGADOCTOR_MULTIGRADE_NONE;
  if(p->paper == DT_PRINT_PAPER_ILFORD_MULTIGRADE_FB_CLASSIC) return DT_NEGADOCTOR_MULTIGRADE_FB_CLASSIC;
  if(p->paper == DT_PRINT_PAPER_ILFORD_MULTIGRADE_RC_DELUXE) return DT_NEGADOCTOR_MULTIGRADE_RC_DELUXE;
  return DT_NEGADOCTOR_MULTIGRADE_NONE;
}

inline gboolean dt_iop_negadoctor_slide_print(const dt_iop_negadoctor_params_t *const p)
{
  return p->film_stock == DT_FILMSTOCK_SLIDE
         && (p->paper == DT_PRINT_PAPER_ILFOCHROME_CLASSIC
             || p->paper == DT_PRINT_PAPER_ILFOCHROME_CLASSIC_SOFT);
}

// The film whose matrices show or print this slide: none under white light, which the camera's input profile already
// sees as colors, and none for a film or a light this build does not know
static inline dt_slide_film_t _slide_film(const dt_iop_negadoctor_params_t *const p)
{
  return (p->film_stock == DT_FILMSTOCK_SLIDE) ? dt_slide_film_known(p->lightsource, p->film) : DT_SLIDE_FILM_NONE;
}

// Whether this slide is shown, not printed, through its film's dyes
static inline gboolean _slide_dyes(const dt_iop_negadoctor_params_t *const p)
{
  return _slide_film(p) != DT_SLIDE_FILM_NONE && !dt_iop_negadoctor_slide_print(p);
}

inline gboolean dt_iop_negadoctor_paper_mode(const dt_iop_negadoctor_params_t *const p)
{
  return (dt_iop_negadoctor_paper_dyes(p) && p->print == DT_NEGADOCTOR_PRINT_PAPER)
         || dt_iop_negadoctor_slide_print(p) || dt_iop_negadoctor_multigrade(p) != DT_NEGADOCTOR_MULTIGRADE_NONE;
}


/* ------------------------------------------------------------------------------------------------------------
 * The paper's curve, and the log exposure the print gives it
 * ------------------------------------------------------------------------------------------------------------ */

inline float dt_iop_negadoctor_paper_curve_density(const dt_iop_negadoctor_data_t *const d, const float x)
{
  float D = 0.0f;
  for(int k = 0; k < 3; k++)
    D += d->paper_amplitude[k] * (0.5f + 0.5f * erff((x - d->paper_center[k]) * d->paper_scale[k]));
  return D;
}

// The log exposure at which the paper prints a neutral of density D, from its curve, which rises on a negative
// paper and falls on a positive one: by bisection
static float _paper_log_exposure(const dt_iop_negadoctor_data_t *const d, const float D)
{
  float low = -10.0f;
  float high = 10.0f;
  const gboolean rises
      = dt_iop_negadoctor_paper_curve_density(d, high) > dt_iop_negadoctor_paper_curve_density(d, low);
  for(int k = 0; k < 48; k++)
  {
    const float mid = 0.5f * (low + high);
    if((dt_iop_negadoctor_paper_curve_density(d, mid) < D) == rises)
      low = mid;
    else
      high = mid;
  }
  return 0.5f * (low + high);
}

// The offset of the paper's log exposure at the grade, the contrast and the print exposure, x_white the log
// exposure of its white
static inline float _paper_offset(const float x_white, const float grade, const float contrast, const float exposure)
{
  return -contrast * DT_PRINT_GREY_DENSITY
         - 0.25f * grade * log10f(fmaxf(exposure, 1e-6f) / DT_PRINT_EXPOSURE) + (1.0f - 0.25f * grade) * x_white;
}

void dt_iop_negadoctor_paper_at_grade(dt_iop_negadoctor_data_t *const d, const float grade, const float exposure)
{
  d->paper_grade = grade;
  d->paper_white_gap = 0.0f;

  // A slide printed on Cibachrome prints its densities, unscaled, at its contrast, the grade over the normal one:
  // one density, one log exposure at 1. Its white, the densities its white points show at 0, prints at the paper's
  // white, which the exposure moves. The exposure moves the slide's densities before the contrast, as on a
  // negative's paper before the grade: the contrast turns the print about the white the exposure sets,
  // x = x_white + contrast · (layer + log10(exposure)), and dodge and burn moves it as the exposure does.
  if(d->slide_print)
  {
    d->paper_contrast = grade / DT_SLIDE_GRADE;
    d->paper_exposure = d->paper_white + d->paper_contrast * log10f(fmaxf(exposure, 1e-6f));
    d->dodge_scale = d->paper_contrast;
    return;
  }

  if(d->multigrade == DT_NEGADOCTOR_MULTIGRADE_NONE)
  {
    d->paper_contrast = d->paper_grade * DT_PRINT_LOG_EXPOSURE_PER_GRADE;
    d->paper_exposure = _paper_offset(d->paper_white, d->paper_grade, d->paper_contrast, exposure);
    d->dodge_scale = 0.25f * d->paper_grade;
    return;
  }

  // A MULTIGRADE paper takes the grade as a filter, which changes its curve and not the contrast of its log
  // exposure: the film prints one density, white balance included, as one log exposure, as an enlarger does, and
  // the filter gives the contrast. Each filter's log exposure moves by the gap between its white and filter 2's, so the
  // grade turns the print about the white as on the other papers: the white a filter prints at 90 % prints there
  // through every filter. Its emulsions take the filter's green and blue light in their own proportions:
  // emulsion[0] holds each one's share of green, emulsion[1] the contrast, exposure and scale of its log exposure.
  float light[2];
  float green_share[3];
  dt_negadoctor_multigrade_light(d->multigrade, DT_NEGADOCTOR_MULTIGRADE_GRADE_2, light);
  dt_negadoctor_multigrade_curve(d->multigrade, light, d->paper_amplitude, d->paper_center, d->paper_scale,
                                 green_share);
  const float normal_white = _paper_log_exposure(d, -log10f(DT_PRINT_WHITE));
  dt_negadoctor_multigrade_light(d->multigrade, grade, light);
  dt_negadoctor_multigrade_curve(d->multigrade, light, d->paper_amplitude, d->paper_center, d->paper_scale,
                                 green_share);
  d->paper_grade = 4.0f;
  d->paper_white = normal_white;
  d->paper_white_gap = _paper_log_exposure(d, -log10f(DT_PRINT_WHITE)) - normal_white;
  d->paper_contrast = DT_PRINT_REFERENCE_D_MAX;
  d->paper_exposure = _paper_offset(d->paper_white, d->paper_grade, d->paper_contrast, exposure) + d->paper_white_gap;
  d->dodge_scale = 0.25f * d->paper_grade;

  for(int i = 0; i < 3; i++) d->emulsion[0][i] = green_share[i];
  d->emulsion[0][3] = 1.0f;
  d->emulsion[1][0] = d->paper_contrast;
  d->emulsion[1][1] = d->paper_exposure;
  d->emulsion[1][2] = d->dodge_scale;
  d->emulsion[1][3] = 0.0f;
}


inline float dt_iop_negadoctor_unglossed(const float print, const float soft_clip)
{
  return (print > soft_clip) ? soft_clip - (1.0f - soft_clip) * logf(1.0f - (print - soft_clip) / (1.0f - soft_clip))
                             : print;
}

inline float dt_iop_negadoctor_log_pivot(const dt_iop_negadoctor_params_t *const p, const float gamma)
{
  if(p->version != DT_NEGADOCTOR_V2 || dt_iop_negadoctor_paper_mode(p)) return 0.0f;
  const float normal = (p->film_stock == DT_FILMSTOCK_SLIDE) ? 1.0f : DT_SLIDE_GRADE;
  return log10f(dt_iop_negadoctor_unglossed(NEGADOCTOR_WHITE_PRINT, p->soft_clip)) * (1.0f / gamma - 1.0f / normal);
}


void dt_iop_negadoctor_data_from_params(const dt_iop_negadoctor_params_t *const p, dt_iop_negadoctor_data_t *const d)
{
  // the densities as fractions of their unit, wb_high[c] · (black_point[c] − D / unit), counted in D on a slide
  const gboolean slide = (p->film_stock == DT_FILMSTOCK_SLIDE);
  const gboolean v2 = (p->version == DT_NEGADOCTOR_V2);
  const float density_scale = dt_iop_negadoctor_print_density_scale(p);

  // keep WB_high even in B&W mode to apply sepia or warm tone look
  // but premultiply it aheard with the unit to spare one div per pixel
  for(size_t c = 0; c < 4; c++)
    d->wb_high[c] = dt_iop_negadoctor_layer_contrast(p, c) / dt_iop_negadoctor_black_point_unit(p) * density_scale;

  for(size_t c = 0; c < 4; c++)
    d->offset[c] = dt_iop_negadoctor_layer_contrast(p, c) * dt_iop_negadoctor_black_point(p, c) * density_scale;

  // ensure we use a monochrome Dmin for B&W film; a digital image's virtual negative is read over its own base
  for(size_t c = 0; c < 4; c++)
  {
    const size_t mono = (p->film_stock == DT_FILMSTOCK_NB) ? 0 : c;
    d->Dmin[c] = dt_iop_negadoctor_digital(p) ? 1.0f : p->Dmin[mono];
  }
  d->input_power = dt_iop_negadoctor_digital(p) ? -NEGADOCTOR_DIGITAL_GAMMA : 1.0f;
  d->input_gain = dt_iop_negadoctor_digital(p) ? powf(10.0f, -NEGADOCTOR_DIGITAL_GREY_DENSITY)
                                    * powf(NEGADOCTOR_DIGITAL_GREY, NEGADOCTOR_DIGITAL_GAMMA)
                              : 1.0f;

  // The print, rewritten for FMA as -(exposure · 10^corrected + black). A slide is viewed, not printed: it shows
  // the light through it, exposure · 10^-D, its black points the densities shown at white. Its black takes a veil off that light and keeps the white. Its contrast, the
  // grade over the normal one, raises that light to its power: it scales the densities about the white.
  // grades below 1 are a MULTIGRADE paper's filters below 00; without one, grade 1 is the softest
  const float grade
      = (dt_iop_negadoctor_multigrade(p) != DT_NEGADOCTOR_MULTIGRADE_NONE) ? p->gamma : fmaxf(p->gamma, 1.0f);
  d->gamma = slide ? grade / DT_SLIDE_GRADE : grade;
  // in v2 without a paper, the grade turns the print about the white (dt_iop_negadoctor_log_pivot())
  const float exposure = p->exposure * powf(10.0f, dt_iop_negadoctor_log_pivot(p, d->gamma));
  const float light = exposure / (1.0f - p->black);
  d->exposure = slide ? -light : exposure;
  d->black = slide ? light * p->black : -exposure * (1.0f + p->black);

  // highlights soft clip
  d->soft_clip = p->soft_clip;
  d->soft_clip_comp = 1.0f - p->soft_clip;

  // v2 keeps its saturation in the field v1 uses for the bias: 0 raises the channels' ratios to the grade, as
  // v1 always does, -1 drops them, +1 doubles their power
  d->color_gamma = (p->version == DT_NEGADOCTOR_V2) ? d->gamma * (1.0f + p->offset) : d->gamma;

  // A paper's curve and dyes in v2 on a color negative, or its dyes alone; a black and white negative keeps its
  // toning, and prints on a MULTIGRADE paper through its curve alone.
  // A slide's film dyes take the paper's dyes' place, after its contrast; a slide printed takes the paper's, its
  // film taking the scan to the paper's layers first, both computed for the light it is scanned under.
  d->paper = dt_iop_negadoctor_paper_mode(p);
  // Dodge and burn multiplies the light: on a paper, its log exposure takes it; without one, it moves the corrected
  // density, on the scale v2 reads a negative's
  d->shift_scale = (d->paper || slide || !v2) ? 1.0f : 1.0f / DT_PRINT_REFERENCE_D_MAX;
  d->dyes = (dt_iop_negadoctor_paper_dyes(p) && !d->paper) || _slide_dyes(p);
  d->slide_print = dt_iop_negadoctor_slide_print(p);
  d->multigrade = dt_iop_negadoctor_multigrade(p);

  const dt_slide_film_t film = _slide_film(p);
  const dt_print_paper_t paper_dyes
      = (dt_iop_negadoctor_paper_dyes(p) || d->slide_print) ? p->paper : DT_PRINT_PAPER_NONE;
  const float(*const dyes)[3]
      = _slide_dyes(p) ? dt_slide_film_shown(p->lightsource, film) : dt_print_paper_dyes(paper_dyes);
  const float(*const printed)[3] = dt_slide_film_print(p->lightsource, d->slide_print ? film : DT_SLIDE_FILM_NONE);
  for(int i = 0; i < 4; i++)
    for(int j = 0; j < 4; j++)
    {
      d->paper_density[i][j] = (i < 3 && j < 3) ? dyes[i][j] : 0.0f;
      d->print_density[i][j] = (i < 3 && j < 3) ? printed[i][j] : 0.0f;
    }
  // Cibachrome's dyes through its mask, M · K, K the identity with its yellow row (0, k, 1 - k)
  if(d->slide_print)
    for(int i = 0; i < 3; i++)
    {
      d->paper_density[i][1] += DT_CIBACHROME_MASK * d->paper_density[i][2];
      d->paper_density[i][2] *= 1.0f - DT_CIBACHROME_MASK;
    }

  // a MULTIGRADE paper's curve depends on the filter: dt_iop_negadoctor_paper_at_grade() sets it
  const dt_print_paper_t curve
      = (d->paper && d->multigrade == DT_NEGADOCTOR_MULTIGRADE_NONE) ? p->paper : DT_PRINT_PAPER_NONE;
  dt_print_paper_curve(curve, d->paper_amplitude, d->paper_center, d->paper_scale);
  d->paper_amplitude[3] = 0.0f;
  d->paper_center[3] = 0.0f;
  d->paper_scale[3] = 1.0f;
  d->paper_white = d->paper ? _paper_log_exposure(d, -log10f(DT_PRINT_WHITE)) : 0.0f;
  dt_iop_negadoctor_paper_at_grade(d, grade, p->exposure);
  d->paper_saturation = 1.0f + p->offset;
  d->paper_black = p->black;

  // Dodge and burn multiplies the light a layer gets, as the print exposure does: on a negative's paper, its log
  // exposure moves with the grade about the white (_paper_offset), and with the exposure's sign, which lightens
  // the print as the light falls; a slide's on Cibachrome with its contrast, as the exposure moves it. Without a
  // paper, the light shifts the corrected density before the print. _paper_at_grade() set both papers'.
  d->dodge = p->dodge;

  // Split-grade: the paper as two emulsions, a soft and a hard one, lit by a filter in its own shares, each share
  // doubled so that at equal shares each gets the print's light. Each emulsion is the paper at its own grade
  // about the paper's speed point, the log exposure at which it prints a density of 0.6, as multigrade filters
  // of the normal range keep their speed there: a hard emulsion stays white in the highlights longer and
  // blackens sooner. Without a paper the density has no toe to turn about: each emulsion is the print at its
  // grade. A MULTIGRADE paper has its own three emulsions, which the filters' green and blue light take in
  // their proportions: dt_iop_negadoctor_paper_at_grade() set them.
  d->grade = grade;
  d->dodge_split = dt_negadoctor_dodge_split(&p->dodge, d->multigrade, grade);
  if(d->multigrade != DT_NEGADOCTOR_MULTIGRADE_NONE) return;
  float share[2];
  dt_negadoctor_dodge_emulsions(DT_NEGADOCTOR_MULTIGRADE_NONE, grade, share);
  const float speed_point = d->paper ? _paper_log_exposure(d, DT_PRINT_SPEED_DENSITY) : 0.0f;
  // which way the density goes as the light's shift grows, for the solver: a pixel where both emulsions are
  // already black, or white, cannot tell it. The scale on the shift is positive: on a paper, the way of its
  // curve; without one, the sign of the exposure, the density being -log10(-(exposure · 10^(corrected + shift)
  // + black)).
  const gboolean paper_rises = dt_iop_negadoctor_paper_curve_density(d, speed_point + 1.0f)
                               > dt_iop_negadoctor_paper_curve_density(d, speed_point - 1.0f);
  const gboolean density_rises = d->paper ? paper_rises : d->exposure > 0.0f;
  const float rises = density_rises ? 1.0f : 0.0f;
  for(int e = 0; e < 2; e++)
  {
    const float ratio = (e ? NEGADOCTOR_DODGE_HARD_GRADE : NEGADOCTOR_DODGE_SOFT_GRADE) / grade;
    const float lit = log10f(2.0f * share[e]);
    float *const emulsion = d->emulsion[e];
    emulsion[3] = rises;
    if(d->paper)
    {
      // x_e = speed point + ratio · (x + scale · lit - speed point), x the print's log exposure
      emulsion[0] = ratio * d->paper_contrast;
      emulsion[1] = (1.0f - ratio) * speed_point + ratio * (d->paper_exposure + d->dodge_scale * lit);
      emulsion[2] = ratio * d->dodge_scale;
    }
    else
    {
      emulsion[0] = ratio * d->gamma;
      emulsion[1] = d->shift_scale * lit;
      emulsion[2] = 0.0f;
    }
  }
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  dt_iop_negadoctor_data_from_params((const dt_iop_negadoctor_params_t *)p1, (dt_iop_negadoctor_data_t *)piece->data);
}


/* ------------------------------------------------------------------------------------------------------------
 * The pixels: what process() and process_cl() compute, and the pickers solve against
 * ------------------------------------------------------------------------------------------------------------ */

inline float dt_iop_negadoctor_scan_value(const dt_iop_negadoctor_data_t *const d, const float v)
{
  const float clamped = fmaxf(v, THRESHOLD);
  return (d->input_power == 1.0f) ? clamped : d->input_gain * powf(clamped, d->input_power);
}


// The density the two emulsions of a paper print together, log10 of the factors on their light ls and lh. On a
// MULTIGRADE paper, those on the green and the blue light, which each of its three emulsions takes in its own
// proportions.
static inline float _paper_emulsions(const dt_iop_negadoctor_data_t *const d, const float layer, const float ls,
                                     const float lh)
{
  if(d->multigrade != DT_NEGADOCTOR_MULTIGRADE_NONE)
  {
    const float x = d->emulsion[1][0] * layer + d->emulsion[1][1];
    const float green = fast_exp10f(ls);
    const float blue = fast_exp10f(lh);
    float D = 0.0f;
    for(int k = 0; k < 3; k++)
    {
      const float light = log10f(d->emulsion[0][k] * green + (1.0f - d->emulsion[0][k]) * blue);
      D += d->paper_amplitude[k]
           * (0.5f + 0.5f * erff((x + d->emulsion[1][2] * light - d->paper_center[k]) * d->paper_scale[k]));
    }
    return D;
  }
  return dt_iop_negadoctor_paper_curve_density(d, d->emulsion[0][0] * layer + d->emulsion[0][1]
                                                      + d->emulsion[0][2] * ls)
         + dt_iop_negadoctor_paper_curve_density(d, d->emulsion[1][0] * layer + d->emulsion[1][1]
                                                        + d->emulsion[1][2] * lh);
}

// The density without a paper, its grade aside, of the light through the corrected density moved by s
static inline float _light_density(const dt_iop_negadoctor_data_t *const d, const float corrected, const float s)
{
  return -log10f(fmaxf(-(d->exposure * fast_exp10f(corrected + s) + d->black), NEGADOCTOR_PAPER_FLOOR));
}

static inline float _light_emulsions(const dt_iop_negadoctor_data_t *const d, const float corrected, const float ls,
                                     const float lh)
{
  return d->emulsion[0][0] * _light_density(d, corrected, ls + d->emulsion[0][1])
         + d->emulsion[1][0] * _light_density(d, corrected, lh + d->emulsion[1][1]);
}

// Split-grade: the shift of the log light that prints, at the print's grade, what the two emulsions print with
// their own light. Both darken alike as the light grows, or both lighten, the way emulsion[0][3] says, so the
// shift lies between theirs: by bisection. Where they get the same light, it is theirs, and the print is the one
// of a single grade.
static inline float _split_shift(const dt_iop_negadoctor_data_t *const d, const gboolean paper, const float v,
                                 const float ls, const float lh)
{
  if(ls == lh) return ls;
  float low = fminf(ls, lh);
  float high = fmaxf(ls, lh);
  const float target = paper ? _paper_emulsions(d, v, ls, lh) : _light_emulsions(d, v, ls, lh);
  const gboolean rises = d->emulsion[0][3] > 0.0f;
  for(int k = 0; k < NEGADOCTOR_SPLIT_STEPS; k++)
  {
    const float mid = 0.5f * (low + high);
    const float density = paper ? _paper_emulsions(d, v, mid, mid) : _light_emulsions(d, v, mid, mid);
    if((density < target) == rises)
      low = mid;
    else
      high = mid;
  }
  return 0.5f * (low + high);
}

inline float dt_iop_negadoctor_dye_density(const dt_iop_negadoctor_data_t *const d, const dt_aligned_pixel_t D,
                                           const int c)
{
  return d->paper_density[c][0] * D[0] + d->paper_density[c][1] * D[1] + d->paper_density[c][2] * D[2];
}

inline void dt_iop_negadoctor_paper_print(const dt_iop_negadoctor_data_t *const d, const dt_aligned_pixel_t corrected,
                                          const dt_aligned_pixel_t shift, const float *const shift_hard,
                                          dt_aligned_pixel_t print)
{
  dt_aligned_pixel_t D = { 0.0f, 0.0f, 0.0f, 0.0f };
  for(int c = 0; c < 3; c++)
  {
    const float layer = d->print_density[c][0] * corrected[0] + d->print_density[c][1] * corrected[1]
                        + d->print_density[c][2] * corrected[2];
    // split-grade, shift being the soft emulsion's light: the shift of the light at the print's grade
    const float s = IS_NULL_PTR(shift_hard) ? shift[c] : _split_shift(d, TRUE, layer, shift[c], shift_hard[c]);
    D[c] = dt_iop_negadoctor_paper_curve_density(d, d->paper_contrast * layer + d->paper_exposure
                                                        + d->dodge_scale * s);
  }

  if(d->paper_saturation != 1.0f)
  {
    float grey = 0.0f;
    for(int c = 0; c < 3; c++) grey += dt_iop_negadoctor_rec2020_to_xyz_d50[1][c] * fast_exp10f(-D[c]);
    const float neutral = -log10f(fmaxf(grey, NEGADOCTOR_PAPER_FLOOR));
    for(int c = 0; c < 3; c++) D[c] = neutral + d->paper_saturation * (D[c] - neutral);
  }

  for(int c = 0; c < 3; c++)
    print[c] = fmaxf(
        (fast_exp10f(-dt_iop_negadoctor_dye_density(d, D, c)) + d->paper_black) / (1.0f + d->paper_black), 0.0f);
  print[3] = 0.0f;
}

// The luminance weights of the print's RGB: Rec. 2020's through a paper's dyes, else the pipe's working RGB's,
// Rec. 2020's when it is not a matrix profile
static void _print_luminance(const dt_dev_pixelpipe_t *const pipe, const dt_iop_negadoctor_data_t *const d,
                             dt_aligned_pixel_t luminance)
{
  const dt_iop_order_iccprofile_info_t *const work_profile = dt_ioppr_get_pipe_work_profile_info(pipe);
  const gboolean matrix = !d->paper && !d->dyes && !IS_NULL_PTR(work_profile) && !isnan(work_profile->matrix_in[0][0]);
  for(int c = 0; c < 3; c++)
    luminance[c] = matrix ? work_profile->matrix_in[1][c] : dt_iop_negadoctor_rec2020_to_xyz_d50[1][c];
  luminance[3] = 0.0f;
}

// The paper's Rec. 2020 to the pipe's working RGB: none when that is linear Rec. 2020 or not a matrix profile
static void _paper_to_work(const dt_dev_pixelpipe_t *const pipe, dt_colormatrix_t to_work)
{
  const dt_iop_order_iccprofile_info_t *const work_profile = dt_ioppr_get_pipe_work_profile_info(pipe);
  const gboolean convert = !IS_NULL_PTR(work_profile) && !isnan(work_profile->matrix_in[0][0])
                           && work_profile->type != DT_COLORSPACE_LIN_REC2020;
  for(int i = 0; i < 4; i++)
    for(int j = 0; j < 4; j++) to_work[i][j] = (i == j && i < 3) ? 1.0f : 0.0f;
  // XYZ D50 to the working RGB after Rec. 2020 to XYZ D50
  if(convert) mat3SSEmul(to_work, work_profile->matrix_out, dt_iop_negadoctor_rec2020_to_xyz_d50);
}


__DT_CLONE_TARGETS__
int process(struct dt_iop_module_t *const self, const dt_dev_pixelpipe_t *const pipe,
            const dt_dev_pixelpipe_iop_t *const piece, const void *const restrict ivoid,
            void *const restrict ovoid)
{
  const dt_iop_roi_t *const restrict roi_out = &piece->roi_out;
  const dt_iop_negadoctor_data_t *const d = piece->data;
  const float *const restrict in = (float *)ivoid;
  float *const restrict out = (float *)ovoid;
  // Dodge and burn: log10 of the factor on the light of each layer, written in the output, which each pixel reads
  // before it writes its own. A shape of its own grade lights the hard emulsion apart: the output then holds the
  // soft one's light, and a map of its own the hard one's.
  const size_t npixels = (size_t)roi_out->height * roi_out->width;
  float *hard = NULL;
  if(d->dodge_split && dt_negadoctor_dodge_has_shapes(pipe, piece))
  {
    hard = dt_pixelpipe_cache_alloc_align_float(4 * npixels, pipe);
    if(IS_NULL_PTR(hard)) return 1;
  }
  const int dodged = dt_negadoctor_dodge_map(self, pipe, piece, in, &d->dodge, d->multigrade, d->grade, out, hard);
  if(dodged < 0)
  {
    dt_pixelpipe_cache_free_align(hard);
    return 1;
  }
  const float *const restrict shift_hard_map = (dodged > 0) ? hard : NULL;
  // Without a paper, the paper grade raises the luminance of the print to its power, and the ratios of the channels
  // to the luminance to color_gamma: at color_gamma = gamma this is each channel raised to gamma.
  const gboolean saturate = (d->color_gamma != d->gamma);
  dt_aligned_pixel_t luminance;
  _print_luminance(pipe, d, luminance);
  dt_colormatrix_t to_work;
  _paper_to_work(pipe, to_work);
  const gboolean paper = d->paper;
  const gboolean dyes = d->dyes;

  __OMP_FOR_SIMD__(aligned(in, out:64))
  for(size_t k = 0; k < 4 * npixels; k += 4)
  {
    const float *const restrict pix_in = in + k;
    float *const restrict pix_out = out + k;
    const float *const restrict Dmin = __builtin_assume_aligned(d->Dmin, 16);

    dt_aligned_pixel_t corrected_de;
    dt_aligned_pixel_t shift;
    for(size_t c = 0; c < 4; c++)
    {
      // Convert transmission to density using Dmin as a fulcrum
      const float density = - log10f(Dmin[c] / dt_iop_negadoctor_scan_value(d, pix_in[c]));

      // Correct density in log space
      corrected_de[c] = d->wb_high[c] * density + d->offset[c];
      shift[c] = dodged ? d->shift_scale * pix_out[c] : 0.0f;
    }
    const float *const shift_hard = IS_NULL_PTR(shift_hard_map) ? NULL : shift_hard_map + k;
    // without a paper, split-grade gives the light of the print's grade here
    if(!paper && !IS_NULL_PTR(shift_hard))
      for(size_t c = 0; c < 3; c++)
        shift[c] = _split_shift(d, FALSE, corrected_de[c], shift[c], d->shift_scale * shift_hard[c]);

    dt_aligned_pixel_t print = { 0.0f, 0.0f, 0.0f, 0.0f };
    if(paper) dt_iop_negadoctor_paper_print(d, corrected_de, shift, shift_hard, print);

    // Without a paper, print density : ((1 - 10^corrected_de + black) * exposure)^gamma rewritten for FMA. Each
    // step below is its own branch, which a paper skips.
    dt_aligned_pixel_t print_linear = { 0.0f, 0.0f, 0.0f, 0.0f };
    if(!paper)
      for(size_t c = 0; c < 4; c++)
        print_linear[c] = fmaxf(-(d->exposure * fast_exp10f(corrected_de[c] + shift[c]) + d->black), 0.0f);

    // note : the print is always >= 0
    if(!paper && !saturate)
      for(size_t c = 0; c < 4; c++) print[c] = powf(print_linear[c], d->gamma);

    // the grade on the luminance, color_gamma on the channels' ratios to it; a black luminance prints black
    const float grey = luminance[0] * print_linear[0] + luminance[1] * print_linear[1] + luminance[2] * print_linear[2];
    if(!paper && saturate && grey > 0.0f)
    {
      const float grey_gamma = powf(grey, d->gamma);
      for(size_t c = 0; c < 4; c++) print[c] = grey_gamma * powf(print_linear[c] / grey, d->color_gamma);
    }

    // The paper's dyes alone, without its curve, 10^-(M . D) on the print's channel densities, before the gloss,
    // which is the surface's. The floor, 2^-24, is 7.2 D, past any paper's D max.
    if(dyes)
    {
      dt_aligned_pixel_t D = { 0.0f, 0.0f, 0.0f, 0.0f };
      for(int c = 0; c < 3; c++) D[c] = -log10f(fmaxf(print[c], NEGADOCTOR_PAPER_FLOOR));
      for(int c = 0; c < 3; c++) print[c] = fast_exp10f(-dt_iop_negadoctor_dye_density(d, D, c));
    }

    // Compress highlights. from https://lists.gnu.org/archive/html/openexr-devel/2005-03/msg00009.html
    // A paper's curve has its own toe, which takes the highlights to its white: no gloss.
    dt_aligned_pixel_t glossed;
    for(size_t c = 0; c < 4; c++)
      glossed[c] = (!paper && print[c] > d->soft_clip)
                       ? d->soft_clip + (1.0f - fast_expf(-(print[c] - d->soft_clip) / d->soft_clip_comp)) * d->soft_clip_comp
                       : print[c];

    // the paper's Rec. 2020 to the working RGB
    for(size_t c = 0; c < 4; c++)
      pix_out[c] = ((paper || dyes) && c < 3)
                       ? to_work[c][0] * glossed[0] + to_work[c][1] * glossed[1] + to_work[c][2] * glossed[2]
                       : glossed[c];
  }

  dt_pixelpipe_cache_free_align(hard);
  if(pipe->mask_display & DT_DEV_PIXELPIPE_DISPLAY_MASK)
    dt_iop_alpha_copy(ivoid, ovoid, roi_out->width, roi_out->height);
  return 0;
}


#ifdef HAVE_OPENCL
int process_cl(struct dt_iop_module_t *const self, const dt_dev_pixelpipe_t *const pipe,
               const dt_dev_pixelpipe_iop_t *const piece, cl_mem dev_in, cl_mem dev_out)
{
  const dt_iop_roi_t *const restrict roi_in = &piece->roi_in;
  const dt_iop_negadoctor_data_t *const d = (dt_iop_negadoctor_data_t *)piece->data;
  const dt_iop_negadoctor_global_data_t *const gd = (dt_iop_negadoctor_global_data_t *)self->global_data;

  cl_int err = -999;

  const int devid = pipe->devid;
  const int width = roi_in->width;
  const int height = roi_in->height;

  size_t sizes[] = { ROUNDUPDWD(width, devid), ROUNDUPDHT(height, devid), 1 };
  dt_aligned_pixel_t luminance;
  _print_luminance(pipe, d, luminance);
  dt_colormatrix_t to_work;
  _paper_to_work(pipe, to_work);
  // 2 on a MULTIGRADE paper, whose split-grade takes the green and the blue light
  const int paper = d->paper ? 1 + (d->multigrade != DT_NEGADOCTOR_MULTIGRADE_NONE) : 0;
  const int dyes = d->dyes;

  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 0, sizeof(cl_mem), &dev_in);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 1, sizeof(cl_mem), &dev_out);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 2, sizeof(int), &width);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 3, sizeof(int), &height);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 4, 4 * sizeof(float), &d->Dmin);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 5, 4 * sizeof(float), &d->wb_high);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 6, 4 * sizeof(float), &d->offset);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 7, sizeof(float), &d->exposure);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 8, sizeof(float), &d->black);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 9, sizeof(float), &d->gamma);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 10, sizeof(float), &d->soft_clip);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 11, sizeof(float), &d->soft_clip_comp);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 12, 4 * sizeof(float), &luminance);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 13, sizeof(float), &d->color_gamma);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 14, sizeof(int), &paper);
  for(int c = 0; c < 3; c++)
  {
    dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 15 + c, 4 * sizeof(float), d->paper_density[c]);
    dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 18 + c, 4 * sizeof(float), to_work[c]);
  }
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 21, 4 * sizeof(float), &d->paper_amplitude);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 22, 4 * sizeof(float), &d->paper_center);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 23, 4 * sizeof(float), &d->paper_scale);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 24, sizeof(float), &d->paper_contrast);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 25, sizeof(float), &d->paper_exposure);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 26, sizeof(float), &d->paper_saturation);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 27, sizeof(float), &d->paper_black);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 28, sizeof(int), &dyes);
  for(int c = 0; c < 3; c++)
    dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 29 + c, 4 * sizeof(float), d->print_density[c]);

  // Dodge and burn's map is drawn on the CPU, as the masks are, and read by the kernel: without a shape here,
  // the input stands in for it, unread. A shape of its own grade lights the hard emulsion apart, in a map of
  // its own: dodged is then 2.
  cl_mem dev_dodge = NULL;
  cl_mem dev_hard = NULL;
  int dodged = 0;
  if(dt_negadoctor_dodge_has_shapes(pipe, piece))
  {
    const size_t npixels = (size_t)width * height;
    float *map = dt_pixelpipe_cache_alloc_align_float(4 * npixels, pipe);
    float *hard = d->dodge_split ? dt_pixelpipe_cache_alloc_align_float(4 * npixels, pipe) : NULL;
    // the scan, read back for the feathering of the contours, which it guides
    const gboolean guided = ((const dt_develop_blend_params_t *)piece->blendop_data)->feathering_radius > 0.0f;
    float *guide = guided ? dt_pixelpipe_cache_alloc_align_float(4 * npixels, pipe) : NULL;
    if(IS_NULL_PTR(map) || (d->dodge_split && IS_NULL_PTR(hard)) || (guided && IS_NULL_PTR(guide))
       || (guided
           && dt_opencl_copy_device_to_host(devid, guide, dev_in, width, height, 4 * sizeof(float))
                  != CL_SUCCESS))
    {
      dt_pixelpipe_cache_free_align(map);
      dt_pixelpipe_cache_free_align(hard);
      dt_pixelpipe_cache_free_align(guide);
      goto error;
    }
    dodged = dt_negadoctor_dodge_map(self, pipe, piece, guide, &d->dodge, d->multigrade, d->grade, map, hard);
    dt_pixelpipe_cache_free_align(guide);
    if(dodged > 0) dev_dodge = dt_opencl_copy_host_to_device(devid, map, width, height, 4 * sizeof(float));
    if(dodged > 0 && !IS_NULL_PTR(hard))
    {
      dev_hard = dt_opencl_copy_host_to_device(devid, hard, width, height, 4 * sizeof(float));
      dodged = 2;
    }
    dt_pixelpipe_cache_free_align(map);
    dt_pixelpipe_cache_free_align(hard);
    if(dodged < 0 || (dodged > 0 && IS_NULL_PTR(dev_dodge)) || (dodged == 2 && IS_NULL_PTR(dev_hard)))
    {
      dt_opencl_release_mem_object(dev_dodge);
      dt_opencl_release_mem_object(dev_hard);
      goto error;
    }
  }
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 32, sizeof(cl_mem), dodged ? &dev_dodge : &dev_in);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 33, sizeof(int), &dodged);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 34, sizeof(float), &d->dodge_scale);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 35, sizeof(cl_mem), (dodged == 2) ? &dev_hard : &dev_in);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 36, 4 * sizeof(float), d->emulsion[0]);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 37, 4 * sizeof(float), d->emulsion[1]);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 38, sizeof(float), &d->shift_scale);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 39, sizeof(float), &d->input_power);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 40, sizeof(float), &d->input_gain);

  err = dt_opencl_enqueue_kernel_2d(devid, gd->kernel_negadoctor, sizes);
  dt_opencl_release_mem_object(dev_dodge);
  dt_opencl_release_mem_object(dev_hard);
  if(err != CL_SUCCESS) goto error;
  return TRUE;

error:
  dt_print(DT_DEBUG_OPENCL, "[opencl_negadoctor] couldn't enqueue kernel! %d\n", err);
  return FALSE;
}
#endif


void init(dt_iop_module_t *module)
{
  dt_iop_default_init(module);

  dt_iop_negadoctor_params_t *d = module->default_params;

  d->Dmin[0] = 1.00f;
  d->Dmin[1] = 0.45f;
  d->Dmin[2] = 0.25f;
}


void init_global(dt_iop_module_so_t *module)
{
  dt_iop_negadoctor_global_data_t *gd
      = (dt_iop_negadoctor_global_data_t *)calloc(1, sizeof(dt_iop_negadoctor_global_data_t));
  if(IS_NULL_PTR(gd)) return;

  module->data = gd;
  const int program = 30; // negadoctor.cl, from programs.conf
  gd->kernel_negadoctor = dt_opencl_create_kernel(program, "negadoctor");
}

void cleanup_global(dt_iop_module_so_t *module)
{
  dt_iop_negadoctor_global_data_t *gd = module->data;
  dt_opencl_free_kernel(gd->kernel_negadoctor);
  dt_free(module->data);
}

void init_pipe(struct dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  piece->data = dt_calloc_align(sizeof(dt_iop_negadoctor_data_t));
  piece->data_size = sizeof(dt_iop_negadoctor_data_t);
}

void cleanup_pipe(struct dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_free_align(piece->data);
  piece->data = NULL;
}

void tiling_callback(struct dt_iop_module_t *self __attribute__((unused)), const struct dt_dev_pixelpipe_t *pipe,
                     const struct dt_dev_pixelpipe_iop_t *piece, struct dt_develop_tiling_t *tiling)
{
  // the input and the output, the map of dodge and burn written in the output, and a shape's mask, a quarter of
  // a buffer; on the GPU the map on the host while it is uploaded, then on the device. Split-grade adds the hard
  // emulsion's map, on the host and on the device. The contours add a copy of the mask, and reach beyond a tile:
  // the guided filter averages twice over a window of twice the feathering radius, the blur reaches 4 sigma.
  const dt_iop_negadoctor_data_t *const d = (const dt_iop_negadoctor_data_t *)piece->data;
  const gboolean dodged = dt_negadoctor_dodge_has_shapes(pipe, piece);
  const float split = (dodged && d->dodge_split) ? 1.0f : 0.0f;
  const dt_develop_blend_params_t *const bp = (const dt_develop_blend_params_t *)piece->blendop_data;
  const float reach = dodged ? 4.0f * (bp->feathering_radius + bp->blur_radius) * piece->roi_out.scale : 0.0f;
  tiling->factor = (dodged ? 2.25f : 2.0f) + split + ((reach > 0.0f) ? 0.25f : 0.0f);
  tiling->factor_cl = (dodged ? 3.0f : 2.0f) + split;
  tiling->maxbuf = 1.0f;
  tiling->maxbuf_cl = 1.0f;
  tiling->overhead = 0;
  tiling->overlap = ceilf(reach);
  tiling->xalign = 1;
  tiling->yalign = 1;
}


// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

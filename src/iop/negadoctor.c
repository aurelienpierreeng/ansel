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
#include "common/conf.h"
#endif

#include "widgets/bauhaus.h"
#include "system/macros.h"
#include "system/openmp.h"
#include "system/target_clones.h"
#include "system/mem_alloc.h"
#include "system/simd.h"
#include "common/logging.h"
#include "common/module_versioning.h"
#include "common/opencl.h"
#include "control/control.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_math.h"
#include "develop/imageop_gui.h"
#include "develop/iop_profile.h"
#include "math/matrices.h"
#include "math/openmp_maths.h"

#include "gui/presets.h"
#include "gui/bauhaus_conf.h"
#include "gui/color_picker_proxy.h"
#include "iop/iop_api.h"

#include <glib.h>
#include <math.h>
#include <stdlib.h>
#include "widgets/collapsible_section.h"
#include "widgets/label.h"
#include "widgets/notebook.h"
#include "widgets/togglebutton.h"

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

 #define THRESHOLD 2.3283064365386963e-10f // -32 EV


DT_MODULE_INTROSPECTION(3, dt_iop_negadoctor_params_t)


typedef enum dt_iop_negadoctor_filmstock_t
{
  // What kind of emulsion are we working on ?
  DT_FILMSTOCK_NB = 0,   // $DESCRIPTION: "black and white negative"
  DT_FILMSTOCK_COLOR = 1, // $DESCRIPTION: "color negative"
  DT_FILMSTOCK_SLIDE = 2  // $DESCRIPTION: "color slide (no inversion)"
} dt_iop_negadoctor_filmstock_t;

// How the shadows color cast moves the black point of each channel
typedef enum dt_iop_negadoctor_version_t
{
  DT_NEGADOCTOR_V1 = 0, // $DESCRIPTION: "v1 (shadows scale the bias)"
  DT_NEGADOCTOR_V2 = 1  // $DESCRIPTION: "v2 (a black point per channel)"
} dt_iop_negadoctor_version_t;

// How v2 prints a color negative: as the working RGB's primaries, its grade a power; the same print shown through a
// paper's dyes alone; or through the paper's curve and its dyes.
typedef enum dt_iop_negadoctor_print_t
{
  DT_NEGADOCTOR_PRINT_NONE = 0,      // $DESCRIPTION: "none (working RGB primaries)"
  DT_NEGADOCTOR_PRINT_PRIMARIES = 1, // $DESCRIPTION: "paper primaries only"
  DT_NEGADOCTOR_PRINT_PAPER = 2      // $DESCRIPTION: "full paper profile"
} dt_iop_negadoctor_print_t;

// The paper v2 prints on: its curve and the colors its three dyes show. None, which the paper list does not offer,
// is the identity the print without a paper takes. The list shows the papers in the order declared here: the
// generic paper, then the others by brand then name; the values are stored in the params and keep their numbers.
typedef enum dt_iop_negadoctor_paper_t
{
  DT_NEGADOCTOR_PAPER_NONE = 0,
  DT_NEGADOCTOR_PAPER_GENERIC = 9,                   // $DESCRIPTION: "generic paper"
  DT_NEGADOCTOR_PAPER_FUJICOLOR_CRYSTAL_ARCHIVE = 3, // $DESCRIPTION: "Fujicolor Crystal Archive"
  DT_NEGADOCTOR_PAPER_KODAK_EKTACOLOR_EDGE = 8,      // $DESCRIPTION: "Kodak Ektacolor Edge"
  DT_NEGADOCTOR_PAPER_KODAK_ENDURA_PREMIER = 1,      // $DESCRIPTION: "Kodak Endura Premier"
  DT_NEGADOCTOR_PAPER_KODAK_PORTRA_ENDURA = 2,       // $DESCRIPTION: "Kodak Portra Endura"
  DT_NEGADOCTOR_PAPER_KODAK_SUPRA_ENDURA = 6,        // $DESCRIPTION: "Kodak Supra Endura"
  DT_NEGADOCTOR_PAPER_KODAK_ULTRA_ENDURA = 7,        // $DESCRIPTION: "Kodak Ultra Endura"
  DT_NEGADOCTOR_PAPER_KODAK_VISION_2383 = 4,         // $DESCRIPTION: "Kodak Vision 2383 print film"
  DT_NEGADOCTOR_PAPER_KODAK_VISION_PREMIER_2393 = 5, // $DESCRIPTION: "Kodak Vision Premier 2393 print film"
  // The positive paper a slide prints on, with a short or a soft toe and shoulder: the slide's print list offers
  // them, the paper list does not, as they have no description.
  DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC = 10,
  DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC_SOFT = 11
} dt_iop_negadoctor_paper_t;

// The film of a slide, whose dyes show its scan under narrow RGB LEDs as the eye sees it, and take that scan to
// the layers of the paper it prints on
typedef enum dt_iop_negadoctor_film_t
{
  DT_NEGADOCTOR_FILM_NONE = 0,                    // $DESCRIPTION: "none"
  DT_NEGADOCTOR_FILM_FUJICHROME_PROVIA_100F = 1,  // $DESCRIPTION: "Fujichrome Provia 100F"
  DT_NEGADOCTOR_FILM_FUJICHROME_VELVIA_100 = 2,   // $DESCRIPTION: "Fujichrome Velvia 100"
  DT_NEGADOCTOR_FILM_KODAK_EKTACHROME_E100 = 3,   // $DESCRIPTION: "Kodak Ektachrome E100"
  DT_NEGADOCTOR_FILM_KODACHROME_64 = 4            // $DESCRIPTION: "Kodachrome 64"
} dt_iop_negadoctor_film_t;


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
  float gamma;                              /* display gamma
                                               $MIN: 1.0 $MAX: 20.0 $DEFAULT: 4.0 $DESCRIPTION: "paper grade (gamma)" */
  float soft_clip;                          /* highlights roll-off
                                               $MIN: 0.0001 $MAX: 1.0 $DEFAULT: 0.75 $DESCRIPTION: "paper gloss (specular highlights)" */
  float exposure;                           /* extra exposure
                                               $MIN: -2.0 $MAX: 2.0 $DEFAULT: 0.9245 $DESCRIPTION: "print exposure adjustment" */
  dt_iop_negadoctor_version_t version;      /* $DEFAULT: DT_NEGADOCTOR_V2 $DESCRIPTION: "version" */
  float black_point[4];                     /* v2 density of the blacks above the film base in each channel, as a fraction
                                               of D max: the bias and the shadows color cast in one
                                               $MIN: -1.0 $MAX: 1.0 $DEFAULT: 0.0 */
  dt_iop_negadoctor_paper_t paper;          /* v2 color negative: the paper whose dyes show the print; a slide:
                                               Ilfochrome Classic to print it on, none for any other value
                                               $DEFAULT: DT_NEGADOCTOR_PAPER_KODAK_ENDURA_PREMIER $DESCRIPTION: "paper" */
  dt_iop_negadoctor_print_t print;          /* v2 color negative: without a paper, through its dyes alone, or its curve and dyes
                                               $DEFAULT: DT_NEGADOCTOR_PRINT_PAPER $DESCRIPTION: "paper profile" */
  dt_iop_negadoctor_film_t film;            /* a slide: the film scanned, whose dyes show its LED scan, or take
                                               it to the paper's layers when it is printed
                                               $DEFAULT: DT_NEGADOCTOR_FILM_NONE $DESCRIPTION: "film" */
} dt_iop_negadoctor_params_t;


typedef struct dt_iop_negadoctor_data_t
{
  dt_aligned_pixel_t Dmin;                // color of film substrate
  dt_aligned_pixel_t wb_high;             // white balance RGB coeffs / Dmax
  dt_aligned_pixel_t offset;              // inversion offset
  float gamma;                            // display gamma
  float color_gamma;                      // power of the channels' ratios to the luminance, gamma unless v2 saturates
  float soft_clip;                        // highlights roll-off
  float soft_clip_comp;                   // 1 - softclip, complement to 1
  float exposure;                         // the print, -(exposure · 10^(density_scale · corrected) + black): the
  float black;                            //   negative's, or the slide's light, made negative
  float density_scale;                    // 1 on a negative; D max on a slide, whose densities print unscaled
  gboolean paper;                         // whether the print goes through a paper's curve and dyes, then to the working RGB
  gboolean dyes;                          // whether the print made as without a paper goes through a paper's dyes alone
  dt_colormatrix_t paper_density;         // the paper's dye densities from the print's channel densities
  dt_colormatrix_t print_density;         // a slide printed: the paper's layers' densities from the scan's
  dt_aligned_pixel_t paper_amplitude;     // the paper's curve: the amplitudes, centers and 1 / (sigma sqrt 2) of its
  dt_aligned_pixel_t paper_center;        //   three normal CDFs
  dt_aligned_pixel_t paper_scale;
  float paper_contrast;                   // the paper's log exposure from the corrected density: x = contrast · D + exposure
  float paper_exposure;
  float paper_white;                      // the log exposure at which the paper prints the white the grade turns about
  float paper_saturation;                 // the channels' densities from the neutral's, 1 + the v2 saturation
  float paper_black;                      // the veil added to the print, as a share of its white
} dt_iop_negadoctor_data_t;


typedef struct dt_iop_negadoctor_gui_data_t
{
  GtkNotebook *notebook;
  GtkWidget *film_stock;
  GtkWidget *Dmin_R;
  GtkWidget *Dmin_G;
  GtkWidget *Dmin_B;
  GtkWidget *wb_high_R;
  GtkWidget *wb_high_G;
  GtkWidget *wb_high_B;
  GtkWidget *wb_low_R;
  GtkWidget *wb_low_G;
  GtkWidget *wb_low_B;
  GtkWidget *black_point_R;
  GtkWidget *black_point_G;
  GtkWidget *black_point_B;
  GtkWidget *black_point_row;
  GtkWidget *black_point_label;
  GtkWidget *black_point_sampler;
  GtkWidget *density_unit;
  GtkWidget *version;
  GtkWidget *D_max;
  GtkWidget *D_max_section;
  GtkWidget *offset;
  GtkWidget *black;
  GtkWidget *gamma;
  GtkWidget *saturation;
  GtkWidget *soft_clip;
  GtkWidget *paper;
  GtkWidget *film;       // a slide's film
  GtkWidget *slide_paper; // the paper field on a slide, which the paper list does not show: the paper it prints on
  GtkWidget *print;
  GtkWidget *paper_section;
  GtkWidget *exposure;
  GtkWidget *auto_print;
  GtkWidget *auto_print_label;
  GtkWidget *Dmin_picker;
  GtkWidget *Dmin_sampler;
  GtkWidget *Dmin_section; // a negative's film base, or the bare light a slide's densities are read from
  GtkWidget *light_section;
  GtkWidget *WB_high_picker;
  GtkWidget *WB_high_norm;
  GtkWidget *WB_high_sampler;
  GtkWidget *WB_high_row;
  GtkWidget *WB_low_picker;
  GtkWidget *WB_low_norm;
  GtkWidget *WB_low_sampler;
  GtkWidget *WB_low_row;
  GtkWidget *WB_low_section;
  // the layer calibration, which folds away: the two neutrals, the v1 picker and the contrast of the layers
  dt_gui_collapsible_section_t layers;
  // v2: the two neutrals the contrast of the layers is measured between, then the one that sets the color alone
  GtkWidget *neutral_sampler[3];
  GtkWidget *neutral_row[3];
  // what each of the two picked last, until the other is picked too
  dt_aligned_pixel_t neutral[2];
  gboolean neutral_picked[2];
  // under the two neutrals: which one is still to pick, how far apart they are, or why they cannot be used
  GtkWidget *neutrals_status;
  // after the black point picker: the densities above the film base of the pixel it took
  GtkWidget *black_point_density;
  dt_aligned_pixel_t black_point_pixel;
  gboolean black_point_picked;
  // whether the parameters last shown print on a paper, whose black, grade and exposure mean otherwise
  gboolean paper_mode;
} dt_iop_negadoctor_gui_data_t;


typedef struct dt_iop_negadoctor_global_data_t
{
  int kernel_negadoctor;
} dt_iop_negadoctor_global_data_t;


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
  return IOP_FLAGS_INCLUDE_IN_STYLES | IOP_FLAGS_ALLOW_TILING | IOP_FLAGS_ONE_INSTANCE;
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

  // Version 3 before the paper is version 3 without the trailing `paper`, `print` and `film`. The history only
  // hands a blob of the current version here when its size differs, so the edit keeps its v2 print, with the
  // channels as the working RGB's primaries, as it was made. Version 3 had one other size, with the paper and the
  // print but not the film, which it cannot tell from that one: it had not shipped, and loses its paper.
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

// The density each channel prints at the paper black, as a fraction of D max: in v1 the bias, which the
// shadows color cast scales; in v2 one black point per channel, which holds both.
static inline float _black_point(const dt_iop_negadoctor_params_t *const p, const int c)
{
  return (p->version == DT_NEGADOCTOR_V1) ? p->offset * p->wb_low[c] : p->black_point[c];
}

// A paper's three dyes, or a print film's, do not each absorb only their third of the spectrum, so the print is not its three channels
// taken as the primaries of an RGB: as Rec. 2020's, it is far more saturated than any paper. Their densities add
// in each wavelength, so a 3 × 3 on the channel densities follows their cross absorptions: the print's dye
// densities are M · D, and 10^-(M · D) its color in Rec. 2020 primaries, the paper white at D50, Ansel's white.
// The rows sum to 1, so a neutral keeps the density its curve gives it.
// tools/derive_negadoctor_paper_matrices.py fits each to the spectral print of the paper's dyes under D50 (END
// weights, CIE 1931 2°), in CIEDE2000 over channel densities 0.3 to 2.25 D and up to 0.9 D off the gray axis.
// Measured against that spectral print on a second draw, mean / 95th percentile, against 6.8 / 13.8 without it:
// Endura Premier 0.80 / 2.09, Portra and Supra Endura 0.99 / 2.27, Crystal Archive 1.12 / 2.59, Vision 2383
// 0.77 / 2.08, Vision Premier 2393 0.75 / 1.97, Ektacolor Edge 0.88 / 2.17, Ultra Endura 3.17 / 7.63. Ultra
// Endura's spectral grey drifts with its density, to C* 7 at 2 D, where the model's stays neutral: against a
// spectral print balanced to neutral at every density, it is 1.44 / 3.85, and its matrix moves by 0.013 at most.
// A print film is projected, not viewed under D50: it is rendered as the papers, its clear base as the white.
// Supra Endura has Portra Endura's dyes (E-4021) and its own curve.
// The dye data are NegPy's (GPL v3): Kodak's E-4070 and H-1-2383 and Fujifilm's AF3-198E data sheets, and
// E-4021 and H-1-2393 from spektrafilm by Andrea Volpato (CC BY-SA 4.0); Ektacolor Edge's and Ultra Endura's
// are spektrafilm's own, adapted here under the GPL v3 as CC BY-SA 4.0 allows.
// The generic paper is no paper: the six papers' mean (the print films left out), less each dye's neutral part,
// its column's smallest density, the rows scaled back to sum to 1, by k = 0.806. A density added to the three
// channels alike only darkens, so each dye shows the mean's chromaticities, those of the mean's dye at 1 / k its
// density (measured within 2e-16 in xy), and reaches the edge of Rec. 2020: one of its channels stays at 0. So
// does the blue, the cyan and the magenta having their 0 in the blue channel; the red and the green keep a neutral
// part, 0.14 and 0.30 D per D, which no 3 × 3 with these hues can take out: the yellow's 0 would have to be in the
// blue channel too. Its determinant is 0.571, against 0.371 for the mean.
static const float _paper_density[][3][3] = {
  [DT_NEGADOCTOR_PAPER_NONE] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } },
  [DT_NEGADOCTOR_PAPER_GENERIC] = { { 0.8594889f, 0.1405111f, 0.0f },
                                    { 0.1944303f, 0.6962993f, 0.1092704f },
                                    { 0.0f, 0.0f, 1.0f } },
  [DT_NEGADOCTOR_PAPER_KODAK_ENDURA_PREMIER] = { { 0.7573725f, 0.2332178f, 0.0094096f },
                                                 { 0.2121844f, 0.7049706f, 0.0828450f },
                                                 { 0.0407117f, 0.1460154f, 0.8132730f } },
  [DT_NEGADOCTOR_PAPER_KODAK_PORTRA_ENDURA] = { { 0.7776672f, 0.2187349f, 0.0035980f },
                                                { 0.2338387f, 0.6932712f, 0.0728901f },
                                                { 0.0588976f, 0.1399799f, 0.8011225f } },
  [DT_NEGADOCTOR_PAPER_FUJICOLOR_CRYSTAL_ARCHIVE] = { { 0.7458994f, 0.2374480f, 0.0166526f },
                                                      { 0.1882098f, 0.7453835f, 0.0664067f },
                                                      { 0.0453227f, 0.1639074f, 0.7907699f } },
  [DT_NEGADOCTOR_PAPER_KODAK_VISION_2383] = { { 0.7259505f, 0.2535599f, 0.0204896f },
                                              { 0.2092715f, 0.7158192f, 0.0749094f },
                                              { 0.0751216f, 0.1705344f, 0.7543440f } },
  [DT_NEGADOCTOR_PAPER_KODAK_VISION_PREMIER_2393] = { { 0.7141036f, 0.2745169f, 0.0113795f },
                                                      { 0.2062870f, 0.7154668f, 0.0782462f },
                                                      { 0.0816884f, 0.1621328f, 0.7561787f } },
  [DT_NEGADOCTOR_PAPER_KODAK_SUPRA_ENDURA] = { { 0.7776672f, 0.2187349f, 0.0035980f },
                                               { 0.2338387f, 0.6932712f, 0.0728901f },
                                               { 0.0588976f, 0.1399799f, 0.8011225f } },
  [DT_NEGADOCTOR_PAPER_KODAK_ULTRA_ENDURA] = { { 0.6527095f, 0.3271165f, 0.0201741f },
                                               { 0.1521933f, 0.6170709f, 0.2307358f },
                                               { 0.0665336f, 0.0323016f, 0.9011648f } },
  [DT_NEGADOCTOR_PAPER_KODAK_EKTACOLOR_EDGE] = { { 0.7720671f, 0.2185249f, 0.0094080f },
                                                 { 0.2452554f, 0.6889712f, 0.0657734f },
                                                 { 0.0544130f, 0.1517349f, 0.7938521f } },
  // Ilfochrome Classic (Cibachrome): the dyes of Ilford's data sheet for CL M.1K (TDS 302, November 1992), the same
  // on Classic's other papers. Fitted by tools/derive_negadoctor_paper_matrices.py --ilfochrome, as the other
  // papers: 1.77 / 4.11 against 6.73 / 12.07 without it.
  [DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC] = { { 0.7639828f, 0.2326584f, 0.0033588f },
                                               { 0.1954482f, 0.7683162f, 0.0362356f },
                                               { 0.1202631f, 0.2411578f, 0.6385792f } },
  // the same paper, with a soft toe and shoulder: the same dyes
  [DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC_SOFT] = { { 0.7639828f, 0.2326584f, 0.0033588f },
                                                    { 0.1954482f, 0.7683162f, 0.0362356f },
                                                    { 0.1202631f, 0.2411578f, 0.6385792f } },
};

// A slide scanned under narrow-band RGB LEDs, its channel densities each the film's in one narrow band, shown
// as the light through it under D50, its clear film as the white: D_shown = M · D, on the densities the neutral
// wand balances, which make the film's D50 neutral read equal densities, so the rows sum to 1 too. Without it,
// the scan shown as Rec. 2020's primaries misses the tail of each dye outside the band its LED reads, the
// magenta's in the red above all, which M adds back from the green: 0.33 to 0.41 D per D.
// tools/derive_negadoctor_slide_matrices.py fits them to spektrafilm's reversal profiles (CC BY-SA 4.0,
// adapted here under the GPL v3) for LEDs at 665, 525 and 455 nm, 25 nm wide, in CIEDE2000 over visual
// densities 0.1 to 2, 0.35 off the neutral. On a second draw, mean / 95th percentile, against 5.9 to 6.6 /
// 10.4 to 11.7 balanced without it: Provia 100F 0.74 / 1.75, Velvia 100 1.36 / 3.14, Ektachrome E100
// 1.08 / 2.50, Kodachrome 64 1.26 / 3.09. Computed, not measured: other LEDs need other matrices, and a
// white light scan, which the camera's input profile already sees as colors, none.
static const float _film_shown[][3][3] = {
  [DT_NEGADOCTOR_FILM_NONE] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } },
  [DT_NEGADOCTOR_FILM_FUJICHROME_PROVIA_100F] = { { 0.7013305f, 0.3256598f, -0.0269902f },
                                                  { 0.1510802f, 0.8854914f, -0.0365716f },
                                                  { 0.0069791f, 0.0798889f, 0.9131320f } },
  [DT_NEGADOCTOR_FILM_FUJICHROME_VELVIA_100] = { { 0.6823580f, 0.3499701f, -0.0323282f },
                                                 { 0.1082734f, 0.9239168f, -0.0321902f },
                                                 { 0.0088625f, 0.0778639f, 0.9132736f } },
  [DT_NEGADOCTOR_FILM_KODAK_EKTACHROME_E100] = { { 0.6561623f, 0.4090311f, -0.0651934f },
                                                 { 0.1093892f, 0.9477622f, -0.0571514f },
                                                 { 0.0086610f, 0.0665894f, 0.9247496f } },
  [DT_NEGADOCTOR_FILM_KODACHROME_64] = { { 0.6298409f, 0.4140915f, -0.0439323f },
                                         { 0.1178694f, 0.9292980f, -0.0471674f },
                                         { 0.0169592f, 0.0853815f, 0.8976593f } },
};

// A slide printed on Ilfochrome Classic: its scan to the paper's layers, D_paper = P · D, on the densities the
// neutral wand balances, rows summing to 1, so that the film's neutral prints the paper's. Each LED reads its dye
// and a part of the other two, which absorb at its wavelength too, and each layer of the paper reads its own part
// of them, through its sensitivity (TDS 302, CL M.1K) under the enlarger's tungsten light: P is the slide's layers
// from the scan, then the paper's densities from them, Dp · Ds^-1 from the densities one unit of each dye gives in
// the paper and in the scan. tools/derive_negadoctor_slide_matrices.py computes them from the same profiles and
// LEDs. Velvia's IT8 printed through the paper's curve, against its print from the slide's spectra: 0.53 / 1.76
// CIEDE2000, mean / 95th percentile, against 1.03 / 2.94 from the scan as it is; with the soft toe and shoulder,
// 0.62 / 1.97 against 1.01 / 2.63. Without a film, the print takes the scan as it is.
static const float _film_print[][3][3] = {
  [DT_NEGADOCTOR_FILM_NONE] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } },
  [DT_NEGADOCTOR_FILM_FUJICHROME_PROVIA_100F] = { { 0.9432970f, 0.0528940f, 0.0038090f },
                                                  { 0.0601275f, 0.9652988f, -0.0254263f },
                                                  { 0.0233179f, -0.0026342f, 0.9793163f } },
  [DT_NEGADOCTOR_FILM_FUJICHROME_VELVIA_100] = { { 0.9519003f, 0.0464865f, 0.0016132f },
                                                 { 0.0316390f, 0.9940915f, -0.0257305f },
                                                 { 0.0141446f, -0.0173327f, 1.0031881f } },
  [DT_NEGADOCTOR_FILM_KODAK_EKTACHROME_E100] = { { 0.9370164f, 0.0676118f, -0.0046282f },
                                                 { 0.0385708f, 1.0132652f, -0.0518361f },
                                                 { 0.0199142f, -0.0018903f, 0.9819761f } },
  [DT_NEGADOCTOR_FILM_KODACHROME_64] = { { 0.9591198f, 0.0416793f, -0.0007991f },
                                         { 0.0214966f, 1.0065079f, -0.0280045f },
                                         { 0.0306595f, 0.0243623f, 0.9449782f } },
};

// A paper prints each channel through its characteristic curve, the density of a neutral against the log exposure
// it receives, and not as a power: its toe takes the highlights to the paper white, its straight part sets the
// contrast, and its shoulder packs the shadows into its D max. Each curve is three normal CDFs,
// e(x) = sum A_k (1 + erf((x - m_k) s_k)) / 2, with x the log exposure from the one that prints the mid grey, 18 %:
// the amplitudes A_k, the centers m_k and the scales s_k = 1 / (sigma_k sqrt 2) below.
// tools/derive_negadoctor_paper_curves.py computes the visual density of the neutral, media relative under D50, from
// the layers' curves and the dyes' spectral densities of spektrafilm's profiles, the layers balanced so that the
// mid grey prints neutral, and fits it within 0.001 D rms (0.0033 D at most). D max, the log exposure range from
// 0.04 above the white to 90 % of D max, and the slope at the grey: Endura Premier 2.40, 0.81, 3.48; Portra Endura
// 2.41, 1.19, 2.55; Supra Endura 2.40, 0.99, 2.73; Ultra Endura 2.59, 0.85, 3.58; Ektacolor Edge 2.33, 1.03, 3.11;
// Crystal Archive Type II 2.35, 1.00, 2.72; Vision 2383 3.86, 1.46, 2.50; Vision Premier 2393 5.11, 1.60, 2.52.
// Ektacolor Edge's curve takes two of the CDFs: the fit leaves the third a constant of 0.001 D. The generic
// paper's is the mean of the six papers', each at the same log exposure from its mid grey: 2.41, 0.98, 3.02.
// The curves are adapted from spektrafilm's profiles by Andrea Volpato (https://github.com/andreavolpato/spektrafilm),
// licensed under CC BY-SA 4.0, and licensed here under the GPL v3 as CC BY-SA 4.0 allows.
static const float _paper_curve[][3][3] = {
  [DT_NEGADOCTOR_PAPER_NONE] = { { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } },
  [DT_NEGADOCTOR_PAPER_GENERIC] = { { 1.7522165f, 0.3774140f, 0.2836806f },
                                    { 0.0963443f, 0.1763108f, 0.3235120f },
                                    { 2.4722965f, 4.6693717f, 1.9409413f } },
  [DT_NEGADOCTOR_PAPER_KODAK_ENDURA_PREMIER] = { { 1.1322514f, 1.2410851f, 0.0282995f },
                                                 { -0.0127669f, 0.2213855f, 0.5971184f },
                                                 { 3.3935019f, 3.7259880f, 5.6651377f } },
  [DT_NEGADOCTOR_PAPER_KODAK_PORTRA_ENDURA] = { { 0.9602966f, 0.7006972f, 0.7486496f },
                                                { -0.0691279f, 0.1953007f, 0.4645205f },
                                                { 2.5457589f, 3.7426288f, 2.0897625f } },
  [DT_NEGADOCTOR_PAPER_FUJICOLOR_CRYSTAL_ARCHIVE] = { { 0.6972720f, 1.1179645f, 0.5350437f },
                                                      { -0.1773932f, 0.1649042f, 0.4151382f },
                                                      { 3.2874924f, 4.3284553f, 3.2710213f } },
  [DT_NEGADOCTOR_PAPER_KODAK_VISION_2383] = { { 1.3475865f, 1.4601282f, 1.0488198f },
                                              { 0.0382114f, 0.3611540f, 0.6858147f },
                                              { 2.0252179f, 2.8212336f, 2.1519592f } },
  [DT_NEGADOCTOR_PAPER_KODAK_VISION_PREMIER_2393] = { { 2.4441105f, 2.1447543f, 0.5247953f },
                                                      { 0.2139574f, 0.6062598f, 0.9956919f },
                                                      { 1.8441452f, 2.4285674f, 2.3214402f } },
  [DT_NEGADOCTOR_PAPER_KODAK_SUPRA_ENDURA] = { { 0.7116335f, 1.1270764f, 0.5569461f },
                                               { -0.1712257f, 0.1700835f, 0.4115749f },
                                               { 3.2947519f, 4.3299987f, 3.2731073f } },
  [DT_NEGADOCTOR_PAPER_KODAK_ULTRA_ENDURA] = { { 2.2114455f, 0.2835243f, 0.0969164f },
                                               { 0.1087182f, 0.2068435f, 0.5327155f },
                                               { 2.9186960f, 4.9159671f, 3.7266148f } },
  [DT_NEGADOCTOR_PAPER_KODAK_EKTACOLOR_EDGE] = { { 0.0018488f, 0.8377900f, 1.4917534f },
                                                 { -60.3571276f, 0.0680223f, 0.1865254f },
                                                 { 0.0010000f, 3.6380452f, 2.0511375f } },
  // Ilfochrome Classic is a positive paper, which falls with the exposure: its widths are negative. Ilford gives no
  // curve, only figures, those of CL M.1K: a density range of 2.10, a slope of 1.20 in the midtones and a copy range
  // of 2.00 log exposure, without saying between which densities: it is taken here from 2 % to 98 % of D max. A
  // logistic cannot meet both, its slope at 1.20 spreads it over 3.4 log exposure between those points: this is
  // DMAX · (1/2 - u / (2 (1 + |u|^p)^(1/p))), u = 2 · 1.20 / 2.10 · x, p = 7.59 for the range, linear in the middle
  // with a short toe and shoulder, fitted within 0.004 D by tools/derive_negadoctor_paper_curves.py --ilfochrome.
  [DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC] = { { 0.8039764f, 0.4740510f, 0.8210756f },
                                               { -0.5352451f, -0.0059285f, 0.5289040f },
                                               { -2.4848600f, -3.0434571f, -2.4491692f } },
  // The same figures with a soft toe and shoulder: the copy range read between the points ISO 6846 measures a
  // black and white paper's log exposure range at, 0.04 above D min and 90 % of the density range, where the curve
  // above spans 1.73 log exposure. p = 4.70 for the range: from 2 % to 98 % of D max, the curve spans 2.42 log
  // exposure, against 2.00. Fitted within 0.002 D by tools/derive_negadoctor_paper_curves.py --ilfochrome.
  [DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC_SOFT] = { { 0.9067472f, 0.2986506f, 0.8941638f },
                                                    { -0.4071031f, 0.0089100f, 0.4109404f },
                                                    { -1.9031269f, -0.7666527f, -1.9173036f } },
};

// The log exposure of the paper from the corrected density D:
//   x = grade · K · (D - D_grey) - grade / 4 · log10(exposure / E_0) + (1 - grade / 4) · x_white
// Grade 4 at the default D max prints one film density as one log exposure, as an enlarger does: K = 2.046 / 4.
// D_grey is the corrected density the default settings print at mid grey without a paper,
// log10(1 + 0.0755 - 0.18^(1/4) / 0.9245), and E_0 the default exposure, so that at grade 4 a paper prints it at mid
// grey too. x_white is the log exposure at which the paper prints the white, 90 %: the density printed there does
// not depend on the grade, which turns the contrast about the white, as it does without a paper. The exposure
// moves the film's densities before the grade, as it does without a paper too: a larger one prints lighter, by
// one log exposure per log10 at grade 4.
#define NEGADOCTOR_PAPER_LOG_EXPOSURE_PER_GRADE (2.046f / 4.0f)
#define NEGADOCTOR_PAPER_GREY_DENSITY -0.4306835f
#define NEGADOCTOR_PAPER_EXPOSURE 0.9245f
#define NEGADOCTOR_PAPER_WHITE 0.90f

// The paper black without a paper, which with a paper is 0: the print's own black, its D max
#define NEGADOCTOR_BLACK_WITHOUT_PAPER 0.0755f
// The light, as a share of its white, at which the veil wand shows a slide's darkest channel: 10 EV, 3 D
#define NEGADOCTOR_SLIDE_FLOOR 0.001f
// The paper grade at which a slide shows its densities as they are: the papers' normal grade. A slide's contrast
// is the grade over it, a factor on its densities that keeps the white.
#define NEGADOCTOR_SLIDE_GRADE 4.0f
// Cibachrome's masking layer, between its blue and green sensitive layers, bleaches less of the yellow dye where
// the green and red layers were exposed (the Cibachrome materials as an Army manual describes them, SS0514, pages
// 5-10 and 5-11): the print's yellow layer takes (1 - k) D_blue + k D_green, its row summing to 1, so a neutral
// keeps its density. It offsets the magenta dye's absorption in the blue, which leaves the blues at 0.75 of the
// slide's chroma and the greens at 0.82. Nothing gives its strength: k is fitted on the Velvia IT8 printed
// spectrally through Classic's dyes and sensitivities, both curves together, to the slide's a*b* at the print's
// L*, CIEDE2000 over the colored patches: from 3.87 to 2.78 on the short curve, 4.41 to 3.66 on the soft one. The
// red layer's share fits within 0.02 of 0, and a free 3 × 3 gains 0.02 at most. doc/negadoctor.md, "Cibachrome's
// masking layer", has the measurements.
#define NEGADOCTOR_CIBACHROME_MASK -0.254f

// Rec. 2020 primaries, white at D50 (Bradford), to XYZ D50: the RGB the paper matrices print in
static const dt_colormatrix_t _rec2020_to_xyz_d50 = { { 0.6735155f, 0.1656973f, 0.1250829f, 0.0f },
                                                      { 0.2790590f, 0.6753180f, 0.0456230f, 0.0f },
                                                      { -0.0019324f, 0.0299778f, 0.7970592f, 0.0f } };

// The darkest neutral the paper saturation is computed for, 2^-24: 7.2 D, past any paper's D max
#define NEGADOCTOR_PAPER_FLOOR 5.9604645e-8f

// Whether the paper field holds a negative's paper, and not none or the paper a slide prints on
static inline gboolean _is_paper(const dt_iop_negadoctor_paper_t paper)
{
  return paper > DT_NEGADOCTOR_PAPER_NONE && paper < DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC;
}

// Whether v2 shows this color negative through a paper's dyes
static inline gboolean _paper_dyes(const dt_iop_negadoctor_params_t *const p)
{
  return p->version == DT_NEGADOCTOR_V2 && p->film_stock == DT_FILMSTOCK_COLOR && p->print != DT_NEGADOCTOR_PRINT_NONE
         && _is_paper(p->paper);
}

// Whether this slide is printed on Ilfochrome Classic, through its curve, short or soft, and its dyes. Its film
// takes the scan to the paper's layers (_film_print), and not through the dyes the eye sees.
static inline gboolean _slide_print(const dt_iop_negadoctor_params_t *const p)
{
  return p->film_stock == DT_FILMSTOCK_SLIDE
         && (p->paper == DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC
             || p->paper == DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC_SOFT);
}

// Whether this slide is shown, not printed, through its film's dyes
static inline gboolean _slide_dyes(const dt_iop_negadoctor_params_t *const p)
{
  return p->film_stock == DT_FILMSTOCK_SLIDE && p->film > DT_NEGADOCTOR_FILM_NONE
         && p->film <= DT_NEGADOCTOR_FILM_KODACHROME_64 && !_slide_print(p);
}

// Whether v2 prints this color negative on a paper, through its curve and its dyes. With the paper's primaries
// alone, the print is made as without a paper, its grade a power and its gloss, and only its dyes show it.
static inline gboolean _paper_mode(const dt_iop_negadoctor_params_t *const p)
{
  return (_paper_dyes(p) && p->print == DT_NEGADOCTOR_PRINT_PAPER) || _slide_print(p);
}

// The paper's density of a neutral at the log exposure x from the one that prints the mid grey
static inline float _paper_curve_density(const dt_iop_negadoctor_data_t *const d, const float x)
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
  const gboolean rises = _paper_curve_density(d, high) > _paper_curve_density(d, low);
  for(int k = 0; k < 48; k++)
  {
    const float mid = 0.5f * (low + high);
    if((_paper_curve_density(d, mid) < D) == rises)
      low = mid;
    else
      high = mid;
  }
  return 0.5f * (low + high);
}

// The offset of the paper's log exposure at the grade and print exposure, x_white the log exposure of its white
static inline float _paper_offset(const float x_white, const float grade, const float exposure)
{
  return -grade * NEGADOCTOR_PAPER_LOG_EXPOSURE_PER_GRADE * NEGADOCTOR_PAPER_GREY_DENSITY
         - 0.25f * grade * log10f(fmaxf(exposure, 1e-6f) / NEGADOCTOR_PAPER_EXPOSURE) + (1.0f - 0.25f * grade) * x_white;
}

// The coefficients process() applies. The pickers solve against these same ones, so what they set is what
// the image shows.
static void _data_from_params(const dt_iop_negadoctor_params_t *const p, dt_iop_negadoctor_data_t *const d)
{
  // keep WB_high even in B&W mode to apply sepia or warm tone look
  // but premultiply it aheard with Dmax to spare one div per pixel
  for(size_t c = 0; c < 4; c++) d->wb_high[c] = p->wb_high[c] / p->D_max;

  for(size_t c = 0; c < 4; c++) d->offset[c] = p->wb_high[c] * _black_point(p, c);

  // ensure we use a monochrome Dmin for B&W film
  for(size_t c = 0; c < 4; c++)
  {
    const size_t mono = (p->film_stock == DT_FILMSTOCK_NB) ? 0 : c;
    d->Dmin[c] = p->Dmin[mono];
  }

  // The print, rewritten for FMA as -(exposure · 10^corrected + black). A slide is viewed, not printed: it shows
  // the light through it, exposure · 10^-D, its densities unscaled, so D max drops out and the black points are
  // the densities shown at white. Its black takes a veil off that light and keeps the white. Its contrast, the
  // grade over the normal one, raises that light to its power: it scales the densities about the white.
  const gboolean slide = (p->film_stock == DT_FILMSTOCK_SLIDE);
  const float light = p->exposure / (1.0f - p->black);
  d->exposure = slide ? -light : p->exposure;
  d->black = slide ? light * p->black : -p->exposure * (1.0f + p->black);
  d->density_scale = slide ? p->D_max : 1.0f;
  d->gamma = slide ? p->gamma / NEGADOCTOR_SLIDE_GRADE : p->gamma;

  // highlights soft clip
  d->soft_clip = p->soft_clip;
  d->soft_clip_comp = 1.0f - p->soft_clip;

  // v2 keeps its saturation in the field v1 uses for the bias: 0 raises the channels' ratios to the grade, as
  // v1 always does, -1 drops them, +1 doubles their power
  d->color_gamma = (p->version == DT_NEGADOCTOR_V2) ? d->gamma * (1.0f + p->offset) : d->gamma;

  // a paper's curve and dyes in v2 on a color negative, or its dyes alone; a black and white negative keeps its toning.
  // A slide's film dyes take the paper's dyes' place, after its contrast; a slide printed takes the paper's, its
  // film taking the scan to the paper's layers first.
  const gboolean slide_print = _slide_print(p);
  d->paper = _paper_mode(p);
  d->dyes = (_paper_dyes(p) && !d->paper) || _slide_dyes(p);
  const int paper = (int)p->paper;
  const int film = (p->film > DT_NEGADOCTOR_FILM_NONE && p->film <= DT_NEGADOCTOR_FILM_KODACHROME_64)
                       ? (int)p->film : DT_NEGADOCTOR_FILM_NONE;
  const int paper_dyes = (_paper_dyes(p) || slide_print) ? paper : DT_NEGADOCTOR_PAPER_NONE;
  const float(*const dyes)[3] = _slide_dyes(p) ? _film_shown[film] : _paper_density[paper_dyes];
  const float(*const printed)[3] = _film_print[slide_print ? film : DT_NEGADOCTOR_FILM_NONE];
  const int curve = d->paper ? paper : DT_NEGADOCTOR_PAPER_NONE;
  for(int i = 0; i < 4; i++)
    for(int j = 0; j < 4; j++)
    {
      d->paper_density[i][j] = (i < 3 && j < 3) ? dyes[i][j] : 0.0f;
      d->print_density[i][j] = (i < 3 && j < 3) ? printed[i][j] : 0.0f;
    }
  for(int k = 0; k < 4; k++)
  {
    d->paper_amplitude[k] = (k < 3) ? _paper_curve[curve][0][k] : 0.0f;
    d->paper_center[k] = (k < 3) ? _paper_curve[curve][1][k] : 0.0f;
    d->paper_scale[k] = (k < 3) ? _paper_curve[curve][2][k] : 1.0f;
  }
  d->paper_contrast = p->gamma * NEGADOCTOR_PAPER_LOG_EXPOSURE_PER_GRADE;
  d->paper_white = d->paper ? _paper_log_exposure(d, -log10f(NEGADOCTOR_PAPER_WHITE)) : 0.0f;
  d->paper_exposure = _paper_offset(d->paper_white, p->gamma, p->exposure);
  // A slide prints its densities, unscaled, at its contrast: one density, one log exposure at 1. Its white, the
  // densities its white points show at 0, prints at the paper's white, which the exposure moves.
  if(slide_print)
  {
    // the dyes through Cibachrome's mask, M · K, K the identity with its yellow row (0, k, 1 - k)
    for(int i = 0; i < 3; i++)
    {
      d->paper_density[i][1] += NEGADOCTOR_CIBACHROME_MASK * d->paper_density[i][2];
      d->paper_density[i][2] *= 1.0f - NEGADOCTOR_CIBACHROME_MASK;
    }
    d->paper_contrast = d->gamma;
    d->paper_exposure = d->paper_white + log10f(fmaxf(p->exposure, 1e-6f));
  }
  d->paper_saturation = 1.0f + p->offset;
  d->paper_black = p->black;
}

// The density of the paper's dyes in channel c for the print's channel densities D: row c of M · D
static inline float _dye_density(const dt_iop_negadoctor_data_t *const d, const dt_aligned_pixel_t D, const int c)
{
  return d->paper_density[c][0] * D[0] + d->paper_density[c][1] * D[1] + d->paper_density[c][2] * D[2];
}

// The print on a paper, in Rec. 2020, from the corrected densities: a slide's taken to the paper's layers, each
// channel through the paper's curve, the saturation on the channels' densities about the neutral's, the paper's
// dyes, then the veil.
static inline void _paper_print(const dt_iop_negadoctor_data_t *const d, const dt_aligned_pixel_t corrected,
                                dt_aligned_pixel_t print)
{
  dt_aligned_pixel_t D = { 0.0f, 0.0f, 0.0f, 0.0f };
  for(int c = 0; c < 3; c++)
  {
    const float layer = d->print_density[c][0] * corrected[0] + d->print_density[c][1] * corrected[1]
                        + d->print_density[c][2] * corrected[2];
    D[c] = _paper_curve_density(d, d->paper_contrast * layer + d->paper_exposure);
  }

  if(d->paper_saturation != 1.0f)
  {
    float grey = 0.0f;
    for(int c = 0; c < 3; c++) grey += _rec2020_to_xyz_d50[1][c] * fast_exp10f(-D[c]);
    const float neutral = -log10f(fmaxf(grey, NEGADOCTOR_PAPER_FLOOR));
    for(int c = 0; c < 3; c++) D[c] = neutral + d->paper_saturation * (D[c] - neutral);
  }

  for(int c = 0; c < 3; c++)
    print[c] = fmaxf((fast_exp10f(-_dye_density(d, D, c)) + d->paper_black) / (1.0f + d->paper_black), 0.0f);
  print[3] = 0.0f;
}

// The luminance weights of the print's RGB: Rec. 2020's through a paper's dyes, else the pipe's working RGB's,
// Rec. 2020's when it is not a matrix profile
static void _print_luminance(const dt_dev_pixelpipe_t *const pipe, const dt_iop_negadoctor_data_t *const d,
                             dt_aligned_pixel_t luminance)
{
  const dt_iop_order_iccprofile_info_t *const work_profile = dt_ioppr_get_pipe_work_profile_info(pipe);
  const gboolean matrix = !d->paper && !d->dyes && !IS_NULL_PTR(work_profile) && !isnan(work_profile->matrix_in[0][0]);
  for(int c = 0; c < 3; c++) luminance[c] = matrix ? work_profile->matrix_in[1][c] : _rec2020_to_xyz_d50[1][c];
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
  if(convert) mat3SSEmul(to_work, work_profile->matrix_out, _rec2020_to_xyz_d50);
}

// The corrected density process() gives value v in channel c
static inline float _corrected_density(const dt_iop_negadoctor_data_t *const d, const int c, const float v)
{
  return d->wb_high[c] * -log10f(d->Dmin[c] / fmaxf(v, THRESHOLD)) + d->offset[c];
}

void commit_params(dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  _data_from_params((const dt_iop_negadoctor_params_t *)p1, (dt_iop_negadoctor_data_t *)piece->data);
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
  // Without a paper, the paper grade raises the luminance of the print to its power, and the ratios of the channels
  // to the luminance to color_gamma: at color_gamma = gamma this is each channel raised to gamma.
  const gboolean saturate = (d->color_gamma != d->gamma);
  dt_aligned_pixel_t luminance;
  _print_luminance(pipe, d, luminance);
  dt_colormatrix_t to_work;
  _paper_to_work(pipe, to_work);
  const gboolean paper = d->paper;
  const gboolean dyes = d->dyes;
  // the pickers read the corrected density at a negative's scale, the slide prints it at its own
  dt_aligned_pixel_t wb_high;
  dt_aligned_pixel_t offset;
  for(int c = 0; c < 4; c++)
  {
    wb_high[c] = d->density_scale * d->wb_high[c];
    offset[c] = d->density_scale * d->offset[c];
  }

  __OMP_FOR_SIMD__(aligned(in, out:64))
  for(size_t k = 0; k < (size_t)roi_out->height * roi_out->width * 4; k += 4)
  {
    const float *const restrict pix_in = in + k;
    float *const restrict pix_out = out + k;
    const float *const restrict Dmin = __builtin_assume_aligned(d->Dmin, 16);

    dt_aligned_pixel_t corrected_de;
    for(size_t c = 0; c < 4; c++)
    {
      // Convert transmission to density using Dmin as a fulcrum
      const float density = - log10f(Dmin[c] / fmaxf(pix_in[c], THRESHOLD)); // threshold to -32 EV

      // Correct density in log space
      corrected_de[c] = wb_high[c] * density + offset[c];
    }

    dt_aligned_pixel_t print = { 0.0f, 0.0f, 0.0f, 0.0f };
    if(paper) _paper_print(d, corrected_de, print);

    // Without a paper, print density : ((1 - 10^corrected_de + black) * exposure)^gamma rewritten for FMA. Each
    // step below is its own branch, which a paper skips.
    dt_aligned_pixel_t print_linear = { 0.0f, 0.0f, 0.0f, 0.0f };
    if(!paper)
      for(size_t c = 0; c < 4; c++)
        print_linear[c] = fmaxf(-(d->exposure * fast_exp10f(corrected_de[c]) + d->black), 0.0f);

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
      for(int c = 0; c < 3; c++) print[c] = fast_exp10f(-_dye_density(d, D, c));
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
      pix_out[c] = ((paper || dyes) && c < 3) ? to_work[c][0] * glossed[0] + to_work[c][1] * glossed[1] + to_work[c][2] * glossed[2]
                                    : glossed[c];
  }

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
  const int paper = d->paper;
  const int dyes = d->dyes;
  // the pickers read the corrected density at a negative's scale, the slide prints it at its own
  dt_aligned_pixel_t wb_high;
  dt_aligned_pixel_t offset;
  for(int c = 0; c < 4; c++)
  {
    wb_high[c] = d->density_scale * d->wb_high[c];
    offset[c] = d->density_scale * d->offset[c];
  }

  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 0, sizeof(cl_mem), &dev_in);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 1, sizeof(cl_mem), &dev_out);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 2, sizeof(int), &width);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 3, sizeof(int), &height);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 4, 4 * sizeof(float), &d->Dmin);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 5, 4 * sizeof(float), &wb_high);
  dt_opencl_set_kernel_arg(devid, gd->kernel_negadoctor, 6, 4 * sizeof(float), &offset);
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

  err = dt_opencl_enqueue_kernel_2d(devid, gd->kernel_negadoctor, sizes);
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

void init_presets(dt_iop_module_so_t *self)
{
  dt_iop_negadoctor_params_t tmp = (dt_iop_negadoctor_params_t){ .film_stock = DT_FILMSTOCK_COLOR,
                                                                 .Dmin = { 1.13f, 0.49f, 0.27f, 0.0f},
                                                                 .wb_high = { 1.0f, 1.0f, 1.0f, 0.0f },
                                                                 .wb_low = { 1.0f, 1.0f, 1.0f, 0.0f },
                                                                 .D_max = 1.6f,
                                                                 .offset = 0.0f,
                                                                 .gamma = 4.0f,
                                                                 .soft_clip = 0.75f,
                                                                 .exposure = 0.9245f,
                                                                 .black = 0.0f,
                                                                 .version = DT_NEGADOCTOR_V2,
                                                                 .paper = DT_NEGADOCTOR_PAPER_KODAK_ENDURA_PREMIER,
                                                                 .print = DT_NEGADOCTOR_PRINT_PAPER };


  dt_gui_presets_add_generic(_("color negative"), self->op,
                             self->version(), &tmp, sizeof(tmp), 1);

  dt_iop_negadoctor_params_t tmq = (dt_iop_negadoctor_params_t){ .film_stock = DT_FILMSTOCK_NB,
                                                                 .Dmin = { 1.0f, 1.0f, 1.0f, 0.0f},
                                                                 .wb_high = { 1.0f, 1.0f, 1.0f, 0.0f },
                                                                 .wb_low = { 1.0f, 1.0f, 1.0f, 0.0f },
                                                                 .D_max = 2.2f,
                                                                 .offset = 0.0f,
                                                                 .gamma = 5.0f,
                                                                 .soft_clip = 0.75f,
                                                                 .exposure = 1.f,
                                                                 .black = 0.0755f,
                                                                 .version = DT_NEGADOCTOR_V2 };


  dt_gui_presets_add_generic(_("black and white negative"), self->op,
                             self->version(), &tmq, sizeof(tmq), 1);

  // the light through the slide as it is, at contrast 1 and without its film's dyes, which an LED scan picks:
  // pick the film base on the bare light, and no gloss
  dt_iop_negadoctor_params_t tms = (dt_iop_negadoctor_params_t){ .film_stock = DT_FILMSTOCK_SLIDE,
                                                                 .Dmin = { 1.0f, 1.0f, 1.0f, 0.0f },
                                                                 .wb_high = { 1.0f, 1.0f, 1.0f, 0.0f },
                                                                 .wb_low = { 1.0f, 1.0f, 1.0f, 0.0f },
                                                                 .D_max = 2.046f,
                                                                 .offset = 0.0f,
                                                                 .gamma = NEGADOCTOR_SLIDE_GRADE,
                                                                 .soft_clip = 1.0f,
                                                                 .exposure = 1.0f,
                                                                 .black = 0.0f,
                                                                 .version = DT_NEGADOCTOR_V2,
                                                                 .paper = DT_NEGADOCTOR_PAPER_NONE,
                                                                 .print = DT_NEGADOCTOR_PRINT_NONE };

  dt_gui_presets_add_generic(_("color slide"), self->op, self->version(), &tms, sizeof(tms), 1);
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


/* Global GUI stuff */

static void setup_color_variables(dt_iop_negadoctor_gui_data_t *const g, const gint state)
{
  gtk_widget_set_visible(g->Dmin_G, state);
  gtk_widget_set_visible(g->Dmin_B, state);
}


static void toggle_stock_controls(dt_iop_module_t *const self)
{
  dt_iop_negadoctor_gui_data_t *const g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  const dt_iop_negadoctor_params_t *const p = (dt_iop_negadoctor_params_t *)self->params;

  // A slide's densities are read from the bare light, through no film, and a negative's from its film base
  const gboolean slide = (p->film_stock == DT_FILMSTOCK_SLIDE);
  gtk_widget_set_visible(g->Dmin_section, !slide);
  gtk_widget_set_visible(g->light_section, slide);
  const char *const tooltip = slide ? _("Adjust the color of the bare light, the light source seen through no film,\n"
                                        "which the slide's densities are read from.\n"
                                        "Pick it on an empty part of the film holder.\n"
                                        "This value depends on the light source\n"
                                        "and the scanner white balance.")
                                    : _("Adjust the color and shade of the film transparent base.\n"
                                        "This value depends on the film material, \n"
                                        "the chemical fog produced while developing the film,\n"
                                        "and the scanner white balance.");
  GtkWidget *const Dmin[3] = { g->Dmin_R, g->Dmin_G, g->Dmin_B };
  for(int c = 0; c < 3; c++) gtk_widget_set_tooltip_text(Dmin[c], tooltip);
  gtk_widget_set_tooltip_text(g->Dmin_sampler,
                              slide ? _("Pick the bare light from the image: an empty part of the film holder")
                                    : _("Pick color of film material from image"));
  gtk_color_button_set_title(GTK_COLOR_BUTTON(g->Dmin_picker),
                             slide ? _("select color of the bare light from a swatch")
                                   : _("select color of film material from a swatch"));

  if(p->film_stock == DT_FILMSTOCK_NB)
  {
    // Hide color controls
    setup_color_variables(g, FALSE);
    dt_bauhaus_widget_set_label(g->Dmin_R, N_("D min"));
  }
  else if(p->film_stock == DT_FILMSTOCK_COLOR || slide)
  {
    // Show color controls
    setup_color_variables(g, TRUE);
    dt_bauhaus_widget_set_label(g->Dmin_R, slide ? N_("bare light red") : N_("D min red component"));
    dt_bauhaus_widget_set_label(g->Dmin_G, slide ? N_("bare light green") : N_("D min green component"));
    dt_bauhaus_widget_set_label(g->Dmin_B, slide ? N_("bare light blue") : N_("D min blue component"));
  }
  else
  {
    // We shouldn't be there
    fprintf(stderr, "negadoctor film stock: undefined behaviour\n");
  }
}


static void Dmin_picker_update(dt_iop_module_t *self)
{
  dt_iop_negadoctor_gui_data_t *const g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  const dt_iop_negadoctor_params_t *const p = (dt_iop_negadoctor_params_t *)self->params;

  GdkRGBA color;
  color.alpha = 1.0f;

  if(p->film_stock == DT_FILMSTOCK_NB)
  {
    color.red = color.green = color.blue = p->Dmin[0];
  }
  else
  {
    color.red = p->Dmin[0];
    color.green = p->Dmin[1];
    color.blue = p->Dmin[2];
  }

  gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(g->Dmin_picker), &color);
}

static void Dmin_picker_callback(GtkColorButton *widget, dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  dt_iop_color_picker_reset(self, TRUE);

  GdkRGBA c;
  gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(widget), &c);
  p->Dmin[0] = c.red;
  p->Dmin[1] = c.green;
  p->Dmin[2] = c.blue;

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->Dmin_R, p->Dmin[0]);
  dt_bauhaus_slider_set(g->Dmin_G, p->Dmin[1]);
  dt_bauhaus_slider_set(g->Dmin_B, p->Dmin[2]);
  dt_gui_freeze_end();

  Dmin_picker_update(self);
  dt_iop_color_picker_reset(self, TRUE);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// Show the black points of both versions in their sliders, without going through their callbacks
static void _black_point_sliders_set(dt_iop_negadoctor_gui_data_t *const g, const dt_iop_negadoctor_params_t *const p)
{
  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->offset, p->offset);
  dt_bauhaus_slider_set(g->saturation, p->offset);
  dt_bauhaus_slider_set(g->wb_low_R, p->wb_low[0]);
  dt_bauhaus_slider_set(g->wb_low_G, p->wb_low[1]);
  dt_bauhaus_slider_set(g->wb_low_B, p->wb_low[2]);
  dt_bauhaus_slider_set(g->black_point_R, p->black_point[0]);
  dt_bauhaus_slider_set(g->black_point_G, p->black_point[1]);
  dt_bauhaus_slider_set(g->black_point_B, p->black_point[2]);
  dt_gui_freeze_end();
}

// The bias and the v2 black points are stored as fractions of D max, and their sliders show densities in the
// unit the user chose: D, or printer points (0.025 log exposure). process() multiplies the light through the
// negative by 10^(black point in D), as a printer's lamp does, so a black point is a printing log exposure.
static void _density_sliders_update(dt_iop_negadoctor_gui_data_t *const g, const dt_iop_negadoctor_params_t *const p)
{
  static const float factors[2] = { 1.0f, 40.0f };
  static const int digits[2] = { 3, 1 };
  static const char *const formats[2] = { " D", N_(" pt") };

  const int u = !g_strcmp0(dt_conf_get_string_const("plugins/darkroom/negadoctor/density_unit"), "printer points");

  GtkWidget *const sliders[4] = { g->offset, g->black_point_R, g->black_point_G, g->black_point_B };
  for(int k = 0; k < 4; k++)
  {
    dt_bauhaus_slider_set_factor(sliders[k], p->D_max * factors[u]);
    dt_bauhaus_slider_set_digits(sliders[k], digits[u]);
    dt_bauhaus_slider_set_format(sliders[k], _(formats[u]));
    gtk_widget_queue_draw(sliders[k]);
  }
}

// The densities above the film base of the pixel the black point picker took, in the unit of the black points.
// The pixel is kept rather than its densities, so a film base picked afterwards changes them.
static void _black_point_density_update(dt_iop_negadoctor_gui_data_t *const g, const dt_iop_negadoctor_params_t *const p)
{
  if(!g->black_point_picked)
  {
    gtk_label_set_text(GTK_LABEL(g->black_point_density), "");
    return;
  }

  const gboolean points = !g_strcmp0(dt_conf_get_string_const("plugins/darkroom/negadoctor/density_unit"), "printer points");
  dt_aligned_pixel_t D;
  for(int c = 0; c < 3; c++)
    D[c] = log10f(p->Dmin[c] / fmaxf(g->black_point_pixel[c], THRESHOLD)) * (points ? 40.0f : 1.0f);

  gchar *text = points ? g_strdup_printf(_("%.1f / %.1f / %.1f pt"), D[0], D[1], D[2])
                             : g_strdup_printf(_("%.3f / %.3f / %.3f D"), D[0], D[1], D[2]);
  gtk_label_set_text(GTK_LABEL(g->black_point_density), text);
  dt_free(text);
}

static void _density_unit_callback(GtkWidget *widget __attribute__((unused)), dt_iop_module_t *self)
{
  dt_iop_negadoctor_gui_data_t *const g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  const dt_iop_negadoctor_params_t *const p = (const dt_iop_negadoctor_params_t *)self->params;
  _density_sliders_update(g, p);
  _black_point_density_update(g, p);
}

static void WB_low_picker_update(dt_iop_module_t *self)
{
  dt_iop_negadoctor_gui_data_t *const g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  const dt_iop_negadoctor_params_t *const p = (dt_iop_negadoctor_params_t *)self->params;

  GdkRGBA color;
  color.alpha = 1.0f;

  dt_aligned_pixel_t WB_low_invert;
  for(size_t c = 0; c < 3; ++c) WB_low_invert[c] = 2.0f - p->wb_low[c];
  const float WB_low_max = v_maxf(WB_low_invert);
  for(size_t c = 0; c < 3; ++c) WB_low_invert[c] /= WB_low_max;

  color.red = WB_low_invert[0];
  color.green = WB_low_invert[1];
  color.blue = WB_low_invert[2];

  gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(g->WB_low_picker), &color);
}

static void WB_low_picker_callback(GtkColorButton *widget, dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  dt_iop_color_picker_reset(self, TRUE);

  GdkRGBA c;
  gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(widget), &c);

  dt_aligned_pixel_t RGB = { 2.0f - c.red, 2.0f - c.green, 2.0f - c.blue };
  float RGB_min = v_minf(RGB);
  for(size_t k = 0; k < 3; k++) p->wb_low[k] = RGB[k] / RGB_min;

  _black_point_sliders_set(g, p);

  WB_low_picker_update(self);
  dt_iop_color_picker_reset(self, TRUE);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}


static void WB_high_picker_update(dt_iop_module_t *self)
{
  dt_iop_negadoctor_gui_data_t *const g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  const dt_iop_negadoctor_params_t *const p = (dt_iop_negadoctor_params_t *)self->params;

  GdkRGBA color;
  color.alpha = 1.0f;

  dt_aligned_pixel_t WB_high_invert;
  for(size_t c = 0; c < 3; ++c) WB_high_invert[c] = 2.0f - p->wb_high[c];
  const float WB_high_max = v_maxf(WB_high_invert);
  for(size_t c = 0; c < 3; ++c) WB_high_invert[c] /= WB_high_max;

  color.red = WB_high_invert[0];
  color.green = WB_high_invert[1];
  color.blue = WB_high_invert[2];

  gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(g->WB_high_picker), &color);
}

static void WB_high_picker_callback(GtkColorButton *widget, dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  dt_iop_color_picker_reset(self, TRUE);

  GdkRGBA c;
  gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(widget), &c);

  dt_aligned_pixel_t RGB = { 2.0f - c.red, 2.0f - c.green, 2.0f - c.blue };
  float RGB_min = v_minf(RGB);
  for(size_t k = 0; k < 3; k++) p->wb_high[k] = RGB[k] / RGB_min;

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->wb_high_R, p->wb_high[0]);
  dt_bauhaus_slider_set(g->wb_high_G, p->wb_high[1]);
  dt_bauhaus_slider_set(g->wb_high_B, p->wb_high[2]);
  dt_gui_freeze_end();

  WB_high_picker_update(self);
  dt_iop_color_picker_reset(self, TRUE);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

static void Wb_low_norm_callback(GtkColorButton *widget, dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;

  dt_iop_negadoctor_gui_data_t *const g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;


  const float WB_low_max = v_maxf(p->wb_low);
  for(size_t c = 0; c < 3; ++c)
    p->wb_low[c] /= WB_low_max;

  _black_point_sliders_set(g, p);

  WB_low_picker_update(self);
  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

static void Wb_high_norm_callback(GtkColorButton *widget, dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;

  dt_iop_negadoctor_gui_data_t *const g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  const float WB_high_min = v_minf(p->wb_high);
  for(size_t c = 0; c < 3; ++c)
    p->wb_high[c] /= WB_high_min;


  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->wb_high_R, p->wb_high[0]);
  dt_bauhaus_slider_set(g->wb_high_G, p->wb_high[1]);
  dt_bauhaus_slider_set(g->wb_high_B, p->wb_high[2]);
  dt_gui_freeze_end();

  WB_low_picker_update(self);
  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

/* Color pickers auto-tuners */

// measure Dmin from the film edges first
static void apply_auto_Dmin(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  for(int k = 0; k < 4; k++) p->Dmin[k] = self->picked_color[k];

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->Dmin_R, p->Dmin[0]);
  dt_bauhaus_slider_set(g->Dmin_G, p->Dmin[1]);
  dt_bauhaus_slider_set(g->Dmin_B, p->Dmin[2]);
  dt_gui_freeze_end();

  Dmin_picker_update(self);
  _black_point_density_update(g, p);
  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// The scale on which the black point and paper black pickers look for the pixel high in all three channels,
// a channel's score being gain · log10(pixel) + bias: the corrected density process() prints, so the winner
// is the pixel the print makes dark in all channels. A slide shows that pixel light: there the black point
// picker takes its white, and the veil picker, on the opposite scale, the pixel the slide shows dark.
static void _picker_channel_scale(const dt_iop_module_t *self, GtkWidget *picker,
                                  dt_aligned_pixel_t gain, dt_aligned_pixel_t bias)
{
  const dt_iop_negadoctor_params_t *const p = (const dt_iop_negadoctor_params_t *)self->params;
  const dt_iop_negadoctor_gui_data_t *const g = (const dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_data_t d;
  _data_from_params(p, &d);
  const float sign = (p->film_stock == DT_FILMSTOCK_SLIDE && picker == g->black) ? -1.0f : 1.0f;

  for(int c = 0; c < 3; c++)
  {
    // the density above the film base, log10(pixel) - log10(Dmin), corrected as _corrected_density() does
    gain[c] = sign * d.wb_high[c];
    bias[c] = sign * (d.offset[c] - d.wb_high[c] * log10f(d.Dmin[c]));
  }
}

// The channel v_maxf() / v_minf() return, which the darkroom marks as the one that decided.
static inline int _channel_of_max(const dt_aligned_pixel_t RGB)
{
  if(RGB[0] >= RGB[1] && RGB[0] >= RGB[2]) return 0;
  return (RGB[1] >= RGB[2]) ? 1 : 2;
}

static inline int _channel_of_min(const dt_aligned_pixel_t RGB)
{
  if(RGB[0] <= RGB[1] && RGB[0] <= RGB[2]) return 0;
  return (RGB[1] <= RGB[2]) ? 1 : 2;
}

// from Dmin, find out the range of density values of the film and compute Dmax
static void apply_auto_Dmax(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_data_t d;
  _data_from_params(p, &d);

  dt_aligned_pixel_t RGB;
  for(int c = 0; c < 3; c++)
  {
    RGB[c] = log10f(d.Dmin[c] / fmaxf(self->picked_color_min[c], THRESHOLD));
  }

  // Take the max(RGB) for safety. Big values unclip whites
  p->D_max = v_maxf(RGB);
  dt_iop_color_picker_set_deciding_channel(self, _channel_of_max(RGB));

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->D_max, p->D_max);
  dt_gui_freeze_end();

  _density_sliders_update(g, p);
  WB_low_picker_update(self);
  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// from Dmax, compute the offset so the range of density is rescaled between [0; 1]
static void apply_auto_offset(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_data_t d;
  _data_from_params(p, &d);

  dt_aligned_pixel_t RGB;
  for(int c = 0; c < 3; c++)
    RGB[c] = log10f(d.Dmin[c] / fmaxf(self->picked_color_max[c], THRESHOLD)) / p->D_max;

  // Take the min(RGB) for safety. Negative values unclip blacks
  p->offset = v_minf(RGB);
  dt_iop_color_picker_set_deciding_channel(self, _channel_of_min(RGB));

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->offset, p->offset);
  dt_gui_freeze_end();

  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// v2: the level of the black points, which keeps the layer contrasts and the color the neutrals set. The pixel
// is the one the print makes dark in all three channels: the darkest print of one channel can be a saturated
// color instead, a red object being clear in blue and green on the film but dense in red.
static void apply_auto_black_point(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_data_t d;
  _data_from_params(p, &d);

  // The level of the blacks alone: the pixel the print makes dark in all channels prints at the paper black in
  // the mean of its channels, and the three black points move by the same corrected density, so a neutral stays
  // neutral. Without the pixel itself, each channel's darkest print stands in for it.
  dt_aligned_pixel_t pixel;
  const gboolean located
      = !dt_iop_color_picker_get_extreme_pixel(self, DT_COLOR_PICKER_EXTREMES_MAX_OF_MIN, 0, pixel);
  float corrected = 0.0f;
  for(int c = 0; c < 3; c++)
  {
    g->black_point_pixel[c] = located ? pixel[c] : self->picked_color_max[c];
    corrected += _corrected_density(&d, c, g->black_point_pixel[c]) / 3.0f;
  }
  g->black_point_picked = TRUE;
  _black_point_density_update(g, p);

  for(int c = 0; c < 3; c++)
    p->black_point[c] = CLAMPF(p->black_point[c] - corrected / p->wb_high[c],
                               dt_bauhaus_slider_get_hard_min(g->black_point_R),
                               dt_bauhaus_slider_get_hard_max(g->black_point_R));

  _black_point_sliders_set(g, p);

  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// from Dmax and offset, compute the white balance correction as multipliers of the offset
// such that offset x wb[c] make black monochrome
static void apply_auto_WB_low(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_data_t d;
  _data_from_params(p, &d);

  dt_aligned_pixel_t RGB_min;
  for(int c = 0; c < 3; c++)
    RGB_min[c] = log10f(d.Dmin[c] / fmaxf(self->picked_color[c], THRESHOLD)) / p->D_max;

  const float RGB_v_min = v_minf(RGB_min); // warning: can be negative
  for(int c = 0; c < 3; c++) p->wb_low[c] =  RGB_v_min / RGB_min[c];

  _black_point_sliders_set(g, p);

  WB_low_picker_update(self);
  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// from Dmax, offset and white balance multipliers, compute the white balance of the illuminant as multipliers of 1/Dmax
// such that WB[c] / Dmax make white monochrome
static void apply_auto_WB_high(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_data_t d;
  _data_from_params(p, &d);

  dt_aligned_pixel_t RGB_min;
  for(int c = 0; c < 3; c++)
    RGB_min[c] = fabsf(-1.0f / (_black_point(p, c) - log10f(d.Dmin[c] / fmaxf(self->picked_color[c], THRESHOLD)) / p->D_max));

  const float RGB_v_min = v_minf(RGB_min); // warning : must be positive
  for(int c = 0; c < 3; c++) p->wb_high[c] = RGB_min[c] / RGB_v_min;

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->wb_high_R, p->wb_high[0]);
  dt_bauhaus_slider_set(g->wb_high_G, p->wb_high[1]);
  dt_bauhaus_slider_set(g->wb_high_B, p->wb_high[2]);
  dt_gui_freeze_end();

  WB_high_picker_update(self);
  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// The two neutrals must be this far apart in density above the film base, in every channel, to measure a slope
#define NEGADOCTOR_NEUTRALS_MIN_SPAN 0.05f

// The line under the two neutral pickers, shown only when it says something, and with the pickers
static void _neutrals_status_show(dt_iop_negadoctor_gui_data_t *const g)
{
  const char *const text = gtk_label_get_text(GTK_LABEL(g->neutrals_status));
  gtk_widget_set_visible(g->neutrals_status, text[0] != '\0' && gtk_widget_get_visible(g->neutral_row[0]));
}

static void _neutrals_status_set(dt_iop_negadoctor_gui_data_t *const g, const char *const text)
{
  gtk_label_set_text(GTK_LABEL(g->neutrals_status), text);
  _neutrals_status_show(g);
}

// v2: the white balance of the frame, the color of the black points from one neutral, which keeps the layer
// contrasts and, in every pixel, the mean over the channels of the corrected density, so the level of the
// blacks: each black point moves by δ[c] with the mean of wb_high[c] · δ[c] at zero, and this is what the
// neutral's own mean does. The neutral of densities D[c] above the film base then prints at that mean in every
// channel: wb_high[c] · (black_point[c] − D[c] / D_max) = corrected.
static void apply_auto_neutral(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_data_t d;
  _data_from_params(p, &d);

  float corrected = 0.0f;
  for(int c = 0; c < 3; c++) corrected += _corrected_density(&d, c, self->picked_color[c]) / 3.0f;
  for(int c = 0; c < 3; c++)
    p->black_point[c] = CLAMPF(log10f(d.Dmin[c] / fmaxf(self->picked_color[c], THRESHOLD)) / p->D_max
                                   + corrected / p->wb_high[c],
                               dt_bauhaus_slider_get_hard_min(g->black_point_R),
                               dt_bauhaus_slider_get_hard_max(g->black_point_R));

  _black_point_sliders_set(g, p);
  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// v2: from two neutrals of different tones, the contrast of each layer, and nothing else. A cast of the scene's
// light adds the same density to both in a channel, so it cancels in their difference, which leaves the slope
// of the layer: a property of the film, its development and the scan. The black points are the frame's: the
// gains pivot on them, so a frame shows the cast of its light until the white balance picker takes it out.
static void apply_auto_neutrals(dt_iop_module_t *self, const int which)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  for(int c = 0; c < 4; c++) g->neutral[which][c] = self->picked_color[c];
  g->neutral_picked[which] = TRUE;
  if(!g->neutral_picked[1 - which])
  {
    _neutrals_status_set(g, which == 0 ? _("now pick the lighter neutral") : _("now pick the darker neutral"));
    return;
  }

  dt_iop_negadoctor_data_t d;
  _data_from_params(p, &d);

  // densities above the film base, the clearer neutral first
  dt_aligned_pixel_t D[2];
  for(int k = 0; k < 2; k++)
    for(int c = 0; c < 3; c++) D[k][c] = log10f(d.Dmin[c] / fmaxf(g->neutral[k][c], THRESHOLD));
  const int clear = (D[0][0] + D[0][1] + D[0][2] <= D[1][0] + D[1][1] + D[1][2]) ? 0 : 1;
  const float *const D_clear = D[clear];
  const float *const D_dense = D[1 - clear];

  dt_aligned_pixel_t span = { 0.0f };
  for(int c = 0; c < 3; c++) span[c] = D_dense[c] - D_clear[c];
  const char *const channels[3] = { _("red"), _("green"), _("blue") };
  const int closest = _channel_of_min(span);
  if(span[closest] < NEGADOCTOR_NEUTRALS_MIN_SPAN)
  {
    gchar *text = g_strdup_printf(_("the two neutrals are too close in density to measure the contrast "
                                          "of the layers: %.3f D apart in %s, at least %.2f D needed"),
                                        span[closest], channels[closest], NEGADOCTOR_NEUTRALS_MIN_SPAN);
    _neutrals_status_set(g, text);
    dt_free(text);
    return;
  }

  gchar *text = g_strdup_printf(_("the neutrals are %.3f / %.3f / %.3f D apart"), span[0], span[1], span[2]);
  _neutrals_status_set(g, text);
  dt_free(text);

  const float span_max = v_maxf(span);
  for(int c = 0; c < 3; c++)
    p->wb_high[c] = CLAMPF(span_max / span[c], dt_bauhaus_slider_get_hard_min(g->wb_high_R),
                           dt_bauhaus_slider_get_hard_max(g->wb_high_R));

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->wb_high_R, p->wb_high[0]);
  dt_bauhaus_slider_set(g->wb_high_G, p->wb_high[1]);
  dt_bauhaus_slider_set(g->wb_high_B, p->wb_high[2]);
  dt_gui_freeze_end();

  WB_high_picker_update(self);
  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// The print black adjustment, from Dmax, offset and both white balances, such that the printed values of
// `pixel` range from 0 to + infinity. On a paper, the veil that takes the darkest channel of `pixel`, which the
// paper prints at its D max at most, down to the screen's black, so that no channel of it clips.
static inline float _paper_black(const dt_iop_negadoctor_data_t *const d, const dt_aligned_pixel_t pixel)
{
  dt_aligned_pixel_t RGB;
  if(d->paper)
  {
    dt_iop_negadoctor_data_t unveiled = *d;
    unveiled.paper_black = 0.0f;
    dt_aligned_pixel_t corrected = { 0.0f, 0.0f, 0.0f, 0.0f };
    for(int c = 0; c < 3; c++) corrected[c] = d->density_scale * _corrected_density(d, c, pixel[c]);
    _paper_print(&unveiled, corrected, RGB);
    return -v_minf(RGB);
  }
  // actually, remap between -3.32 EV and infinity for safety because gamma comes later
  for(int c = 0; c < 3; c++) RGB[c] = 0.1f - (1.0f - fast_exp10f(_corrected_density(d, c, pixel[c])));
  return v_maxf(RGB);
}

// The channel density the paper prints at `print` through the veil `black`, NAN if the veil keeps it lighter
static inline float _paper_channel_density(const float print, const float black)
{
  const float unveiled = print * (1.0f + black) - black;
  return (unveiled > 0.0f) ? -log10f(unveiled) : NAN;
}

// The print exposure at which the paper prints the corrected density `corrected` at the log exposure x
static inline float _paper_exposure_for(const dt_iop_negadoctor_data_t *const d, const float corrected, const float x)
{
  const float grade = d->paper_contrast / NEGADOCTOR_PAPER_LOG_EXPOSURE_PER_GRADE;
  return NEGADOCTOR_PAPER_EXPOSURE
         * fast_exp10f((d->paper_contrast * (corrected - NEGADOCTOR_PAPER_GREY_DENSITY)
                        + (1.0f - 0.25f * grade) * d->paper_white - x) / (0.25f * grade));
}

static void apply_auto_black(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_data_t d;
  _data_from_params(p, &d);

  // The pixel the print makes dark in all three channels: the per-channel maxima can each sit on a
  // saturated color, clear on the film in one channel only, whose darkest channel would lift the blacks.
  // Without the pixel itself, fall back to those maxima.
  // On a slide, the pixel it shows dark in all three channels, whose darkest channel the veil takes to
  // NEGADOCTOR_SLIDE_FLOOR of the white, rather than to 0, which would clip the noise of the scan. The veil comes
  // before the contrast, which raises the light it leaves to its power: it aims for the floor's root.
  const gboolean slide = (p->film_stock == DT_FILMSTOCK_SLIDE);
  dt_aligned_pixel_t pixel;
  if(dt_iop_color_picker_get_extreme_pixel(self, DT_COLOR_PICKER_EXTREMES_MAX_OF_MIN, 0, pixel))
    for(int c = 0; c < 4; c++) pixel[c] = slide ? self->picked_color_min[c] : self->picked_color_max[c];
  dt_aligned_pixel_t light = { 0.0f };
  for(int c = 0; c < 3; c++) light[c] = fast_exp10f(d.density_scale * _corrected_density(&d, c, pixel[c]));
  const float floor_light = powf(NEGADOCTOR_SLIDE_FLOOR, 1.0f / d.gamma);
  // A slide printed takes the veil of a paper, over the print
  const float veil = (slide && !d.paper) ? (v_minf(light) - floor_light) / (1.0f - floor_light) : _paper_black(&d, pixel);
  p->black = CLAMPF(veil, dt_bauhaus_slider_get_hard_min(g->black), dt_bauhaus_slider_get_hard_max(g->black));

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->black, p->black);
  dt_gui_freeze_end();

  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// from Dmax, offset, both white balances, and printblack, compute the print exposure adjustment as a scaling factor
// such that the printed values range from 0 to 1
static void apply_auto_exposure(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_data_t d;
  _data_from_params(p, &d);

  dt_aligned_pixel_t RGB;
  // On a paper, the log exposure at which it prints 0.96 through the veil, in its toe just below its white
  const float x = d.paper ? _paper_log_exposure(&d, _paper_channel_density(0.96f, p->black)) : 0.0f;
  // A slide shows its brightest point the lightest: ((exposure / (1 - black)) · (10^corrected - black))^contrast,
  // then through its film's dyes, whose rows sum to 1, so that the exposure scales all three channels alike
  const gboolean slide = (p->film_stock == DT_FILMSTOCK_SLIDE);
  dt_aligned_pixel_t shown = { 0.0f };
  for(int c = 0; c < 3 && slide; c++)
  {
    const float corrected = _corrected_density(&d, c, self->picked_color_max[c]);
    const float light = (fast_exp10f(d.density_scale * corrected) - p->black) / (1.0f - p->black);
    shown[c] = -d.gamma * log10f(fmaxf(light, NEGADOCTOR_PAPER_FLOOR));
  }
  for(int c = 0; c < 3; c++)
  {
    // actually, remap in [0; 0.96] for safety
    if(slide && d.paper)
    {
      // a slide printed: its brightest point's lightest layer at the log exposure x, the paper falling with it
      float layer = 0.0f;
      for(int k = 0; k < 3; k++)
        layer += d.print_density[c][k] * d.density_scale * _corrected_density(&d, k, self->picked_color_max[k]);
      RGB[c] = fast_exp10f(x - d.paper_white - d.paper_contrast * layer);
    }
    else if(slide)
      RGB[c] = powf(0.96f / fast_exp10f(-(d.dyes ? _dye_density(&d, shown, c) : shown[c])), 1.0f / d.gamma);
    else
    {
      const float corrected = _corrected_density(&d, c, self->picked_color_min[c]);
      RGB[c] = d.paper ? _paper_exposure_for(&d, corrected, x) : 0.96f / (1.0f - fast_exp10f(corrected) + p->black);
    }
  }
  p->exposure = CLAMPF(v_minf(RGB), powf(2.0f, dt_bauhaus_slider_get_hard_min(g->exposure)),
                       powf(2.0f, dt_bauhaus_slider_get_hard_max(g->exposure)));
  dt_iop_color_picker_set_deciding_channel(self, _channel_of_min(RGB));

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->exposure, log2f(p->exposure));
  dt_gui_freeze_end();

  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// Kodak's Cineon aims: mid grey at code 470 prints at 18 % reflectance, diffuse white at code 685 at 90 %,
// 215 codes of 0.002 D above it.
#define NEGADOCTOR_GREY_PRINT 0.18f
#define NEGADOCTOR_WHITE_PRINT 0.90f
#define NEGADOCTOR_WHITE_ABOVE_GREY 0.43f

// The print value before the paper gloss that the gloss turns into `print`, which must be below 1.
static inline float _unglossed(const float print, const float soft_clip)
{
  return (print > soft_clip) ? soft_clip - (1.0f - soft_clip) * logf(1.0f - (print - soft_clip) / (1.0f - soft_clip))
                             : print;
}

// The wand's saturation. Without a paper, none: the grade raises each channel to its power, so the colors follow
// the contrast of the tones, as a print's channels each follow its curve. On a full paper profile, none too: its
// curve and dyes give the colors, the generic paper's included. Measured against spektrafilm's print of each layer
// through its own curve, over channel log exposures up to 0.4 off the neutral's, the saturation closest in
// CIEDE2000 is 0 within 0.02 for seven papers and -0.04 for Ultra Endura, where it takes the mean from 2.86 to
// 2.83. With a paper's primaries only, its dyes take the channels' density differences about the neutral down by
// the square root of their matrix's determinant, on average over their directions: its rows sum to 1, so the
// neutral is an eigenvector of eigenvalue 1 and the other two multiply to the determinant, 0.32 to 0.40 for the
// papers and 0.57 for the generic paper. The saturation makes up for it, so that the colors are as strong as
// without a paper, in the paper's hues.
static inline float _auto_saturation(const dt_iop_negadoctor_params_t *const p)
{
  if(!_paper_dyes(p) || _paper_mode(p)) return 0.0f;

  const float(*const M)[3] = _paper_density[p->paper];
  const float det = M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0])
                    + M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]);
  return 1.0f / sqrtf(det) - 1.0f;
}

// log(1 + black - 10^corrected) in channel c for the film transmittance `value`, made `denser` D denser: the log
// of the print before exposure and grade.
static inline float _log_print(const dt_iop_negadoctor_params_t *const p, const dt_iop_negadoctor_data_t *const d,
                               const float value, const int c, const float denser)
{
  return logf(1.0f + p->black - fast_exp10f(_corrected_density(d, c, value) - d->wb_high[c] * denser));
}

// The wand's grade and exposure without a paper: (exposure · print)^grade = aim at grey and white, two equations,
// linear in grade and log(exposure). The white is the channel that prints lightest.
static void _auto_print_without_paper(dt_iop_module_t *self, const dt_iop_negadoctor_data_t *const d)
{
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  const float log_grey = logf(_unglossed(NEGADOCTOR_GREY_PRINT, p->soft_clip));
  const float log_white = logf(_unglossed(NEGADOCTOR_WHITE_PRINT, p->soft_clip));
  dt_aligned_pixel_t white = { 0.0f };
  for(int c = 0; c < 3; c++) white[c] = _log_print(p, d, self->picked_color_min[c], c, 0.0f);
  const int closest = _channel_of_max(white);
  dt_iop_color_picker_set_deciding_channel(self, closest);
  const float print_white = white[closest];
  const float print_grey = _log_print(p, d, self->picked_color_min[closest], closest, -NEGADOCTOR_WHITE_ABOVE_GREY);

  // A paper black so low that the grey prints at zero or below (it prints darker than the white, so it reaches
  // zero first) has no solution: keep exposure and grade.
  if(isfinite(print_grey) && print_white > print_grey)
  {
    p->gamma = CLAMPF((log_white - log_grey) / (print_white - print_grey), dt_bauhaus_slider_get_hard_min(g->gamma),
                      dt_bauhaus_slider_get_hard_max(g->gamma));
    // Once the grade is clamped, the grey misses its aim and the white, which was picked, keeps it.
    p->exposure = CLAMPF(expf(log_white / p->gamma - print_white), powf(2.0f, dt_bauhaus_slider_get_hard_min(g->exposure)),
                         powf(2.0f, dt_bauhaus_slider_get_hard_max(g->exposure)));

    if(p->version == DT_NEGADOCTOR_V2)
      p->offset = CLAMPF(_auto_saturation(p), dt_bauhaus_slider_get_hard_min(g->saturation),
                         dt_bauhaus_slider_get_hard_max(g->saturation));
  }
}

// The luminance of the print of the corrected densities on a paper, its dyes and veil included
static inline float _paper_luminance(const dt_iop_negadoctor_data_t *const d, const dt_aligned_pixel_t corrected)
{
  dt_aligned_pixel_t print;
  _paper_print(d, corrected, print);
  return _rec2020_to_xyz_d50[1][0] * print[0] + _rec2020_to_xyz_d50[1][1] * print[1]
         + _rec2020_to_xyz_d50[1][2] * print[2];
}

// The print exposure, in EV within [low, high], at which the paper prints `corrected` at the luminance `aim` with
// the grade, which a larger exposure prints lighter: by bisection. d is left at that grade and exposure.
static float _paper_ev_for_luminance(dt_iop_negadoctor_data_t *const d, const dt_aligned_pixel_t corrected,
                                     const float grade, const float aim, float low, float high)
{
  d->paper_contrast = grade * NEGADOCTOR_PAPER_LOG_EXPOSURE_PER_GRADE;
  for(int k = 0; k < 40; k++)
  {
    const float mid = 0.5f * (low + high);
    d->paper_exposure = _paper_offset(d->paper_white, grade, exp2f(mid));
    if(_paper_luminance(d, corrected) < aim)
      low = mid;
    else
      high = mid;
  }
  const float ev = 0.5f * (low + high);
  d->paper_exposure = _paper_offset(d->paper_white, grade, exp2f(ev));
  return ev;
}

// The wand's grade and exposure on a paper: the white prints at the white aim's luminance and the grey at the grey
// aim's, through the paper's curve, dyes and veil, so that a white whose channels the film does not hold equal still
// prints as light as the aim. For a grade, one exposure prints the white at its aim; with the white held there, a
// higher grade prints the grey darker: both by bisection. The white is each channel's densest value on the film, the
// grey 0.43 D clearer in each. The paper has no gloss, and the colors follow its curve: no saturation.
static void _auto_print_on_paper(dt_iop_module_t *self, const dt_iop_negadoctor_data_t *const d)
{
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  dt_aligned_pixel_t white = { 0.0f };
  dt_aligned_pixel_t grey = { 0.0f };
  for(int c = 0; c < 3; c++)
  {
    white[c] = _corrected_density(d, c, self->picked_color_min[c]);
    grey[c] = white[c] + d->wb_high[c] * NEGADOCTOR_WHITE_ABOVE_GREY;
  }
  dt_iop_color_picker_set_deciding_channel(self, _channel_of_min(white));

  // A veil so light that it prints black itself lighter than 18 % has no solution: keep exposure and grade.
  if(!isfinite(_paper_channel_density(NEGADOCTOR_GREY_PRINT, p->black))) return;

  dt_iop_negadoctor_data_t print = *d;
  print.paper_black = p->black;
  print.paper_saturation = 1.0f;
  const float ev_low = dt_bauhaus_slider_get_hard_min(g->exposure);
  const float ev_high = dt_bauhaus_slider_get_hard_max(g->exposure);
  // Once the grade is clamped, the grey misses its aim and the white, which was picked, keeps it.
  float low = dt_bauhaus_slider_get_hard_min(g->gamma);
  float high = dt_bauhaus_slider_get_hard_max(g->gamma);
  for(int k = 0; k < 32; k++)
  {
    const float mid = 0.5f * (low + high);
    _paper_ev_for_luminance(&print, white, mid, NEGADOCTOR_WHITE_PRINT, ev_low, ev_high);
    if(_paper_luminance(&print, grey) > NEGADOCTOR_GREY_PRINT)
      low = mid;
    else
      high = mid;
  }
  p->gamma = 0.5f * (low + high);
  p->exposure = exp2f(_paper_ev_for_luminance(&print, white, p->gamma, NEGADOCTOR_WHITE_PRINT, ev_low, ev_high));
  p->offset = 0.0f;
}

// Set the paper black as its own picker would in that picker's area, then print exposure and paper grade from the
// film settings and that black, so that the brightest point of the picked area, a white that keeps its detail,
// prints as diffuse white and a density 0.43 D clearer than it as mid grey, at their Cineon reflectances, in the
// channel closest to white; in v2, set the saturation as its own wand does.
// The brightest point is each channel's densest value on the film, as the print exposure picker takes it, and
// the channel that prints it lightest sets both aims, so that no channel of the white passes 90 %. The white is
// the frame's own: Cineon's aims sit at fixed densities, which only a normally exposed negative reaches, so an
// underexposed frame printed from them comes out dark. On a paper, the aims are the luminances of the white and the
// grey printed through its curve, dyes and veil, all three channels together.
static void apply_auto_print(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_data_t d;
  _data_from_params(p, &d);

  // The white and the grey print on the paper black: it comes first. Its area is that picker's, which is not
  // shown: the one it last had or, until it had one, the one it starts with. If it cannot be read, the black stays.
  dt_aligned_pixel_t darkest;
  if(!dt_iop_color_picker_measure_max_of_min(g->black, darkest))
    p->black = CLAMPF(_paper_black(&d, darkest), dt_bauhaus_slider_get_hard_min(g->black),
                      dt_bauhaus_slider_get_hard_max(g->black));

  if(d.paper)
    _auto_print_on_paper(self, &d);
  else
    _auto_print_without_paper(self, &d);

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->black, p->black);
  dt_bauhaus_slider_set(g->exposure, log2f(p->exposure));
  dt_bauhaus_slider_set(g->gamma, p->gamma);
  dt_bauhaus_slider_set(g->saturation, p->offset);
  dt_gui_freeze_end();

  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}


// The button of the saturation slider: the wand's saturation, for the gloss and the paper as they stand
static void _auto_saturation_callback(GtkWidget *quad __attribute__((unused)), dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  p->offset = CLAMPF(_auto_saturation(p), dt_bauhaus_slider_get_hard_min(g->saturation),
                     dt_bauhaus_slider_get_hard_max(g->saturation));

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->saturation, p->offset);
  dt_gui_freeze_end();

  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

void color_picker_apply(dt_iop_module_t *self, GtkWidget *picker, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  (void)pipe;
  (void)piece;
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);

  if     (picker == g->Dmin_sampler)
    apply_auto_Dmin(self);
  else if(picker == g->WB_high_sampler)
    apply_auto_WB_high(self);
  else if(picker == g->neutral_sampler[2])
    apply_auto_neutral(self);
  else if(picker == g->neutral_sampler[0])
    apply_auto_neutrals(self, 0);
  else if(picker == g->neutral_sampler[1])
    apply_auto_neutrals(self, 1);
  else if(picker == g->offset)
    apply_auto_offset(self);
  else if(picker == g->black_point_sampler)
    apply_auto_black_point(self);
  else if(picker == g->D_max)
    apply_auto_Dmax(self);
  else if(picker == g->WB_low_sampler)
    apply_auto_WB_low(self);
  else if(picker == g->exposure)
    apply_auto_exposure(self);
  else if(picker == g->black)
    apply_auto_black(self);
  else if(picker == g->auto_print)
    apply_auto_print(self);
  else
    fprintf(stderr, "[negadoctor] unknown color picker\n");
}

// Folding the layer calibration away turns off its picker that is on, as leaving a page does: it would go on
// sampling for a button the user can no longer see
static void _layers_toggled(GtkToggleButton *toggle, dt_iop_module_t *self)
{
  const dt_iop_negadoctor_gui_data_t *const g = (const dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  if(gtk_toggle_button_get_active(toggle)) return;
  if(gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->neutral_sampler[0]))
     || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->neutral_sampler[1]))
     || gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->WB_high_sampler)))
    dt_iop_color_picker_reset(self, FALSE);
}

// The slide's print list writes the paper field, which a slide reads as the paper it prints on, none for any other
// value. A print changes what the sliders show, as the film stock does.
static void _slide_paper_callback(GtkWidget *combobox, dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  p->paper = (dt_iop_negadoctor_paper_t)GPOINTER_TO_INT(dt_bauhaus_combobox_get_data(combobox));
  gui_changed(self, combobox, NULL);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_negadoctor_gui_data_t *g = IOP_GUI_ALLOC(negadoctor);

  g->notebook = dt_ui_notebook_new();
  // Each page holds its own pickers (Dmin, D_max, offset, white balance samplers,
  // black/exposure); reset any active one when the page it lives on is switched
  // away from.
  dt_ui_notebook_set_picker_owner(g->notebook, self);

  // Page FILM PROPERTIES
  GtkWidget *page1 = self->gui->widget = dt_ui_notebook_page(g->notebook, N_("film properties"), NULL);

  // Dmin

  g->Dmin_section = dt_ui_section_label_new(_("color of the film base"));
  gtk_box_pack_start(GTK_BOX(page1), g->Dmin_section, FALSE, FALSE, 0);
  g->light_section = dt_ui_section_label_new(_("color of the bare light"));
  gtk_box_pack_start(GTK_BOX(page1), g->light_section, FALSE, FALSE, 0);

  GtkWidget *row1 = GTK_WIDGET(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING));

  g->Dmin_picker = gtk_color_button_new();
  gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(g->Dmin_picker), FALSE);
  gtk_color_button_set_title(GTK_COLOR_BUTTON(g->Dmin_picker), _("select color of film material from a swatch"));
  gtk_box_pack_start(GTK_BOX(row1), GTK_WIDGET(g->Dmin_picker), TRUE, TRUE, 0);
  g_signal_connect(G_OBJECT(g->Dmin_picker), "color-set", G_CALLBACK(Dmin_picker_callback), self);

  g->Dmin_sampler = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, row1);
  gtk_widget_set_tooltip_text(g->Dmin_sampler , _("Pick color of film material from image"));

  gtk_box_pack_start(GTK_BOX(page1), GTK_WIDGET(row1), FALSE, FALSE, 0);

  g->Dmin_R = dt_bauhaus_slider_from_params(self, "Dmin[0]");
  dt_bauhaus_slider_set_digits(g->Dmin_R, 4);
  dt_bauhaus_slider_set_format(g->Dmin_R, "%");
  dt_bauhaus_slider_set_factor(g->Dmin_R, 100);
  dt_bauhaus_widget_set_label(g->Dmin_R, N_("D min red component"));
  gtk_widget_set_tooltip_text(g->Dmin_R, _("Adjust the color and shade of the film transparent base.\n"
                                           "This value depends on the film material, \n"
                                           "the chemical fog produced while developing the film,\n"
                                           "and the scanner white balance."));

  g->Dmin_G = dt_bauhaus_slider_from_params(self, "Dmin[1]");
  dt_bauhaus_slider_set_digits(g->Dmin_G, 4);
  dt_bauhaus_slider_set_format(g->Dmin_G, "%");
  dt_bauhaus_slider_set_factor(g->Dmin_G, 100);
  dt_bauhaus_widget_set_label(g->Dmin_G, N_("D min green component"));
  gtk_widget_set_tooltip_text(g->Dmin_G, _("Adjust the color and shade of the film transparent base.\n"
                                           "This value depends on the film material, \n"
                                           "the chemical fog produced while developing the film,\n"
                                           "and the scanner white balance."));

  g->Dmin_B = dt_bauhaus_slider_from_params(self, "Dmin[2]");
  dt_bauhaus_slider_set_digits(g->Dmin_B, 4);
  dt_bauhaus_slider_set_format(g->Dmin_B, "%");
  dt_bauhaus_slider_set_factor(g->Dmin_B, 100);
  dt_bauhaus_widget_set_label(g->Dmin_B, N_("D min blue component"));
  gtk_widget_set_tooltip_text(g->Dmin_B, _("Adjust the color and shade of the film transparent base.\n"
                                           "This value depends on the film material, \n"
                                           "the chemical fog produced while developing the film,\n"
                                           "and the scanner white balance."));

  // D max

  g->D_max_section = dt_ui_section_label_new(_("dynamic range of the film"));
  gtk_box_pack_start(GTK_BOX(page1), g->D_max_section, FALSE, FALSE, 0);

  g->D_max = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, dt_bauhaus_slider_from_params(self, "D_max"));
  dt_color_picker_set_extremes(g->D_max, DT_COLOR_PICKER_EXTREMES_MIN);
  dt_bauhaus_slider_set_format(g->D_max, " D");
  gtk_widget_set_tooltip_text(g->D_max, _("Scale of the density range. It only sets the contrast;\n"
                                          "it does not change the density read in the image.\n"
                                          "Default 2.046 D (Cineon). The picker sets it to the densest value it finds."));
  // The calibration of the layers, their contrast: a property of the film, its development and the scan, not of the
  // scene. Set once for a roll, it folds away, and the sliders made from params below go into it.
  dt_gui_new_collapsible_section(&g->layers, "plugins/darkroom/negadoctor/expand_layers", _("layer calibration"),
                                 GTK_BOX(page1), GTK_PACK_START);
  self->gui->widget = GTK_WIDGET(g->layers.container);
  GtkWidget *const layers = self->gui->widget;

  // v2: measured between two neutrals
  const char *const neutral_labels[2] = { N_("darker neutral"), N_("lighter neutral") };
  const char *const neutral_tooltips[2] = {
    _("Pick a neutral area below the mid tones, such as the second darkest grey\n"
      "of a chart, but not its black: in the deep shadows the film flattens the colors.\n"
      "With the lighter neutral, it measures the contrast of each layer, a property\n"
      "of the film, its development and the scan: set it once for a roll.\n"
      "Two greys well apart, but both clear of the black and the white,\n"
      "keep the most tones neutral.\n"
      "The black points stay: the white balance and the black point\n"
      "of each frame are set on the corrections page."),
    _("Pick a neutral area above the mid tones, such as the second lightest grey\n"
      "of a chart, rather than its white.\n"
      "With the darker neutral, it measures the contrast of each layer, a property\n"
      "of the film, its development and the scan: set it once for a roll.\n"
      "Two greys well apart, but both clear of the black and the white,\n"
      "keep the most tones neutral.\n"
      "The black points stay: the white balance and the black point\n"
      "of each frame are set on the corrections page.")
  };
  for(int k = 0; k < 2; k++)
  {
    g->neutral_row[k] = GTK_WIDGET(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING));
    gtk_box_pack_start(GTK_BOX(g->neutral_row[k]), dt_ui_label_new(_(neutral_labels[k])), TRUE, TRUE, 0);
    g->neutral_sampler[k] = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, g->neutral_row[k]);
    gtk_widget_set_tooltip_text(g->neutral_sampler[k], neutral_tooltips[k]);
    gtk_box_pack_start(GTK_BOX(layers), g->neutral_row[k], FALSE, FALSE, 0);
  }
  g->neutrals_status = dt_ui_label_new("");
  gtk_label_set_line_wrap(GTK_LABEL(g->neutrals_status), TRUE);
  gtk_label_set_ellipsize(GTK_LABEL(g->neutrals_status), PANGO_ELLIPSIZE_NONE);
  gtk_widget_set_no_show_all(g->neutrals_status, TRUE);
  gtk_box_pack_start(GTK_BOX(layers), g->neutrals_status, FALSE, FALSE, 0);

  // v1: a swatch, and a picker that neutralizes one area against the black points
  g->WB_high_row = GTK_WIDGET(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING));
  GtkWidget *row2 = g->WB_high_row;

  g->WB_high_picker = gtk_color_button_new();
  gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(g->WB_high_picker), FALSE);
  gtk_color_button_set_title(GTK_COLOR_BUTTON(g->WB_high_picker), _("select color of illuminant from a swatch"));
  gtk_box_pack_start(GTK_BOX(row2), GTK_WIDGET(g->WB_high_picker), TRUE, TRUE, 0);
  g_signal_connect(G_OBJECT(g->WB_high_picker), "color-set", G_CALLBACK(WB_high_picker_callback), self);

  g->WB_high_norm = dt_action_button_new((dt_lib_module_t *)self, N_("normalize"), Wb_high_norm_callback, self, _("normalize highlight white balance settings"), 0, 0);
  gtk_box_pack_start(GTK_BOX(row2), GTK_WIDGET(g->WB_high_norm), FALSE, FALSE, 0);

  g->WB_high_sampler = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, row2);
  gtk_widget_set_tooltip_text(g->WB_high_sampler , _("Pick illuminant color from image"));

  gtk_box_pack_start(GTK_BOX(layers), GTK_WIDGET(row2), FALSE, FALSE, 0);

  g->wb_high_R = dt_bauhaus_slider_from_params(self, "wb_high[0]");
  dt_bauhaus_widget_set_label(g->wb_high_R, N_("red layer contrast"));
  g->wb_high_G = dt_bauhaus_slider_from_params(self, "wb_high[1]");
  dt_bauhaus_widget_set_label(g->wb_high_G, N_("green layer contrast"));
  g->wb_high_B = dt_bauhaus_slider_from_params(self, "wb_high[2]");
  dt_bauhaus_widget_set_label(g->wb_high_B, N_("blue layer contrast"));

  const char *const wb_high_tooltip
      = _("Contrast of this layer of the film against the others, as the scan sees it:\n"
          "it multiplies the density of the channel above its black point,\n"
          "so the black point and the paper white keep their color.\n"
          "It depends on the film, its development and the scan, not on the scene:\n"
          "set it once for a roll, from two neutrals, and copy it to its other frames.\n"
          "The color cast of the light belongs to each frame: the white balance\n"
          "picker of the corrections page puts it into the black points.");
  GtkWidget *const wb_highs[3] = { g->wb_high_R, g->wb_high_G, g->wb_high_B };
  for(int c = 0; c < 3; c++) gtk_widget_set_tooltip_text(wb_highs[c], wb_high_tooltip);
  g_signal_connect(G_OBJECT(g->layers.toggle), "toggled", G_CALLBACK(_layers_toggled), self);

  // Page CORRECTIONS
  GtkWidget *page2 = self->gui->widget = dt_ui_notebook_page(g->notebook, N_("corrections"), NULL);

  // the black point, which the shadows color cast then corrects
  gtk_box_pack_start(GTK_BOX(page2), dt_ui_section_label_new(_("exposure of the film")), FALSE, FALSE, 0);

  g->density_unit = dt_bauhaus_combobox_from_conf(dt_bauhaus_get_global(), DT_GUI_MODULE(self),
                                                  "plugins/darkroom/negadoctor/density_unit");
  gtk_box_pack_start(GTK_BOX(page2), g->density_unit, FALSE, FALSE, 0);
  g_signal_connect(G_OBJECT(g->density_unit), "value-changed", G_CALLBACK(_density_unit_callback), self);

  // v1: the bias

  g->offset = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, dt_bauhaus_slider_from_params(self, "offset"));
  dt_color_picker_set_extremes(g->offset, DT_COLOR_PICKER_EXTREMES_MAX);
  gtk_widget_set_tooltip_text(g->offset, _("This is the density of the blacks above the film base,\n"
                                           "which is printed at the paper black.\n"
                                           "Correct the exposure error of the image on the film, made when shooting,\n"
                                           "for all RGB channels, before the inversion, so blacks are neither clipped or too pale.\n"
                                           "The exposure of the scanner is cancelled by the film base color,\n"
                                           "once it is picked on the same scan."));

  // v2: one black point per channel, which holds both the bias and the shadows color cast
  g->black_point_row = GTK_WIDGET(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING));
  // its label, as the sliders', is set by gui_changed(): a slide shows the black points at white
  g->black_point_label = dt_ui_label_new("");
  gtk_box_pack_start(GTK_BOX(g->black_point_row), g->black_point_label, TRUE, TRUE, 0);
  // the densities the picker took, left of the picker, which packs itself at the end of the row
  g->black_point_density = dt_ui_label_new("");
  gtk_widget_set_tooltip_text(g->black_point_density,
                              _("Densities above the film base, in red, green and blue,\n"
                                "of the pixel the black point picker took."));
  gtk_box_pack_start(GTK_BOX(g->black_point_row), g->black_point_density, FALSE, FALSE, 0);
  g->black_point_sampler = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, g->black_point_row);
  dt_color_picker_set_extremes(g->black_point_sampler, DT_COLOR_PICKER_EXTREMES_MAX_OF_MIN);
  dt_color_picker_set_channel_scale(g->black_point_sampler, _picker_channel_scale);
  // its tooltip depends on the film, and is set with the labels the film shows
  gtk_box_pack_start(GTK_BOX(page2), g->black_point_row, FALSE, FALSE, 0);

  // v2: the white balance of the frame, the color of the black points from one neutral, which keeps their level
  g->neutral_row[2] = GTK_WIDGET(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING));
  gtk_box_pack_start(GTK_BOX(g->neutral_row[2]), dt_ui_label_new(_("white balance")), TRUE, TRUE, 0);
  g->neutral_sampler[2] = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, g->neutral_row[2]);
  gtk_widget_set_tooltip_text(g->neutral_sampler[2],
                              _("Pick a neutral area of the frame to remove the color cast of the light:\n"
                                "the black points get the color that prints it neutral.\n"
                                "A mid grey is safer than a black, where the film flattens the colors.\n"
                                "The contrast of the layers and the level of the blacks stay."));
  gtk_box_pack_start(GTK_BOX(page2), g->neutral_row[2], FALSE, FALSE, 0);

  g->black_point_R = dt_bauhaus_slider_from_params(self, "black_point[0]");
  dt_bauhaus_widget_set_label(g->black_point_R, N_("black point red"));
  g->black_point_G = dt_bauhaus_slider_from_params(self, "black_point[1]");
  dt_bauhaus_widget_set_label(g->black_point_G, N_("black point green"));
  g->black_point_B = dt_bauhaus_slider_from_params(self, "black_point[2]");
  dt_bauhaus_widget_set_label(g->black_point_B, N_("black point blue"));

  GtkWidget *const black_points[3] = { g->black_point_R, g->black_point_G, g->black_point_B };
  const char *const black_point_tooltips[3] = {
    _("Density of the blacks above the film base in the red channel,\n"
      "which is printed at the paper black. Raising it darkens\n"
      "the red of the print, so the blacks get more cyan."),
    _("Density of the blacks above the film base in the green channel,\n"
      "which is printed at the paper black. Raising it darkens\n"
      "the green of the print, so the blacks get more magenta."),
    _("Density of the blacks above the film base in the blue channel,\n"
      "which is printed at the paper black. Raising it darkens\n"
      "the blue of the print, so the blacks get more yellow.")
  };
  for(int c = 0; c < 3; c++) gtk_widget_set_tooltip_text(black_points[c], black_point_tooltips[c]);

  // v1: the shadows color cast, which scales the bias
  g->WB_low_section = dt_ui_section_label_new(_("shadows color cast"));
  gtk_box_pack_start(GTK_BOX(page2), g->WB_low_section, FALSE, FALSE, 0);

  g->WB_low_row = GTK_WIDGET(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING));
  GtkWidget *row3 = g->WB_low_row;

  g->WB_low_picker = gtk_color_button_new();
  gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(g->WB_low_picker), FALSE);
  gtk_color_button_set_title(GTK_COLOR_BUTTON(g->WB_low_picker), _("select color of shadows from a swatch"));
  gtk_box_pack_start(GTK_BOX(row3), GTK_WIDGET(g->WB_low_picker), TRUE, TRUE, 0);
  g_signal_connect(G_OBJECT(g->WB_low_picker), "color-set", G_CALLBACK(WB_low_picker_callback), self);

  g->WB_low_norm = dt_action_button_new((dt_lib_module_t *)self, N_("normalize"), Wb_low_norm_callback, self, _("normalize shadows white balance settings"), 0, 0);
  gtk_box_pack_start(GTK_BOX(row3), GTK_WIDGET(g->WB_low_norm), FALSE, FALSE, 0);

  g->WB_low_sampler = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, row3);
  gtk_widget_set_tooltip_text(g->WB_low_sampler, _("Pick shadows color from image"));

  gtk_box_pack_start(GTK_BOX(page2), GTK_WIDGET(row3), FALSE, FALSE, 0);

  g->wb_low_R = dt_bauhaus_slider_from_params(self, "wb_low[0]");
  dt_bauhaus_widget_set_label(g->wb_low_R, N_("shadows red offset"));
  gtk_widget_set_tooltip_text(g->wb_low_R, _("Correct the color cast in shadows so blacks are\n"
                                             "truly achromatic. Setting this value before\n"
                                             "the highlights illuminant white balance will help\n"
                                             "recovering the global white balance in difficult cases."));

  g->wb_low_G = dt_bauhaus_slider_from_params(self, "wb_low[1]");
  dt_bauhaus_widget_set_label(g->wb_low_G, N_("shadows green offset"));
  gtk_widget_set_tooltip_text(g->wb_low_G, _("Correct the color cast in shadows so blacks are\n"
                                             "truly achromatic. Setting this value before\n"
                                             "the highlights illuminant white balance will help\n"
                                             "recovering the global white balance in difficult cases."));

  g->wb_low_B = dt_bauhaus_slider_from_params(self, "wb_low[2]");
  dt_bauhaus_widget_set_label(g->wb_low_B, N_("shadows blue offset"));
  gtk_widget_set_tooltip_text(g->wb_low_B, _("Correct the color cast in shadows so blacks are\n"
                                             "truly achromatic. Setting this value before\n"
                                             "the highlights illuminant white balance will help\n"
                                             "recovering the global white balance in difficult cases."));

  // Page PRINT PROPERTIES
  GtkWidget *page3 = self->gui->widget = dt_ui_notebook_page(g->notebook, N_("print properties"), NULL);

  // the paper first: it decides what the sliders below do, which of them show and what the wand aims for.
  // Only v2's color negative prints on one, and gui_changed() hides the section otherwise.
  g->paper_section = dt_ui_section_label_new(_("Virtual paper properties"));
  gtk_box_pack_start(GTK_BOX(page3), g->paper_section, FALSE, FALSE, 0);

  g->print = dt_bauhaus_combobox_from_params(self, "print");
  gtk_widget_set_tooltip_text(g->print, _("How the print is made.\n"
                                          "\n"
                                          "- None: prints the grade as a power and takes the channels\n"
                                          "  as the primaries of the working RGB.\n"
                                          "\n"
                                          "- Paper primaries: makes the same print as \"none\" and shows it\n"
                                          "  through the paper's three dyes.\n"
                                          "\n"
                                          "- Full paper profile: prints through the paper's curve and its dyes.\n"
                                          "\n"
                                          "Switching between the full paper profile and the other two keeps\n"
                                          "the sliders: run the wand again to set them for the new print."));

  g->paper = dt_bauhaus_combobox_from_params(self, "paper");
  gtk_widget_set_tooltip_text(g->paper, _("The paper, or the print film, that makes the print.\n"
                                          "Its curve gives the tones, from its white to its black.\n"
                                          "Its dyes give the colors, less saturated than RGB primaries.\n"
                                          "The generic paper has the papers' mean curve and the hues\n"
                                          "of their dyes, as saturated as Rec. 2020 allows."));

  // the paper a slide prints on, in the paper field, which gui_changed() shows in place of the paper's section
  g->slide_paper = dt_bauhaus_combobox_new(dt_bauhaus_get_global(), DT_GUI_MODULE(self));
  dt_bauhaus_widget_set_label(g->slide_paper, N_("print on"));
  dt_bauhaus_combobox_add_full(g->slide_paper, _("none (the slide itself)"), DT_BAUHAUS_COMBOBOX_ALIGN_RIGHT,
                               GINT_TO_POINTER(DT_NEGADOCTOR_PAPER_NONE), NULL, TRUE);
  dt_bauhaus_combobox_add_full(g->slide_paper, _("Cibachrome (approximate)"), DT_BAUHAUS_COMBOBOX_ALIGN_RIGHT,
                               GINT_TO_POINTER(DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC), NULL, TRUE);
  dt_bauhaus_combobox_add_full(g->slide_paper, _("Cibachrome, soft toe and shoulder (approximate)"),
                               DT_BAUHAUS_COMBOBOX_ALIGN_RIGHT,
                               GINT_TO_POINTER(DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC_SOFT), NULL, TRUE);
  gtk_widget_set_tooltip_text(g->slide_paper, _("The paper the slide is printed on, or none to show the slide\n"
                                                "itself, as on a light table.\n"
                                                "Cibachrome, Ilfochrome Classic, is a positive paper with its\n"
                                                "own contrast and colors: its dyes are Ilford's, but its curve\n"
                                                "is approximate, built from the three figures Ilford publishes.\n"
                                                "The soft toe and shoulder version measures Ilford's exposure\n"
                                                "range as a black and white paper's: the highlights and\n"
                                                "shadows roll off more gently. About 0.6 EV less exposure\n"
                                                "prints its midtones as the first one does.\n"
                                                "The film set above takes the scan to the paper's layers,\n"
                                                "which do not read the slide as the LEDs do: without one,\n"
                                                "the print takes the scan's densities as they are."));
  gtk_box_pack_start(GTK_BOX(page3), g->slide_paper, FALSE, FALSE, 0);
  g_signal_connect(G_OBJECT(g->slide_paper), "value-changed", G_CALLBACK(_slide_paper_callback), self);

  // the wand sets the sliders below it for the paper above it
  GtkWidget *auto_print_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING);
  g->auto_print_label = gtk_label_new(_("Auto tune print"));
  gtk_label_set_xalign(GTK_LABEL(g->auto_print_label), 0.0f);
  gtk_label_set_ellipsize(GTK_LABEL(g->auto_print_label), PANGO_ELLIPSIZE_END);
  gtk_box_pack_start(GTK_BOX(auto_print_row), g->auto_print_label, TRUE, TRUE, 0);
  g->auto_print = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, auto_print_row);
  dt_color_picker_set_extremes(g->auto_print, DT_COLOR_PICKER_EXTREMES_MIN);
  dtgtk_togglebutton_set_paint(DTGTK_TOGGLEBUTTON(g->auto_print), dtgtk_cairo_paint_wand, 0, NULL);
  // its tooltip depends on the version, and is set with the widgets the version shows
  gtk_box_pack_start(GTK_BOX(page3), auto_print_row, FALSE, FALSE, 0);

  // the light through the negative onto the paper and the paper's response, in the order the print without a
  // paper applies them: the exposure and the black on the light, then the grade and the saturation, then the gloss.
  // On a full paper profile the exposure still comes before the grade, but the black is a veil over the print, last.
  gtk_box_pack_start(GTK_BOX(page3), dt_ui_section_label_new(_("virtual print emulation")), FALSE, FALSE, 0);

  g->exposure = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, dt_bauhaus_slider_from_params(self, "exposure"));
  dt_color_picker_set_extremes(g->exposure, DT_COLOR_PICKER_EXTREMES_MIN);
  dt_bauhaus_slider_set_soft_min(g->exposure, -1.0);
  dt_bauhaus_slider_set_soft_max(g->exposure, 1.0);
  dt_bauhaus_slider_set_default(g->exposure, 0.0);
  dt_bauhaus_slider_set_format(g->exposure, _(" EV"));
  gtk_widget_set_tooltip_text(g->exposure, _("Correct the printing exposure after inversion to adjust\n"
                                             "the global contrast and avoid clipping highlights.\n"
                                             "The picker brings the brightest point of the area just below white:\n"
                                             "pick a very bright part that should keep its detail,\n"
                                             "not a light source, a specular reflection or dust."));

  g->black =dt_color_picker_new(self, DT_COLOR_PICKER_AREA, dt_bauhaus_slider_from_params(self, "black"));
  dt_color_picker_set_extremes(g->black, DT_COLOR_PICKER_EXTREMES_MAX_OF_MIN);
  dt_color_picker_set_channel_scale(g->black, _picker_channel_scale);
  dt_bauhaus_slider_set_digits(g->black, 4);
  dt_bauhaus_slider_set_factor(g->black, 100);
  dt_bauhaus_slider_set_format(g->black, "%");
  gtk_widget_set_tooltip_text(g->black, _("Correct the density of black after the inversion,\n"
                                          "to adjust the global contrast while avoiding clipping shadows.\n"
                                          "\n"
                                          "On a paper, the print's black is the paper's own, at 0 %:\n"
                                          "raise it to veil the print, lower it to take the black\n"
                                          "down to the screen's. The picker takes the darkest point\n"
                                          "of the area to the screen's black."));

  g->gamma = dt_bauhaus_slider_from_params(self, "gamma");
  dt_bauhaus_slider_set_soft_range(g->gamma, 1.0f, 10.0f);
  // its label, factor and tooltip are set by gui_changed(): a slide shows it as a contrast

  // v2: the saturation, kept in the field v1 uses for the bias, with the button that sets it in the
  // slider's own icon space, where the pickers of the sliders above sit
  g->saturation = dt_bauhaus_slider_from_params(self, "offset");
  dt_bauhaus_widget_set_label(g->saturation, N_("paper saturation"));
  dt_bauhaus_slider_set_factor(g->saturation, 100.0f);
  dt_bauhaus_slider_set_digits(g->saturation, 1);
  dt_bauhaus_slider_set_format(g->saturation, "%");
  gtk_widget_set_tooltip_text(g->saturation, _("The paper grade raises the colors with the contrast.\n"
                                               "At 0 %, they follow the grade, as in v1,\n"
                                               "and on a paper, its curve.\n"
                                               "Lower it to raise the grade without saturating the colors,\n"
                                               "-100 % prints in grey. The neutrals do not change.\n"
                                               "The wand sets it to 0 %, and with the paper's primaries only,\n"
                                               "to what makes up for its dyes' desaturation."));
  dt_bauhaus_widget_set_quad_paint(g->saturation, dtgtk_cairo_paint_wand, 0, NULL);
  dt_bauhaus_widget_set_quad_toggle(g->saturation, FALSE);
  g_signal_connect(G_OBJECT(g->saturation), "quad-pressed", G_CALLBACK(_auto_saturation_callback), self);

  g->soft_clip = dt_bauhaus_slider_from_params(self, "soft_clip");
  dt_bauhaus_slider_set_factor(g->soft_clip, 100);
  dt_bauhaus_slider_set_digits(g->soft_clip, 4);
  dt_bauhaus_slider_set_format(g->soft_clip, "%");
  gtk_widget_set_tooltip_text(g->soft_clip, _("Gradually compress specular highlights past this value\n"
                                              "to avoid clipping while pushing the exposure for mid-tones.\n"
                                              "This somewhat reproduces the behaviour of matte paper."));

  // start building top level widget
  self->gui->widget = gtk_box_new(GTK_ORIENTATION_VERTICAL, DT_GUI_BOX_SPACING);

  // Film emulsion
  g->film_stock = dt_bauhaus_combobox_from_params(self, "film_stock");
  gtk_widget_set_tooltip_text(g->film_stock, _("The film scanned: a negative, inverted and printed,\n"
                                               "or a color slide, shown as the light through it, without inversion."));

  g->film = dt_bauhaus_combobox_from_params(self, "film");
  gtk_widget_set_tooltip_text(g->film, _("The film of a slide scanned under narrow RGB LEDs.\n"
                                         "Each LED reads the film in a narrow band only, and misses\n"
                                         "the part of each dye the eye sees outside it, the magenta\n"
                                         "in the red above all: the film's dyes add it back.\n"
                                         "Printed, they take the scan to the layers of the paper instead.\n"
                                         "Computed for LEDs at 665, 525 and 455 nm, from the film's\n"
                                         "published dyes: set the white balance with the neutral pickers.\n"
                                         "None for a scan under white light, which the camera's\n"
                                         "input profile already sees as colors."));

  g->version = dt_bauhaus_combobox_from_params(self, "version");
  gtk_widget_set_tooltip_text(g->version, _("v1: the shadows color cast scales the film exposure bias,\n"
                                            "so it does nothing at zero bias and reverses with a negative one.\n"
                                            "v2: one black point per channel holds both the bias and the color cast.\n"
                                            "Switching keeps the image as it is, except where v1 cannot hold it."));

  gtk_box_pack_start(GTK_BOX(self->gui->widget), GTK_WIDGET(g->notebook), FALSE, FALSE, 0);
  const int active_page = dt_conf_get_int("plugins/darkroom/negadoctor/gui_page");
  gtk_widget_show(gtk_notebook_get_nth_page(g->notebook, active_page));
  gtk_notebook_set_current_page(g->notebook, active_page);

}

void gui_cleanup(struct dt_iop_module_t *self)
{
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  if(!IS_NULL_PTR(g) && GTK_IS_NOTEBOOK(g->notebook))
    dt_conf_set_int("plugins/darkroom/negadoctor/gui_page", gtk_notebook_get_current_page(g->notebook));
  IOP_GUI_FREE;
}

// The wand's tooltip, which tells about the paper saturation only while its slider shows
static void _auto_print_tooltip_update(dt_iop_negadoctor_gui_data_t *const g, const gboolean saturation_shown)
{
  const char *const tones = _("Set the paper black, then the grade and print exposure from the film settings:\n"
                              "the paper black as its own picker sets it, in that picker's area,\n"
                              "the whole image if it was never used;\n"
                              "then pick a white that should keep its detail, as for the print exposure:\n"
                              "the brightest point of the area prints as a white at 90 %\n"
                              "and a density 0.43 D clearer than it as a mid grey at 18 %, as in the Cineon aims.\n"
                              "Not a light source, a specular reflection or dust.");
  gchar *text = saturation_shown
                    ? g_strconcat(tones, "\n",
                                  _("It also sets the paper saturation to 0 %, where the colors follow\n"
                                    "the grade or the paper's curve, and with the paper's primaries only,\n"
                                    "to what makes up for its dyes' desaturation."),
                                  NULL)
                    : g_strdup(tones);
  gtk_widget_set_tooltip_text(g->auto_print, text);
  gtk_widget_set_tooltip_text(g->auto_print_label, text);
  dt_free(text);
}

void gui_changed(dt_iop_module_t *self, GtkWidget *w, void *previous)
{
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  if(IS_NULL_PTR(w) || w == g->film_stock)
  {
    toggle_stock_controls(self);
    Dmin_picker_update(self);
  }
  else if(w == g->Dmin_R && p->film_stock == DT_FILMSTOCK_NB)
  {
    dt_bauhaus_slider_set(g->Dmin_G, p->Dmin[0]);
    dt_bauhaus_slider_set(g->Dmin_B, p->Dmin[0]);
  }
  else if(w == g->Dmin_R || w == g->Dmin_G || w == g->Dmin_B)
  {
    Dmin_picker_update(self);
  }
  else if(w == g->exposure)
  {
    p->exposure = powf(2.0f, p->exposure);
  }

  if(IS_NULL_PTR(w) || w == g->wb_high_R || w == g->wb_high_G || w == g->wb_high_B)
  {
    WB_high_picker_update(self);
  }

  // switching versions moves the black points to the other version's sliders, so the image stays the same
  if(w == g->version)
  {
    if(p->version == DT_NEGADOCTOR_V2)
    {
      for(int c = 0; c < 3; c++) p->black_point[c] = p->offset * p->wb_low[c];
      // in v2 the bias field holds the saturation, which starts as v1 renders
      p->offset = 0.0f;
    }
    else
    {
      // the bias is the black point farthest from the film base, which the others scale down from
      const dt_aligned_pixel_t distance
          = { fabsf(p->black_point[0]), fabsf(p->black_point[1]), fabsf(p->black_point[2]), 0.0f };
      p->offset = p->black_point[_channel_of_max(distance)];
      for(int c = 0; c < 3; c++)
        p->wb_low[c] = isnormal(p->offset) ? CLAMP(p->black_point[c] / p->offset,
                                                   dt_bauhaus_slider_get_hard_min(g->wb_low_R),
                                                   dt_bauhaus_slider_get_hard_max(g->wb_low_R))
                                           : 1.0f;
    }
    _black_point_sliders_set(g, p);
  }

  if(IS_NULL_PTR(w) || w == g->version)
  {
    const gboolean v1 = (p->version == DT_NEGADOCTOR_V1);
    GtkWidget *const v1_widgets[7] = { g->offset, g->WB_low_section, g->WB_low_row,
                                       g->wb_low_R, g->wb_low_G, g->wb_low_B, g->WB_high_row };
    GtkWidget *const v2_widgets[8] = { g->black_point_row, g->black_point_R, g->black_point_G, g->black_point_B,
                                       g->saturation, g->neutral_row[0], g->neutral_row[1], g->neutral_row[2] };
    for(int k = 0; k < 7; k++) gtk_widget_set_visible(v1_widgets[k], v1);
    for(int k = 0; k < 8; k++) gtk_widget_set_visible(v2_widgets[k], !v1);
    _neutrals_status_show(g);
    _auto_print_tooltip_update(g, !v1);
  }

  // a paper prints only v2's color negative, and only when the print goes through it
  if(IS_NULL_PTR(w) || w == g->version || w == g->film_stock || w == g->print)
  {
    const gboolean color_v2 = p->version == DT_NEGADOCTOR_V2 && p->film_stock == DT_FILMSTOCK_COLOR;
    gtk_widget_set_visible(g->paper_section, color_v2);
    gtk_widget_set_visible(g->print, color_v2);
    gtk_widget_set_visible(g->paper, color_v2 && p->print != DT_NEGADOCTOR_PRINT_NONE);
  }

  // A slide is not printed: no D max or wand for them, its black points are the densities shown at white, its
  // grade a contrast, and it has a film and a paper to print on of its own
  if(IS_NULL_PTR(w) || w == g->film_stock)
  {
    const gboolean slide = (p->film_stock == DT_FILMSTOCK_SLIDE);
    GtkWidget *const print_widgets[4] = { g->D_max_section, g->D_max, g->auto_print, g->auto_print_label };
    for(int k = 0; k < 4; k++) gtk_widget_set_visible(print_widgets[k], !slide);
    gtk_widget_set_visible(g->film, slide);
    gtk_widget_set_visible(g->slide_paper, slide);
    // a print leaves the paper field to the paper list's default when the film stock leaves the slide
    if(w == g->film_stock && !slide && !_is_paper(p->paper))
      p->paper = ((const dt_iop_negadoctor_params_t *)self->default_params)->paper;
    dt_gui_freeze_begin();
    if(!dt_bauhaus_combobox_set_from_value(g->slide_paper, p->paper)) dt_bauhaus_combobox_set(g->slide_paper, 0);
    dt_bauhaus_combobox_set_from_value(g->paper, p->paper);
    dt_gui_freeze_end();
    dt_bauhaus_widget_set_label(g->gamma, slide ? N_("contrast") : N_("paper grade (gamma)"));
    dt_bauhaus_slider_set_factor(g->gamma, slide ? 1.0f / NEGADOCTOR_SLIDE_GRADE : 1.0f);
    gtk_widget_set_tooltip_text(g->gamma,
                                slide ? _("Scale the slide's densities about its white:\n"
                                          "1 shows them as they are, more darkens and saturates\n"
                                          "the shadows and midtones, less flattens them.\n"
                                          "Set the exposure again after changing it.")
                                      : _("Select the grade of the virtual paper, which is actually\n"
                                          "equivalent to applying a gamma. It compensates the film D max\n"
                                          "and recovers the contrast. Use a high grade for high D max.\n"
                                          "\n"
                                          "On a paper, it scales the light the film lets through about\n"
                                          "the white, as without a paper: at 4 with the default D max,\n"
                                          "the paper prints the film as an enlarger does, with its own contrast."));
    gtk_widget_queue_draw(g->gamma);
    gtk_label_set_text(GTK_LABEL(g->black_point_label), slide ? _("white point") : _("black point"));
    dt_bauhaus_widget_set_label(g->black_point_R, slide ? N_("white point red") : N_("black point red"));
    dt_bauhaus_widget_set_label(g->black_point_G, slide ? N_("white point green") : N_("black point green"));
    dt_bauhaus_widget_set_label(g->black_point_B, slide ? N_("white point blue") : N_("black point blue"));
    dt_bauhaus_widget_set_label(g->black, slide ? N_("veil") : N_("paper black (density correction)"));
    dt_bauhaus_widget_set_label(g->exposure, slide ? N_("exposure") : N_("print exposure adjustment"));
    dt_bauhaus_widget_set_label(g->saturation, slide ? N_("saturation") : N_("paper saturation"));
    dt_bauhaus_widget_set_label(g->soft_clip, slide ? N_("highlights roll-off") : N_("paper gloss (specular highlights)"));
    // a slide's brightest point is its clearest
    dt_color_picker_set_extremes(g->exposure, slide ? DT_COLOR_PICKER_EXTREMES_MAX : DT_COLOR_PICKER_EXTREMES_MIN);
    gtk_widget_set_tooltip_text(g->black_point_sampler,
                                slide ? _("Pick the whites from the image to set their level alone:\n"
                                          "the three white points move together, so that the pixel the slide\n"
                                          "shows light in all three channels is shown at the exposure.\n"
                                          "The contrast of the layers and the white balance stay.")
                                      : _("Pick the blacks from the image to set their level alone:\n"
                                          "the three black points move together, so that the pixel the print\n"
                                          "makes dark in all three channels prints at the paper black.\n"
                                          "The contrast of the layers and the white balance stay."));
  }

  // a film base picked or typed since moves the densities of the pixel the black point picker took
  if(IS_NULL_PTR(w) || w == g->Dmin_R || w == g->Dmin_G || w == g->Dmin_B) _black_point_density_update(g, p);

  if(IS_NULL_PTR(w) || w == g->D_max) _density_sliders_update(g, p);

  if(IS_NULL_PTR(w) || w == g->wb_low_R || w == g->wb_low_G || w == g->wb_low_B || w == g->version)
  {
    WB_low_picker_update(self);
  }

  // A full paper profile prints through the paper's curve, where the paper black's default, the paper's own D max,
  // is not the one without a paper or with its primaries alone. Crossing from one to the other keeps the sliders:
  // the wand sets them again for that side.
  const gboolean paper_mode = _paper_mode(p);
  const gboolean veil = paper_mode || p->film_stock == DT_FILMSTOCK_SLIDE;
  if(IS_NULL_PTR(w) || w == g->film_stock || paper_mode != g->paper_mode)
    dt_bauhaus_slider_set_default(g->black, veil ? 0.0f : NEGADOCTOR_BLACK_WITHOUT_PAPER);
  // a paper's curve has its own toe in the highlights, in place of the gloss
  gtk_widget_set_visible(g->soft_clip, !paper_mode);
  g->paper_mode = paper_mode;
}


void gui_update(dt_iop_module_t *const self)
{
  // let gui slider match current parameters:
  dt_iop_negadoctor_gui_data_t *const g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  const dt_iop_negadoctor_params_t *const p = (dt_iop_negadoctor_params_t *)self->params;

  dt_iop_color_picker_reset(self, TRUE);

  // a neutral picked on another image, or before an undo, is not one of this image's
  for(int k = 0; k < 2; k++) g->neutral_picked[k] = FALSE;
  _neutrals_status_set(g, "");
  g->black_point_picked = FALSE;

  dt_bauhaus_slider_set(g->exposure, log2f(p->exposure));     // warning: GUI is in EV

  dt_gui_update_collapsible_section(&g->layers);

  // Update custom stuff
  gui_changed(self, NULL, NULL);
}

void gui_reset(dt_iop_module_t *self)
{
  dt_iop_color_picker_reset(self, TRUE);
}
// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

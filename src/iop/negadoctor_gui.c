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

/** @file iop/negadoctor_gui.c
 *
 * @brief The panel of the negadoctor module: its widgets, their callbacks and what it draws. The operator half, which
 * renders, is negadoctor.c.
 */
#ifdef HAVE_CONFIG_H
#include "config.h" // conditional-ok: generated only when the build system defines HAVE_CONFIG_H
#endif

#include "common/conf.h"
#include "control/control.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "gui/bauhaus_conf.h"
#include "gui/color_picker_proxy.h"
#include "gui/presets.h"
#include "iop/iop_api.h"
#include "iop/negadoctor/dodge.h"
#include "iop/negadoctor/film.h"
#include "iop/negadoctor/multigrade.h"
#include "math/openmp_maths.h"
#include "system/macros.h"
#include "system/mem_alloc.h"
#include "system/simd.h"
#include "widgets/bauhaus.h"
#include "widgets/collapsible_section.h"
#include "widgets/label.h"
#include "widgets/notebook.h"
#include "widgets/togglebutton.h"

#include <glib.h>
#include <math.h>
#include "iop/negadoctor.h"

typedef struct dt_iop_negadoctor_gui_data_t
{
  // above the notebook
  GtkWidget *film_stock;
  GtkWidget *version;
  GtkNotebook *notebook;

  // page film properties
  GtkWidget *lightsource; // the light a slide is scanned under
  GtkWidget *film;        // the film of a slide scanned under RGB LEDs
  GtkWidget *Dmin_section; // a negative's film base, or the bare light a slide's densities are read from
  GtkWidget *Dmin_row;     // its swatch and picker
  GtkWidget *light_section;
  GtkWidget *Dmin_picker;
  GtkWidget *Dmin_sampler;
  GtkWidget *Dmin_R;
  GtkWidget *Dmin_G;
  GtkWidget *Dmin_B;
  GtkWidget *D_max_section;
  GtkWidget *D_max;
  // the layer calibration, which folds away: the two neutrals, the v1 picker and the contrast of the layers
  dt_gui_collapsible_section_t layers;
  // v2: the two neutrals the contrast of the layers is measured between, then, on the corrections page, the one
  // that sets the color alone
  GtkWidget *neutral_sampler[3];
  GtkWidget *neutral_row[3];
  // under the two neutrals: which one is still to pick, how far apart they are, or why they cannot be used
  GtkWidget *neutrals_status;
  GtkWidget *WB_high_row;
  GtkWidget *WB_high_picker;
  GtkWidget *WB_high_norm;
  GtkWidget *WB_high_sampler;
  GtkWidget *wb_high_R;
  GtkWidget *wb_high_G;
  GtkWidget *wb_high_B;

  // page corrections
  GtkWidget *density_unit;
  GtkWidget *offset;
  // v2: the density the three black points share, which its picker measures, and which is no parameter of its own
  GtkWidget *black_point;
  // under it: the densities above the film base, channel by channel, of the pixel the picker took
  GtkWidget *black_point_density;
  GtkWidget *black_point_R;
  GtkWidget *black_point_G;
  GtkWidget *black_point_B;
  GtkWidget *WB_low_section;
  GtkWidget *WB_low_row;
  GtkWidget *WB_low_picker;
  GtkWidget *WB_low_norm;
  GtkWidget *WB_low_sampler;
  GtkWidget *wb_low_R;
  GtkWidget *wb_low_G;
  GtkWidget *wb_low_B;

  // page print properties
  GtkWidget *paper_section;
  GtkWidget *print;
  GtkWidget *paper;
  GtkWidget *slide_paper; // the paper field on a slide, which the paper list does not show: the paper it prints on
  GtkWidget *bw_paper;    // the same on a black and white negative
  GtkWidget *auto_print_label;
  GtkWidget *auto_print;
  GtkWidget *exposure;
  GtkWidget *black;
  GtkWidget *gamma;
  GtkWidget *saturation;
  GtkWidget *soft_clip;

  // the dodge and burn, a section of the corrections page
  dt_negadoctor_dodge_gui_t *dodge;

  // what each of the two neutrals picked last, until the other is picked too
  dt_aligned_pixel_t neutral[2];
  gboolean neutral_picked[2];
  // the pixel the black point picker took
  dt_aligned_pixel_t black_point_pixel;
  gboolean black_point_picked;
  // whether the parameters last shown print on a paper, whose black, grade and exposure mean otherwise
  gboolean paper_mode;
} dt_iop_negadoctor_gui_data_t;

// The dodge and burn section's access to the module's GUI and params (iop/negadoctor/dodge.h)
dt_negadoctor_dodge_gui_t *dt_negadoctor_dodge_gui(const dt_iop_module_t *self)
{
  const dt_iop_negadoctor_gui_data_t *const g = (const dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  return IS_NULL_PTR(g) ? NULL : g->dodge;
}

// The picked values of the scan's clearest and densest points in each channel: a digital image's virtual negative
// is densest where the image is lightest
static inline const float *_picked_clearest(const dt_iop_module_t *const self, const dt_iop_negadoctor_params_t *const p)
{
  return dt_iop_negadoctor_digital(p) ? self->picked_color_min : self->picked_color_max;
}

static inline const float *_picked_densest(const dt_iop_module_t *const self, const dt_iop_negadoctor_params_t *const p)
{
  return dt_iop_negadoctor_digital(p) ? self->picked_color_max : self->picked_color_min;
}

/* ------------------------------------------------------------------------------------------------------------
 * The coefficients
 * ------------------------------------------------------------------------------------------------------------ */

// Kodak's Cineon aims: mid grey at code 470 prints at 18 % reflectance, diffuse white at code 685 at 90 %,
// 215 codes of 0.002 D above it.
#define NEGADOCTOR_GREY_PRINT 0.18f
#define NEGADOCTOR_WHITE_ABOVE_GREY 0.43f

// The corrected density process() gives value v in channel c
static inline float _corrected_density(const dt_iop_negadoctor_data_t *const d, const int c, const float v)
{
  return d->wb_high[c] * -log10f(d->Dmin[c] / dt_iop_negadoctor_scan_value(d, v)) + d->offset[c];
}

void init_presets(dt_iop_module_so_t *self)
{
  // what dodge and burn's tool starts from, as the params' defaults
  const dt_iop_negadoctor_dodge_params_t dodge = { .ev = 0.5f, .grade = 4.0f };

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
                                                                 .paper = DT_PRINT_PAPER_KODAK_ENDURA_PREMIER,
                                                                 .print = DT_NEGADOCTOR_PRINT_PAPER,
                                                                 .dodge = dodge };

  dt_gui_presets_add_generic(_("color negative"), self->op,
                             self->version(), &tmp, sizeof(tmp), 1);

  // a digital image, printed as the color negative it would have made: it has no film base to pick. On Kodak
  // Endura Premier, this grade and exposure print a linear 0.18 at 18 % and 0.9 at 90 %, the Cineon aims, as
  // the print wand does from that white.
  dt_iop_negadoctor_params_t tmd = tmp;
  tmd.film_stock = DT_FILMSTOCK_DIGITAL;
  for(int c = 0; c < 3; c++) tmd.Dmin[c] = 1.0f;
  tmd.gamma = 3.54f;
  tmd.exposure = 1.119f;
  dt_gui_presets_add_generic(_("digital image on a color paper"), self->op, self->version(), &tmd, sizeof(tmd), 1);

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
                                                                 .version = DT_NEGADOCTOR_V2,
                                                                 .dodge = dodge };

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
                                                                 .gamma = DT_SLIDE_GRADE,
                                                                 .soft_clip = 1.0f,
                                                                 .exposure = 1.0f,
                                                                 .black = 0.0f,
                                                                 .version = DT_NEGADOCTOR_V2,
                                                                 .paper = DT_PRINT_PAPER_NONE,
                                                                 .print = DT_NEGADOCTOR_PRINT_NONE,
                                                                 .dodge = dodge };

  dt_gui_presets_add_generic(_("color slide"), self->op, self->version(), &tms, sizeof(tms), 1);
}

/* ------------------------------------------------------------------------------------------------------------
 * The GUI: what the widgets show
 * ------------------------------------------------------------------------------------------------------------ */

static void setup_color_variables(dt_iop_negadoctor_gui_data_t *const g, const gint state)
{
  gtk_widget_set_visible(g->Dmin_G, state);
  gtk_widget_set_visible(g->Dmin_B, state);
}

// The controls that depend on the film stock alone: which show, their names and tooltips, and the print lists
static void toggle_stock_controls(dt_iop_module_t *const self)
{
  dt_iop_negadoctor_gui_data_t *const g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  const dt_iop_negadoctor_params_t *const p = (dt_iop_negadoctor_params_t *)self->params;

  // A slide's densities are read from the bare light, through no film, and a negative's from its film base. A
  // digital image's virtual negative has its own base.
  const gboolean slide = (p->film_stock == DT_FILMSTOCK_SLIDE);
  gtk_widget_set_visible(g->Dmin_section, !slide && !dt_iop_negadoctor_digital(p));
  gtk_widget_set_visible(g->Dmin_row, !dt_iop_negadoctor_digital(p));
  gtk_widget_set_visible(g->Dmin_R, !dt_iop_negadoctor_digital(p));
  // its layers have the same contrast, and it is printed by v2 alone
  gtk_widget_set_visible(g->layers.expander, !dt_iop_negadoctor_digital(p));
  gtk_widget_set_visible(g->version, !dt_iop_negadoctor_digital(p));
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
  else
  {
    // Show color controls, but for a digital image, which has no film base
    setup_color_variables(g, !dt_iop_negadoctor_digital(p));
    dt_bauhaus_widget_set_label(g->Dmin_R, slide ? N_("bare light red") : N_("D min red component"));
  }

  // Only v1's print of a negative reads D max. A slide is not printed: its black points are the densities shown at
  // white, its grade a contrast, and it has a light source and a paper to print on of its own
  const gboolean D_max = !slide && p->version == DT_NEGADOCTOR_V1;
  gtk_widget_set_visible(g->D_max_section, D_max);
  gtk_widget_set_visible(g->D_max, D_max);
  gtk_widget_set_visible(g->lightsource, slide);
  gtk_widget_set_visible(g->slide_paper, slide);
  // the print lists of the slide and of the black and white negative show the paper field as they read it
  dt_gui_freeze_begin();
  if(!dt_bauhaus_combobox_set_from_value(g->slide_paper, p->paper))
    dt_bauhaus_combobox_set_from_value(g->slide_paper, DT_PRINT_PAPER_NONE);
  if(!dt_bauhaus_combobox_set_from_value(g->bw_paper, p->paper))
    dt_bauhaus_combobox_set_from_value(g->bw_paper, DT_PRINT_PAPER_NONE);
  dt_bauhaus_combobox_set_from_value(g->paper, p->paper);
  dt_gui_freeze_end();
  // the controls a slide names otherwise than a negative
  const struct
  {
    GtkWidget *control;
    const char *negative;
    const char *slide;
  } names[] = {
    { g->Dmin_G, N_("D min green component"), N_("bare light green") },
    { g->Dmin_B, N_("D min blue component"), N_("bare light blue") },
    { g->black_point, N_("black point"), N_("white point") },
    { g->black_point_R, N_("black point red"), N_("white point red") },
    { g->black_point_G, N_("black point green"), N_("white point green") },
    { g->black_point_B, N_("black point blue"), N_("white point blue") },
    { g->black, N_("paper black (density correction)"), N_("veil") },
    { g->exposure, N_("print exposure adjustment"), N_("exposure") },
    { g->gamma, N_("paper grade (gamma)"), N_("contrast") },
    { g->saturation, N_("paper saturation"), N_("saturation") },
    { g->soft_clip, N_("paper gloss (specular highlights)"), N_("highlights roll-off") },
  };
  for(size_t k = 0; k < G_N_ELEMENTS(names); k++)
    dt_bauhaus_widget_set_label(names[k].control, slide ? names[k].slide : names[k].negative);
  dt_bauhaus_slider_set_factor(g->gamma, slide ? 1.0f / DT_SLIDE_GRADE : 1.0f);
  gtk_widget_set_tooltip_text(g->gamma,
                              slide ? _("Scale the slide's densities about its white:\n"
                                        "1 shows them as they are, more darkens and saturates\n"
                                        "the shadows and midtones, less flattens them.")
                                    : _("Select the grade of the virtual paper, which is actually\n"
                                        "equivalent to applying a gamma. It recovers the contrast of\n"
                                        "the print.\n"
                                        "\n"
                                        "On a paper, it scales the light the film lets through about\n"
                                        "the white, as without a paper: at 4,\n"
                                        "the paper prints the film as an enlarger does, with its own contrast.\n"
                                        "\n"
                                        "On an Ilford Multigrade paper, it is the filter, 000 to 5."));
  gtk_widget_queue_draw(g->gamma);
  dt_negadoctor_dodge_gui_set_slide(self, slide, slide ? 1.0f / DT_SLIDE_GRADE : 1.0f);
  // a slide's brightest point is its clearest, and a digital image's its virtual negative's densest
  const dt_iop_color_picker_extremes_t white = (slide || dt_iop_negadoctor_digital(p)) ? DT_COLOR_PICKER_EXTREMES_MAX
                                                                      : DT_COLOR_PICKER_EXTREMES_MIN;
  dt_color_picker_set_extremes(g->exposure, white);
  dt_color_picker_set_extremes(g->D_max, dt_iop_negadoctor_digital(p) ? DT_COLOR_PICKER_EXTREMES_MAX
                                                                      : DT_COLOR_PICKER_EXTREMES_MIN);
  dt_color_picker_set_extremes(g->offset, dt_iop_negadoctor_digital(p) ? DT_COLOR_PICKER_EXTREMES_MIN
                                                                       : DT_COLOR_PICKER_EXTREMES_MAX);
  gtk_widget_set_tooltip_text(g->black_point,
                              slide ? _("Density of the whites above the bare light,\n"
                                        "which is shown at the exposure.\n"
                                        "It moves the three white points together:\n"
                                        "the contrast of the layers and the white balance stay.\n"
                                        "The picker measures it on the pixel of the area\n"
                                        "the slide shows light in all three channels.")
                                    : _("Density of the blacks above the film base,\n"
                                        "which is printed at the paper black.\n"
                                        "It moves the three black points together:\n"
                                        "the contrast of the layers and the white balance stay.\n"
                                        "The picker measures it on the pixel of the area\n"
                                        "the print makes dark in all three channels."));
}

// The wand's tooltip, which tells about the paper saturation only while its slider shows
static void _auto_print_tooltip_update(dt_iop_negadoctor_gui_data_t *const g,
                                       const dt_iop_negadoctor_params_t *const p)
{
  if(dt_iop_negadoctor_slide_print(p))
  {
    const char *const slide = _("Set the veil, then the exposure and the contrast from the slide settings:\n"
                                "the veil as its own picker sets it, which takes the paper's D max\n"
                                "to the screen's black, whatever the image;\n"
                                "then pick a highlight with detail, as for the exposure:\n"
                                "the brightest point of the area prints at 90 %\n"
                                "and the mid tones, 0.75 D above it, where a normally exposed slide\n"
                                "shows them, at 18 %.\n"
                                "Not a light source, a specular reflection, dust\n"
                                "or clear film, which a burnt sky shows: they are lighter than any detail.\n"
                                "It also sets the saturation to its default on Cibachrome, 15 %.");
    gtk_widget_set_tooltip_text(g->auto_print, slide);
    gtk_widget_set_tooltip_text(g->auto_print_label, slide);
    return;
  }

  if(p->film_stock == DT_FILMSTOCK_SLIDE)
  {
    const char *const shown = _("Set the veil, then the exposure and the contrast from the slide settings:\n"
                                "the veil as its own picker sets it, in that picker's area,\n"
                                "the whole image if it was never used;\n"
                                "then pick a highlight with detail, as for the exposure:\n"
                                "the brightest point of the area shows at 90 %\n"
                                "and the mid tones, 0.75 D above it, where a normally exposed slide\n"
                                "shows them, at 18 %.\n"
                                "Not a light source, a specular reflection, dust\n"
                                "or clear film, which a burnt sky shows: they are lighter than any detail.\n"
                                "It also sets the saturation to 0 %, where the colors follow the contrast.");
    gtk_widget_set_tooltip_text(g->auto_print, shown);
    gtk_widget_set_tooltip_text(g->auto_print_label, shown);
    return;
  }

  const gboolean saturation_shown = (p->version != DT_NEGADOCTOR_V1);
  const char *const tones = _("Set the paper black, then the print exposure and the grade from the film settings:\n"
                              "the paper black as its own picker sets it, in that picker's area,\n"
                              "the whole image if it was never used, and on a full paper profile\n"
                              "from the paper's D max, whatever the image;\n"
                              "then pick a highlight with detail, as for the print exposure:\n"
                              "the brightest point of the area prints at 90 %\n"
                              "and the mid tones, 0.43 D clearer than it, at 18 %, as in the Cineon aims.\n"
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

static void Dmin_picker_update(dt_iop_module_t *self)
{
  dt_iop_negadoctor_gui_data_t *const g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  const dt_iop_negadoctor_params_t *const p = (dt_iop_negadoctor_params_t *)self->params;

  GdkRGBA color;
  color.alpha = 1.0f;

  if(p->film_stock == DT_FILMSTOCK_NB)
  {
    color.red = p->Dmin[0];
    color.green = p->Dmin[0];
    color.blue = p->Dmin[0];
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

// The range of the black point slider, in D: it drags from the film base to 5 D, and still shows and takes the
// densities below the base that older edits and the deep shadows of a digital image have
#define NEGADOCTOR_BLACK_POINT_MIN (-DT_PRINT_REFERENCE_D_MAX)
#define NEGADOCTOR_BLACK_POINT_MAX 5.0f

// v2: one density for the three channels, in D: their mean, weighted by the contrasts of the layers. The print sees
// wb_high[c] times each density, so of the black points this mean is their level: the white balance, which keeps the
// mean corrected density of every pixel, keeps it, and a pixel that prints at the paper black in the mean of its
// channels has the same.
static float _level_density(const dt_iop_negadoctor_params_t *const p, const dt_aligned_pixel_t D)
{
  float sum = 0.0f;
  float weights = 0.0f;
  for(int c = 0; c < 3; c++)
  {
    sum += dt_iop_negadoctor_layer_contrast(p, c) * D[c];
    weights += dt_iop_negadoctor_layer_contrast(p, c);
  }
  return sum / weights;
}

static float _black_point_level(const dt_iop_negadoctor_params_t *const p)
{
  dt_aligned_pixel_t D = { 0.0f };
  for(int c = 0; c < 3; c++) D[c] = p->black_point[c] * DT_PRINT_REFERENCE_D_MAX;
  return _level_density(p, D);
}

// Bring the three black points to a level, all by the same corrected density, so a neutral stays neutral
static void _black_point_level_set(const dt_iop_negadoctor_gui_data_t *const g, dt_iop_negadoctor_params_t *const p,
                                   const float level)
{
  const dt_aligned_pixel_t ones = { 1.0f / dt_iop_negadoctor_layer_contrast(p, 0),
                                    1.0f / dt_iop_negadoctor_layer_contrast(p, 1),
                                    1.0f / dt_iop_negadoctor_layer_contrast(p, 2), 0.0f };
  // the level that the same corrected density of 1 in every channel adds
  const float unit_level = _level_density(p, ones);
  const float corrected = (CLAMPF(level, NEGADOCTOR_BLACK_POINT_MIN, NEGADOCTOR_BLACK_POINT_MAX)
                           - _black_point_level(p)) / unit_level;
  for(int c = 0; c < 3; c++)
    p->black_point[c] = CLAMPF(p->black_point[c] + corrected * ones[c] / DT_PRINT_REFERENCE_D_MAX,
                               dt_bauhaus_slider_get_hard_min(g->black_point_R),
                               dt_bauhaus_slider_get_hard_max(g->black_point_R));
}

// Show the level of the black points, which a layer contrast moves too, since it weighs them
static void _black_point_level_show(dt_iop_negadoctor_gui_data_t *const g, const dt_iop_negadoctor_params_t *const p)
{
  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->black_point, _black_point_level(p));
  dt_gui_freeze_end();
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
  _black_point_level_show(g, p);
}

static void _black_point_callback(GtkWidget *slider, dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *const g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *const p = (dt_iop_negadoctor_params_t *)self->params;

  _black_point_level_set(g, p, dt_bauhaus_slider_get(slider));
  _black_point_sliders_set(g, p);
  dt_iop_gui_changed(self, slider, NULL);
}

// Show the layer contrasts in their sliders, without going through their callbacks
static void _wb_high_sliders_set(dt_iop_negadoctor_gui_data_t *const g, const dt_iop_negadoctor_params_t *const p)
{
  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->wb_high_R, p->wb_high[0]);
  dt_bauhaus_slider_set(g->wb_high_G, p->wb_high[1]);
  dt_bauhaus_slider_set(g->wb_high_B, p->wb_high[2]);
  dt_gui_freeze_end();
  _black_point_level_show(g, p);
}

// The bias and the v2 black points are stored as fractions of their unit, and their sliders show densities in the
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
    dt_bauhaus_slider_set_factor(sliders[k], dt_iop_negadoctor_black_point_unit(p) * factors[u]);
    dt_bauhaus_slider_set_digits(sliders[k], digits[u]);
    dt_bauhaus_slider_set_format(sliders[k], _(formats[u]));
    gtk_widget_queue_draw(sliders[k]);
  }
  // the level is in D already
  dt_bauhaus_slider_set_factor(g->black_point, factors[u]);
  dt_bauhaus_slider_set_digits(g->black_point, digits[u]);
  dt_bauhaus_slider_set_format(g->black_point, _(formats[u]));
  gtk_widget_queue_draw(g->black_point);
}

// The densities above the film base, in D, of the pixel the black point picker took
static void _black_point_pixel_densities(const dt_iop_negadoctor_gui_data_t *const g,
                                         const dt_iop_negadoctor_params_t *const p, dt_aligned_pixel_t D)
{
  dt_iop_negadoctor_data_t d;
  dt_iop_negadoctor_data_from_params(p, &d);
  for(int c = 0; c < 3; c++)
    D[c] = log10f(d.Dmin[c] / dt_iop_negadoctor_scan_value(&d, g->black_point_pixel[c]));
}

// Tell those densities under the black point, in its unit, once a pixel is picked. The pixel is kept rather than
// its densities, so a film base picked afterwards changes them.
static void _black_point_density_update(dt_iop_negadoctor_gui_data_t *const g,
                                        const dt_iop_negadoctor_params_t *const p)
{
  const gboolean shown = g->black_point_picked && p->version == DT_NEGADOCTOR_V2;
  gtk_widget_set_visible(g->black_point_density, shown);
  if(!shown) return;

  const gboolean points
      = !g_strcmp0(dt_conf_get_string_const("plugins/darkroom/negadoctor/density_unit"), "printer points");
  dt_aligned_pixel_t D = { 0.0f };
  _black_point_pixel_densities(g, p, D);

  gchar *text = points ? g_strdup_printf(_("measured: %.1f / %.1f / %.1f pt"), D[0] * 40.0f, D[1] * 40.0f, D[2] * 40.0f)
                       : g_strdup_printf(_("measured: %.3f / %.3f / %.3f D"), D[0], D[1], D[2]);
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

  _wb_high_sliders_set(g, p);

  WB_high_picker_update(self);
  dt_iop_color_picker_reset(self, TRUE);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

static void Wb_low_norm_callback(GtkColorButton *widget __attribute__((unused)), dt_iop_module_t *self)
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

static void Wb_high_norm_callback(GtkColorButton *widget __attribute__((unused)), dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;

  dt_iop_negadoctor_gui_data_t *const g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  const float WB_high_min = v_minf(p->wb_high);
  for(size_t c = 0; c < 3; ++c)
    p->wb_high[c] /= WB_high_min;

  _wb_high_sliders_set(g, p);

  WB_low_picker_update(self);
  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

/* ------------------------------------------------------------------------------------------------------------
 * The pickers and the wand
 * ------------------------------------------------------------------------------------------------------------ */

// The light, as a share of its white, that the veil leaves a slide's darkest channel, before the contrast:
// 10 EV, 3 D
#define NEGADOCTOR_SLIDE_FLOOR 0.001f

// The light of the layers where no shape dodges or burns
static const dt_aligned_pixel_t _no_shift = { 0.0f, 0.0f, 0.0f, 0.0f };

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
  dt_iop_negadoctor_data_from_params(p, &d);
  const float sign = (p->film_stock == DT_FILMSTOCK_SLIDE && picker == g->black) ? -1.0f : 1.0f;

  for(int c = 0; c < 3; c++)
  {
    // the density above the film base, power · log10(pixel) + log10(gain) - log10(Dmin), corrected as
    // _corrected_density() does: power and gain are 1 but on a digital image's virtual negative
    gain[c] = sign * d.wb_high[c] * d.input_power;
    bias[c] = sign * (d.offset[c] + d.wb_high[c] * (log10f(d.input_gain) - log10f(d.Dmin[c])));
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
  dt_iop_negadoctor_data_from_params(p, &d);

  dt_aligned_pixel_t RGB;
  for(int c = 0; c < 3; c++)
  {
    RGB[c] = log10f(d.Dmin[c] / dt_iop_negadoctor_scan_value(&d, _picked_densest(self, p)[c]));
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
  dt_iop_negadoctor_data_from_params(p, &d);

  dt_aligned_pixel_t RGB;
  for(int c = 0; c < 3; c++)
    RGB[c] = log10f(d.Dmin[c] / dt_iop_negadoctor_scan_value(&d, _picked_clearest(self, p)[c]))
             / dt_iop_negadoctor_black_point_unit(p);

  // Take the min(RGB) for safety. Negative values unclip blacks
  p->offset = v_minf(RGB);
  dt_iop_color_picker_set_deciding_channel(self, _channel_of_min(RGB));

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->offset, p->offset);
  dt_gui_freeze_end();

  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// v2: the level of the black points, the density of the pixel picked above the film base, which the slider then
// shows. It keeps the layer contrasts and the color the neutrals set. The pixel is the one the print makes dark
// in all three channels: the darkest print of one channel can be a saturated color instead, a red object being
// clear in blue and green on the film but dense in red.
static void apply_auto_black_point(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  // The level of the blacks alone: the pixel the print makes dark in all channels prints at the paper black in
  // the mean of its channels. Without the pixel itself, each channel's darkest print stands in for it.
  dt_aligned_pixel_t pixel;
  const gboolean located
      = !dt_iop_color_picker_get_extreme_pixel(self, DT_COLOR_PICKER_EXTREMES_MAX_OF_MIN, 0, pixel);
  for(int c = 0; c < 3; c++) g->black_point_pixel[c] = located ? pixel[c] : _picked_clearest(self, p)[c];
  g->black_point_picked = TRUE;
  _black_point_density_update(g, p);

  dt_aligned_pixel_t D = { 0.0f };
  _black_point_pixel_densities(g, p, D);
  _black_point_level_set(g, p, _level_density(p, D));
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
  dt_iop_negadoctor_data_from_params(p, &d);

  dt_aligned_pixel_t RGB_min;
  for(int c = 0; c < 3; c++)
    RGB_min[c] = log10f(d.Dmin[c] / dt_iop_negadoctor_scan_value(&d, self->picked_color[c]))
                 / dt_iop_negadoctor_black_point_unit(p);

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
  dt_iop_negadoctor_data_from_params(p, &d);

  dt_aligned_pixel_t RGB_min;
  for(int c = 0; c < 3; c++)
    RGB_min[c] = fabsf(-1.0f
                       / (dt_iop_negadoctor_black_point(p, c)
                          - log10f(d.Dmin[c] / dt_iop_negadoctor_scan_value(&d, self->picked_color[c]))
                                / dt_iop_negadoctor_black_point_unit(p)));

  const float RGB_v_min = v_minf(RGB_min); // warning : must be positive
  for(int c = 0; c < 3; c++) p->wb_high[c] = RGB_min[c] / RGB_v_min;

  _wb_high_sliders_set(g, p);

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
// channel: wb_high[c] · (black_point[c] − D[c] / unit) · scale = corrected, with
// dt_iop_negadoctor_black_point_unit() and dt_iop_negadoctor_print_density_scale().
static void apply_auto_neutral(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_data_t d;
  dt_iop_negadoctor_data_from_params(p, &d);

  float corrected = 0.0f;
  for(int c = 0; c < 3; c++) corrected += _corrected_density(&d, c, self->picked_color[c]) / 3.0f;
  for(int c = 0; c < 3; c++)
    p->black_point[c] = CLAMPF(
        log10f(d.Dmin[c] / dt_iop_negadoctor_scan_value(&d, self->picked_color[c]))
                / dt_iop_negadoctor_black_point_unit(p)
            + corrected / (dt_iop_negadoctor_layer_contrast(p, c) * dt_iop_negadoctor_print_density_scale(p)),
        dt_bauhaus_slider_get_hard_min(g->black_point_R), dt_bauhaus_slider_get_hard_max(g->black_point_R));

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
  dt_iop_negadoctor_data_from_params(p, &d);

  // densities above the film base, the clearer neutral first
  dt_aligned_pixel_t D[2];
  for(int k = 0; k < 2; k++)
    for(int c = 0; c < 3; c++) D[k][c] = log10f(d.Dmin[c] / dt_iop_negadoctor_scan_value(&d, g->neutral[k][c]));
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

  _wb_high_sliders_set(g, p);

  WB_high_picker_update(self);
  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// The print black adjustment, from Dmax, offset and both white balances, such that the printed values of
// `pixel` range from 0 to + infinity, before the exposure and the grade, which do not move it. On a paper, the veil
// that takes the paper's D max, the darkest it prints, down to the screen's black, whatever the image: it does not
// depend on the exposure and the grade either, which set how dark the print goes, as under an enlarger. The paper
// prints its D max in every layer, a neutral, which its dyes, whose rows sum to 1, keep at 10^-D max.
static inline float _paper_black(const dt_iop_negadoctor_data_t *const d, const dt_aligned_pixel_t pixel)
{
  if(d->paper)
  {
    const float D_max = fmaxf(dt_iop_negadoctor_paper_curve_density(d, -1000.0f),
                              dt_iop_negadoctor_paper_curve_density(d, 1000.0f));
    return -powf(10.0f, -D_max);
  }
  dt_aligned_pixel_t RGB;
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

// The veil of a slide shown without a print, which leaves the darkest channel of `pixel` NEGADOCTOR_SLIDE_FLOOR of the
// white, rather than 0, which would clip the noise of the scan. The veil clips, and comes before the exposure and
// the contrast, which multiply the light it leaves and raise it to a power, and take no light to 0: the floor is
// counted where the veil clips, and the veil depends on neither.
static inline float _slide_veil(const dt_iop_negadoctor_data_t *const d, const dt_aligned_pixel_t pixel)
{
  dt_aligned_pixel_t light = { 0.0f };
  for(int c = 0; c < 3; c++) light[c] = fast_exp10f(_corrected_density(d, c, pixel[c]));
  return (v_minf(light) - NEGADOCTOR_SLIDE_FLOOR) / (1.0f - NEGADOCTOR_SLIDE_FLOOR);
}

static void apply_auto_black(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_data_t d;
  dt_iop_negadoctor_data_from_params(p, &d);

  // The pixel the print makes dark in all three channels: the per-channel maxima can each sit on a
  // saturated color, clear on the film in one channel only, whose darkest channel would lift the blacks.
  // Without the pixel itself, fall back to those maxima.
  // On a slide, the pixel it shows dark in all three channels.
  const gboolean slide = (p->film_stock == DT_FILMSTOCK_SLIDE);
  dt_aligned_pixel_t pixel;
  if(dt_iop_color_picker_get_extreme_pixel(self, DT_COLOR_PICKER_EXTREMES_MAX_OF_MIN, 0, pixel))
    for(int c = 0; c < 4; c++) pixel[c] = slide ? self->picked_color_min[c] : _picked_clearest(self, p)[c];
  // A slide printed takes the veil of a paper, over the print, which does not read the pixel
  const float veil = (slide && !d.paper) ? _slide_veil(&d, pixel) : _paper_black(&d, pixel);
  p->black = CLAMPF(veil, dt_bauhaus_slider_get_hard_min(g->black), dt_bauhaus_slider_get_hard_max(g->black));

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->black, p->black);
  dt_gui_freeze_end();

  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// The densities a print without a paper shows the film values `value` at, their corrected densities moved by
// `shift`: -log10 of the light the black leaves, 1 + black - 10^corrected on a negative and
// (10^corrected - black) / (1 - black) on a slide, then through the film's or the paper's dyes, whose rows sum to 1,
// so that the exposure and the grade act on them as on the light. Infinite where the black takes off all the light.
// The saturation aside, the print shows each channel, before the gloss, at
// log10 = gamma · (log10(exposure) + dt_iop_negadoctor_log_pivot() - shown), gamma the grade as process()
// raises to it.
static void _shown_density(const dt_iop_negadoctor_params_t *const p, const dt_iop_negadoctor_data_t *const d,
                           const float *const value, const dt_aligned_pixel_t shift, dt_aligned_pixel_t shown)
{
  const gboolean slide = (p->film_stock == DT_FILMSTOCK_SLIDE);
  dt_aligned_pixel_t D = { 0.0f };
  for(int c = 0; c < 3; c++)
  {
    const float transmitted = fast_exp10f(_corrected_density(d, c, value[c]) + shift[c]);
    const float light = slide ? (transmitted - p->black) / (1.0f - p->black) : 1.0f + p->black - transmitted;
    D[c] = (light > 0.0f) ? -log10f(light) : INFINITY;
  }
  for(int c = 0; c < 3; c++) shown[c] = d->dyes ? dt_iop_negadoctor_dye_density(d, D, c) : D[c];
  shown[3] = 0.0f;
}

// The exposure at which a print without a paper shows the densities `shown` of a white at the white aim, before the
// gloss, in their lightest channel `lightest`, at the grade `gamma` as process() raises to it. In v2 the grade turns
// the print about that white (dt_iop_negadoctor_log_pivot()), and the exposure does not depend on it.
static inline float _shown_exposure(const dt_iop_negadoctor_params_t *const p, const dt_aligned_pixel_t shown,
                                    const int lightest, const float gamma)
{
  const float log_white = log10f(dt_iop_negadoctor_unglossed(NEGADOCTOR_WHITE_PRINT, p->soft_clip));
  return powf(10.0f, log_white / gamma - dt_iop_negadoctor_log_pivot(p, gamma) + shown[lightest]);
}

// The luminance of the print of the corrected densities on a paper, its dyes and veil included
static inline float _paper_luminance(const dt_iop_negadoctor_data_t *const d, const dt_aligned_pixel_t corrected)
{
  dt_aligned_pixel_t print;
  dt_iop_negadoctor_paper_print(d, corrected, _no_shift, NULL, print);
  return dt_iop_negadoctor_rec2020_to_xyz_d50[1][0] * print[0] + dt_iop_negadoctor_rec2020_to_xyz_d50[1][1] * print[1]
         + dt_iop_negadoctor_rec2020_to_xyz_d50[1][2] * print[2];
}

// The print exposure, in EV within [low, high], at which the paper prints `corrected` at the luminance `aim` with
// the grade, which a larger exposure prints lighter: by bisection. d is left at that grade and exposure.
static float _paper_ev_for_luminance(dt_iop_negadoctor_data_t *const d, const dt_aligned_pixel_t corrected,
                                     const float grade, const float aim, float low, float high)
{
  for(int k = 0; k < 40; k++)
  {
    const float mid = 0.5f * (low + high);
    dt_iop_negadoctor_paper_at_grade(d, grade, exp2f(mid));
    if(_paper_luminance(d, corrected) < aim)
      low = mid;
    else
      high = mid;
  }
  const float ev = 0.5f * (low + high);
  dt_iop_negadoctor_paper_at_grade(d, grade, exp2f(ev));
  return ev;
}

// The print exposure that prints the brightest point of the area as the wand prints its white, at 90 %, at the black,
// grade and saturation the print has: without a paper in the channel that shows it lightest, before the gloss that
// takes it to 90 %, the saturation aside; on a paper in luminance, through its curve, dyes and veil. The brightest
// point is each channel's densest value on a negative's film and its clearest on a slide. In v2 the grade turns the
// print about that white, without a paper (dt_iop_negadoctor_log_pivot()) as on a paper
// (dt_iop_negadoctor_paper_at_grade()), so that the exposure does not move with the grade, which comes after
// it.
static void apply_auto_exposure(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_data_t d;
  dt_iop_negadoctor_data_from_params(p, &d);

  const gboolean slide = (p->film_stock == DT_FILMSTOCK_SLIDE);
  const float *const white = slide ? self->picked_color_max : _picked_densest(self, p);
  const float ev_low = dt_bauhaus_slider_get_hard_min(g->exposure);
  const float ev_high = dt_bauhaus_slider_get_hard_max(g->exposure);
  float ev = 0.0f;
  if(d.paper)
  {
    // the channel that prints the white lightest: a negative's smallest corrected density, a slide's largest
    dt_aligned_pixel_t corrected = { 0.0f };
    for(int c = 0; c < 3; c++) corrected[c] = _corrected_density(&d, c, white[c]);
    dt_iop_color_picker_set_deciding_channel(self, slide ? _channel_of_max(corrected) : _channel_of_min(corrected));
    ev = _paper_ev_for_luminance(&d, corrected, d.grade, NEGADOCTOR_WHITE_PRINT, ev_low, ev_high);
  }
  else
  {
    dt_aligned_pixel_t shown = { 0.0f };
    _shown_density(p, &d, white, _no_shift, shown);
    const int lightest = _channel_of_min(shown);
    dt_iop_color_picker_set_deciding_channel(self, lightest);
    // A black that takes off all the light of the white has no solution: keep the exposure.
    if(!isfinite(shown[lightest])) return;
    ev = log2f(_shown_exposure(p, shown, lightest, d.gamma));
  }
  p->exposure = exp2f(CLAMPF(ev, ev_low, ev_high));

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->exposure, log2f(p->exposure));
  dt_gui_freeze_end();

  dt_control_queue_redraw_widget(self->gui->widget);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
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
// A slide printed on Cibachrome takes DT_CIBACHROME_SATURATION, its slider's default too; in v1 the field is the bias.
static inline float _auto_saturation(const dt_iop_negadoctor_params_t *const p)
{
  if(p->version == DT_NEGADOCTOR_V2 && dt_iop_negadoctor_slide_print(p)) return DT_CIBACHROME_SATURATION;
  if(!dt_iop_negadoctor_paper_dyes(p) || dt_iop_negadoctor_paper_mode(p)) return 0.0f;

  const float(*const M)[3] = dt_print_paper_dyes(p->paper);
  const float det = M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1])
                    - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0])
                    + M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]);
  return 1.0f / sqrtf(det) - 1.0f;
}

// What the wand adds to the corrected density of the white in channel c to find the mid grey's.
// On a color negative, the layer contrasts match the three layers, so that a grey sits as far from the white in each:
// the same distance for the three, NEGADOCTOR_WHITE_ABOVE_GREY on the film in the layer they raise least, which
// the others are matched to. A black and white film holds the grey in a single layer of silver, as far from the
// white in the three channels of the scan, and there the contrasts tone the print, grey included.
static inline float _grey_shift(const dt_iop_negadoctor_params_t *const p, const dt_iop_negadoctor_data_t *const d,
                                const int c)
{
  if(p->film_stock == DT_FILMSTOCK_SLIDE) return -DT_SLIDE_GREY_ABOVE_WHITE;
  return NEGADOCTOR_WHITE_ABOVE_GREY * ((p->film_stock == DT_FILMSTOCK_NB) ? d->wb_high[c] : v_minf(d->wb_high));
}

// The wand's grade and exposure without a paper, on a negative or a slide shown: the white, the brightest point of
// the area, shows at 90 % and the grey at 18 %, both before the gloss, in the channel that shows the white lightest.
// The white is each channel's densest value on a negative's film, and the grey NEGADOCTOR_WHITE_ABOVE_GREY clearer
// (_grey_shift()), as in the Cineon aims; on a slide, each channel's clearest value, and the grey
// DT_SLIDE_GREY_ABOVE_WHITE denser in each, where a normally exposed slide shows the scene's mid grey. At both,
// the print shows log10 = gamma · (log10(exposure) + pivot - shown) (_shown_density()): the difference between
// them gives the grade, and the white the exposure, as its picker sets it. In v2 the grade turns the print about
// that white, and the exposure is the one its picker gives at any grade; in v1, the one at the grade found.
static void _auto_print_without_paper(dt_iop_module_t *self, const dt_iop_negadoctor_data_t *const d)
{
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  const gboolean slide = (p->film_stock == DT_FILMSTOCK_SLIDE);
  const float *const value = slide ? self->picked_color_max : _picked_densest(self, p);
  dt_aligned_pixel_t grey_shift = { 0.0f };
  for(int c = 0; c < 3; c++) grey_shift[c] = _grey_shift(p, d, c);
  dt_aligned_pixel_t white = { 0.0f };
  dt_aligned_pixel_t grey = { 0.0f };
  _shown_density(p, d, value, _no_shift, white);
  _shown_density(p, d, value, grey_shift, grey);
  const int lightest = _channel_of_min(white);
  dt_iop_color_picker_set_deciding_channel(self, lightest);

  // A black that takes off all the light of the white or the grey has no solution: keep exposure and grade.
  if(!isfinite(white[lightest]) || !isfinite(grey[lightest]) || grey[lightest] <= white[lightest]) return;

  const float log_white = log10f(dt_iop_negadoctor_unglossed(NEGADOCTOR_WHITE_PRINT, p->soft_clip));
  const float log_grey = log10f(dt_iop_negadoctor_unglossed(NEGADOCTOR_GREY_PRINT, p->soft_clip));
  // the grade as the slider holds it, a slide's contrast times DT_SLIDE_GRADE
  const float scale = slide ? DT_SLIDE_GRADE : 1.0f;
  // Once the grade is clamped, the grey misses its aim and the white, which was picked, keeps it.
  p->gamma = CLAMPF(scale * (log_white - log_grey) / (grey[lightest] - white[lightest]),
                    dt_bauhaus_slider_get_hard_min(g->gamma), dt_bauhaus_slider_get_hard_max(g->gamma));
  p->exposure = CLAMPF(_shown_exposure(p, white, lightest, fmaxf(p->gamma, 1.0f) / scale),
                       powf(2.0f, dt_bauhaus_slider_get_hard_min(g->exposure)),
                       powf(2.0f, dt_bauhaus_slider_get_hard_max(g->exposure)));

  if(p->version == DT_NEGADOCTOR_V2)
    p->offset = CLAMPF(_auto_saturation(p), dt_bauhaus_slider_get_hard_min(g->saturation),
                       dt_bauhaus_slider_get_hard_max(g->saturation));
}

// The wand's grade and exposure on a paper: the white prints at the white aim's luminance and the grey at the grey
// aim's, through the paper's curve, dyes and veil, so that a white whose channels the film does not hold equal still
// prints as light as the aim. For a grade, one exposure prints the white at its aim; with the white held there, a
// higher grade prints the grey darker: both by bisection. The exposure is then the one the exposure picker gives at
// that grade; the grade turns the print about the paper's white, so that it moves it little. The white is each
// channel's densest value on the film, the grey 0.43 D clearer (_grey_shift()). A slide on Cibachrome takes its
// contrast for the grade: its white is each channel's clearest value, a 90 % white, and its grey the density
// DT_SLIDE_GREY_ABOVE_WHITE above it in each, where a normally exposed slide shows the scene's mid grey, 18 %, as
// the films' data sheets give it.
// The paper has no gloss, and the colors follow its curve: no saturation, but on Cibachrome (_auto_saturation()).
static void _auto_print_on_paper(dt_iop_module_t *self, const dt_iop_negadoctor_data_t *const d)
{
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  const float *const value = d->slide_print ? self->picked_color_max : _picked_densest(self, p);
  dt_aligned_pixel_t white = { 0.0f };
  dt_aligned_pixel_t grey = { 0.0f };
  for(int c = 0; c < 3; c++)
  {
    white[c] = _corrected_density(d, c, value[c]);
    grey[c] = white[c] + _grey_shift(p, d, c);
  }
  // the channel that prints the white lightest: a negative's smallest corrected density, a slide's largest
  dt_iop_color_picker_set_deciding_channel(self, d->slide_print ? _channel_of_max(white) : _channel_of_min(white));

  // A veil so light that it prints black itself lighter than 18 % has no solution: keep exposure and grade.
  if(!isfinite(_paper_channel_density(NEGADOCTOR_GREY_PRINT, p->black))) return;

  dt_iop_negadoctor_data_t print = *d;
  print.paper_black = p->black;
  print.paper_saturation = 1.0f + _auto_saturation(p);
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
  p->offset = _auto_saturation(p);
}

// Set the black first, then the print exposure and the grade from the film settings and that black, so that the
// brightest point of the picked area, a white that keeps its detail, prints as diffuse white at 90 % and a density
// clearer than it on a negative, denser on a slide, as mid grey at 18 %, in the channel closest to white; in v2, set
// the saturation as its own wand does.
// The black is the one its own picker sets, which depends on neither the exposure nor the grade: without a paper,
// in that picker's area; on a paper, from the paper's D max alone. The brightest point is each channel's densest
// value on a negative's film and its clearest on a slide, as the print exposure picker takes it, and the exposure is
// the one that picker gives at the grade found: in v2 at every grade, which turns the print about that white. The
// white is the frame's own: Cineon's aims sit at fixed densities, which only a normally exposed negative reaches, so
// an underexposed frame printed from them comes out dark. On a paper, the aims are the luminances of the white and
// the grey printed through its curve, dyes and veil, all three channels together (_auto_print_on_paper()); without
// one, a channel's, through the film's or the paper's dyes (_auto_print_without_paper()).
static void apply_auto_print(dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_data_t d;
  dt_iop_negadoctor_data_from_params(p, &d);

  // The white and the grey print on the black: it comes first. Without a paper, its area is that picker's, which is
  // not shown: the one it last had or, until it had one, the one it starts with. If it cannot be read, the black
  // stays. A paper's reads nothing.
  const gboolean shown = (p->film_stock == DT_FILMSTOCK_SLIDE && !d.paper);
  dt_aligned_pixel_t darkest = { 0.0f };
  if(d.paper || !dt_iop_color_picker_measure_max_of_min(g->black, darkest))
    p->black = CLAMPF(shown ? _slide_veil(&d, darkest) : _paper_black(&d, darkest),
                      dt_bauhaus_slider_get_hard_min(g->black), dt_bauhaus_slider_get_hard_max(g->black));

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

void color_picker_apply(dt_iop_module_t *self, GtkWidget *picker, dt_dev_pixelpipe_t *pipe __attribute__((unused)),
                        dt_dev_pixelpipe_iop_t *piece __attribute__((unused)))
{
  if(dt_gui_widgets_suppressed()) return;
  const dt_iop_negadoctor_gui_data_t *const g = (const dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);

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
  else if(picker == g->black_point)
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

/* ------------------------------------------------------------------------------------------------------------
 * The GUI: its own callbacks, and the widgets
 * ------------------------------------------------------------------------------------------------------------ */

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

// The print lists of the slide and of the black and white negative write the paper field, which they read as the
// paper they print on, none for any other value. A print changes what the sliders show, as the film stock does.
static void _print_on_callback(GtkWidget *combobox, dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;

  // The saturation goes with the paper as long as it is the one the paper starts with: one set by hand stays
  const gboolean untouched = (p->offset == _auto_saturation(p));
  p->paper = (dt_print_paper_t)GPOINTER_TO_INT(dt_bauhaus_combobox_get_data(combobox));
  if(untouched) p->offset = _auto_saturation(p);

  dt_gui_freeze_begin();
  dt_bauhaus_slider_set(g->saturation, p->offset);
  dt_gui_freeze_end();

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
  GtkWidget *const page1 = dt_ui_notebook_page(g->notebook, N_("film properties"), NULL);
  self->gui->widget = page1;

  // A slide's light source and film

  g->lightsource = dt_bauhaus_combobox_from_params(self, "lightsource");
  gtk_widget_set_tooltip_text(g->lightsource, _("The light the slide is scanned under.\n"
                                                "Under white light, the camera's input profile\n"
                                                "already sees the film's dyes as colors.\n"
                                                "Narrow RGB LEDs read the film in three narrow bands only:\n"
                                                "the film set below adds back what they miss,\n"
                                                "computed for the peaks of each light's LEDs.\n"
                                                "For another RGB light, choose the one whose green\n"
                                                "is closest: its peak matters the most, the red's the least."));

  g->film = dt_bauhaus_combobox_from_params(self, "film");
  gtk_widget_set_tooltip_text(g->film, _("The film of a slide scanned under the RGB light above.\n"
                                         "Each LED reads the film in a narrow band only, and misses\n"
                                         "the part of each dye the eye sees outside it, the magenta\n"
                                         "in the red above all: the film's dyes add it back.\n"
                                         "Printed, they take the scan to the layers of the paper instead.\n"
                                         "Computed from the film's published dyes for the light's LEDs:\n"
                                         "set the white balance with the neutral pickers."));

  // Dmin: a negative's film base, or a slide's bare light. The swatch's title, the picker's and sliders' tooltips and
  // the sliders' labels depend on the film, and toggle_stock_controls() sets them.

  g->Dmin_section = dt_ui_section_label_new(_("color of the film base"));
  gtk_box_pack_start(GTK_BOX(page1), g->Dmin_section, FALSE, FALSE, 0);
  g->light_section = dt_ui_section_label_new(_("color of the bare light"));
  gtk_box_pack_start(GTK_BOX(page1), g->light_section, FALSE, FALSE, 0);

  g->Dmin_row = GTK_WIDGET(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING));
  GtkWidget *row1 = g->Dmin_row;

  g->Dmin_picker = gtk_color_button_new();
  gtk_color_chooser_set_use_alpha(GTK_COLOR_CHOOSER(g->Dmin_picker), FALSE);
  gtk_box_pack_start(GTK_BOX(row1), GTK_WIDGET(g->Dmin_picker), TRUE, TRUE, 0);
  g_signal_connect(G_OBJECT(g->Dmin_picker), "color-set", G_CALLBACK(Dmin_picker_callback), self);

  g->Dmin_sampler = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, row1);

  gtk_box_pack_start(GTK_BOX(page1), GTK_WIDGET(row1), FALSE, FALSE, 0);

  g->Dmin_R = dt_bauhaus_slider_from_params(self, "Dmin[0]");
  dt_bauhaus_slider_set_digits(g->Dmin_R, 4);
  dt_bauhaus_slider_set_format(g->Dmin_R, "%");
  dt_bauhaus_slider_set_factor(g->Dmin_R, 100);
  dt_bauhaus_widget_set_label(g->Dmin_R, N_("D min red component"));

  g->Dmin_G = dt_bauhaus_slider_from_params(self, "Dmin[1]");
  dt_bauhaus_slider_set_digits(g->Dmin_G, 4);
  dt_bauhaus_slider_set_format(g->Dmin_G, "%");
  dt_bauhaus_slider_set_factor(g->Dmin_G, 100);
  dt_bauhaus_widget_set_label(g->Dmin_G, N_("D min green component"));

  g->Dmin_B = dt_bauhaus_slider_from_params(self, "Dmin[2]");
  dt_bauhaus_slider_set_digits(g->Dmin_B, 4);
  dt_bauhaus_slider_set_format(g->Dmin_B, "%");
  dt_bauhaus_slider_set_factor(g->Dmin_B, 100);
  dt_bauhaus_widget_set_label(g->Dmin_B, N_("D min blue component"));

  // D max

  g->D_max_section = dt_ui_section_label_new(_("dynamic range of the film"));
  gtk_box_pack_start(GTK_BOX(page1), g->D_max_section, FALSE, FALSE, 0);

  g->D_max = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, dt_bauhaus_slider_from_params(self, "D_max"));
  dt_color_picker_set_extremes(g->D_max, DT_COLOR_PICKER_EXTREMES_MIN);
  dt_bauhaus_slider_set_format(g->D_max, " D");
  gtk_widget_set_tooltip_text(g->D_max, _("Scale of the density range. It only sets the contrast;\n"
                                          "it does not change the density read in the image.\n"
                                          "Default 2.046 D (Cineon). The picker sets it to the densest value it finds."));

  // Layer calibration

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

  g->WB_high_norm = dt_action_button_new((dt_lib_module_t *)self, N_("normalize"), &Wb_high_norm_callback, self, _("normalize highlight white balance settings"), 0, 0);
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
  GtkWidget *const page2 = dt_ui_notebook_page(g->notebook, N_("corrections"), NULL);
  self->gui->widget = page2;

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

  // v2: one black point per channel, which holds both the bias and the shadows color cast, and the density the
  // three share. Its label, as theirs, and its tooltip are set by toggle_stock_controls(): a slide shows the black
  // points at white.
  g->black_point = dt_bauhaus_slider_new_with_range(dt_bauhaus_get_global(), DT_GUI_MODULE(self),
                                                    NEGADOCTOR_BLACK_POINT_MIN, NEGADOCTOR_BLACK_POINT_MAX, 0.01f,
                                                    0.0f, 3);
  dt_bauhaus_slider_set_soft_range(g->black_point, 0.0f, NEGADOCTOR_BLACK_POINT_MAX);
  // it writes no parameter by itself: _black_point_callback() does, and commits
  dt_bauhaus_set_use_default_callback(g->black_point);
  dt_bauhaus_widget_set_label(g->black_point, N_("black point"));
  g_signal_connect(G_OBJECT(g->black_point), "value-changed", G_CALLBACK(_black_point_callback), self);
  dt_color_picker_new(self, DT_COLOR_PICKER_AREA, g->black_point);
  dt_color_picker_set_extremes(g->black_point, DT_COLOR_PICKER_EXTREMES_MAX_OF_MIN);
  dt_color_picker_set_channel_scale(g->black_point, _picker_channel_scale);
  gtk_box_pack_start(GTK_BOX(page2), g->black_point, FALSE, FALSE, 0);

  g->black_point_density = dt_ui_label_new("");
  gtk_widget_set_tooltip_text(g->black_point_density,
                              _("Densities above the film base, in red, green and blue,\n"
                                "of the pixel the black point picker took."));
  gtk_widget_set_no_show_all(g->black_point_density, TRUE);
  gtk_box_pack_start(GTK_BOX(page2), g->black_point_density, FALSE, FALSE, 0);

  // v2: the white balance of the frame, the color of the black points from one neutral, which keeps their level.
  // Its picker sits on the title of the section, whose sliders are the three black points it sets.
  g->neutral_row[2] = GTK_WIDGET(gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING));
  gtk_box_pack_start(GTK_BOX(g->neutral_row[2]), dt_ui_section_label_new(_("white balance")), TRUE, TRUE, 0);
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
  // they drag over Cineon's range, and go further only when the density the three share takes them there
  dt_bauhaus_slider_set_soft_range(g->black_point_R, -1.0f, 1.0f);
  dt_bauhaus_slider_set_soft_range(g->black_point_G, -1.0f, 1.0f);
  dt_bauhaus_slider_set_soft_range(g->black_point_B, -1.0f, 1.0f);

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

  g->WB_low_norm = dt_action_button_new((dt_lib_module_t *)self, N_("normalize"), &Wb_low_norm_callback, self, _("normalize shadows white balance settings"), 0, 0);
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

  // the dodge and burn, set frame by frame as the sections above, on parts of it
  g->dodge = dt_negadoctor_dodge_gui_init(self);

  // Page PRINT PROPERTIES
  GtkWidget *const page3 = dt_ui_notebook_page(g->notebook, N_("print properties"), NULL);
  self->gui->widget = page3;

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
  dt_bauhaus_combobox_insert_section(g->paper, _("Negative paper"), DT_PRINT_PAPER_GENERIC);
  dt_bauhaus_combobox_insert_section(g->paper, _("Print film"), DT_PRINT_PAPER_KODAK_VISION_2383);
  gtk_widget_set_tooltip_text(g->paper, _("The paper, or the print film, that makes the print.\n"
                                          "Its curve gives the tones, from its white to its black.\n"
                                          "Its dyes give the colors, less saturated than RGB primaries.\n"
                                          "The generic paper has the papers' mean curve and the hues\n"
                                          "of their dyes, as saturated as Rec. 2020 allows."));

  // the paper a slide prints on, in the paper field, which toggle_stock_controls() shows in place of the
  // paper's section
  g->slide_paper = dt_bauhaus_combobox_new(dt_bauhaus_get_global(), DT_GUI_MODULE(self));
  dt_bauhaus_widget_set_label(g->slide_paper, N_("print on"));
  dt_bauhaus_combobox_add_full(g->slide_paper, _("None (the slide itself)"), DT_BAUHAUS_COMBOBOX_ALIGN_RIGHT,
                               GINT_TO_POINTER(DT_PRINT_PAPER_NONE), NULL, TRUE);
  dt_bauhaus_combobox_add_full(g->slide_paper, _("Cibachrome (approximate)"), DT_BAUHAUS_COMBOBOX_ALIGN_RIGHT,
                               GINT_TO_POINTER(DT_PRINT_PAPER_ILFOCHROME_CLASSIC), NULL, TRUE);
  dt_bauhaus_combobox_add_full(g->slide_paper, _("Cibachrome, soft toe and shoulder (approximate)"),
                               DT_BAUHAUS_COMBOBOX_ALIGN_RIGHT,
                               GINT_TO_POINTER(DT_PRINT_PAPER_ILFOCHROME_CLASSIC_SOFT), NULL, TRUE);
  dt_bauhaus_combobox_insert_section(g->slide_paper, _("Positive paper"), DT_PRINT_PAPER_NONE);
  gtk_widget_set_tooltip_text(g->slide_paper, _("The paper the slide is printed on, or none to show the slide\n"
                                                "itself, as on a light table.\n"
                                                "Cibachrome, Ilfochrome Classic, is a positive paper with its\n"
                                                "own contrast and colors: its dyes are Ilford's, but its curve\n"
                                                "is approximate, built from the three figures Ilford publishes.\n"
                                                "The soft toe and shoulder version measures Ilford's exposure\n"
                                                "range as a black and white paper's: the highlights and\n"
                                                "shadows roll off more gently. About 0.6 EV less exposure\n"
                                                "prints its midtones as the first one does.\n"
                                                "The film set in the film properties tab takes the scan\n"
                                                "to the paper's layers, which do not read the slide as the LEDs do:\n"
                                                "without one, or under white light, the print takes\n"
                                                "the scan's densities as they are."));
  gtk_box_pack_start(GTK_BOX(page3), g->slide_paper, FALSE, FALSE, 0);
  g_signal_connect(G_OBJECT(g->slide_paper), "value-changed", G_CALLBACK(_print_on_callback), self);

  // the MULTIGRADE paper a black and white negative prints on, in the paper field too
  g->bw_paper = dt_bauhaus_combobox_new(dt_bauhaus_get_global(), DT_GUI_MODULE(self));
  dt_bauhaus_widget_set_label(g->bw_paper, N_("print on"));
  dt_bauhaus_combobox_add_full(g->bw_paper, _("None"), DT_BAUHAUS_COMBOBOX_ALIGN_RIGHT,
                               GINT_TO_POINTER(DT_PRINT_PAPER_NONE), NULL, TRUE);
  dt_bauhaus_combobox_add_full(g->bw_paper, _("Ilford Multigrade FB Classic"), DT_BAUHAUS_COMBOBOX_ALIGN_RIGHT,
                               GINT_TO_POINTER(DT_PRINT_PAPER_ILFORD_MULTIGRADE_FB_CLASSIC), NULL, TRUE);
  dt_bauhaus_combobox_add_full(g->bw_paper, _("Ilford Multigrade RC Deluxe"), DT_BAUHAUS_COMBOBOX_ALIGN_RIGHT,
                               GINT_TO_POINTER(DT_PRINT_PAPER_ILFORD_MULTIGRADE_RC_DELUXE), NULL, TRUE);
  dt_bauhaus_combobox_insert_section(g->bw_paper, _("Negative paper"), DT_PRINT_PAPER_NONE);
  gtk_widget_set_tooltip_text(g->bw_paper, _("The black and white paper the negative is printed on, or none\n"
                                             "to print it as a power of the light.\n"
                                             "Ilford's Multigrade papers have their own toe and shoulder,\n"
                                             "from Ilford's curves, and the paper grade picks their filter:\n"
                                             "4 is filter 2, about 2.2 filter 00 and 6.4 filter 5, and a\n"
                                             "harder filter needs more exposure, as under the enlarger."));
  gtk_box_pack_start(GTK_BOX(page3), g->bw_paper, FALSE, FALSE, 0);
  g_signal_connect(G_OBJECT(g->bw_paper), "value-changed", G_CALLBACK(_print_on_callback), self);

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
                                             "The picker prints the brightest point of the area at 90 %, as the wand:\n"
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
                                          "down to the screen's. The picker takes the paper's D max,\n"
                                          "the darkest it prints, to the screen's black, whatever the area:\n"
                                          "the exposure and the grade then set how dark the print goes."));

  g->gamma = dt_bauhaus_slider_from_params(self, "gamma");
  dt_bauhaus_slider_set_soft_range(g->gamma, 1.0f, 10.0f);
  // its label, factor and tooltip are set by toggle_stock_controls(): a slide shows it as a contrast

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
                                               "The wand sets it to 0 %, to 15 % on Cibachrome,\n"
                                               "and with the paper's primaries only,\n"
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
                                               "or a color slide, shown as the light through it, without inversion.\n"
                                               "A digital image is printed as the color negative it would have made,\n"
                                               "its mid grey 0.75 D above the film base and 0.43 D below its white."));

  g->version = dt_bauhaus_combobox_from_params(self, "version");
  gtk_widget_set_tooltip_text(g->version, _("v1: the shadows color cast scales the film exposure bias,\n"
                                            "so it does nothing at zero bias and reverses with a negative one.\n"
                                            "v2: one black point per channel holds both the bias and the color cast.\n"
                                            "Switching keeps the image as it is, except where v1 cannot hold it."));

  // the tabs stand apart from the film stock and the version, which apply to all of them
  gtk_widget_set_margin_top(GTK_WIDGET(g->notebook), DT_GUI_BOX_SPACING);
  gtk_box_pack_start(GTK_BOX(self->gui->widget), GTK_WIDGET(g->notebook), FALSE, FALSE, 0);
  // the page saved may be beyond the last one
  const int active_page = MIN(dt_conf_get_int("plugins/darkroom/negadoctor/gui_page"),
                              gtk_notebook_get_n_pages(g->notebook) - 1);
  gtk_widget_show(gtk_notebook_get_nth_page(g->notebook, active_page));
  gtk_notebook_set_current_page(g->notebook, active_page);

}

void gui_cleanup(struct dt_iop_module_t *self)
{
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);
  if(!IS_NULL_PTR(g) && GTK_IS_NOTEBOOK(g->notebook))
    dt_conf_set_int("plugins/darkroom/negadoctor/gui_page", gtk_notebook_get_current_page(g->notebook));
  if(!IS_NULL_PTR(g)) dt_negadoctor_dodge_gui_cleanup(g->dodge);
  IOP_GUI_FREE;
}

void gui_changed(dt_iop_module_t *self, GtkWidget *w, void *previous __attribute__((unused)))
{
  dt_iop_negadoctor_params_t *p = (dt_iop_negadoctor_params_t *)self->params;
  dt_iop_negadoctor_gui_data_t *g = (dt_iop_negadoctor_gui_data_t *)dt_iop_gui_data(self);

  // a setting of the dodge and burn tool, which the shapes drawn take: nothing else depends on it
  if(!IS_NULL_PTR(w) && g_object_get_data(G_OBJECT(w), "dt-masks-tool-setting"))
  {
    dt_negadoctor_dodge_gui_changed(self);
    return;
  }
  // a digital image is printed by v2 alone, whose version list it hides: it switches from v1 as the list would
  const gboolean to_v2 = (w == g->film_stock && dt_iop_negadoctor_digital(p) && p->version == DT_NEGADOCTOR_V1);
  if(IS_NULL_PTR(w) || w == g->film_stock)
  {
    // the paper field goes back to the paper list's default when it holds a paper the new film stock does not
    // print on: a slide's or a black and white negative's
    if(w == g->film_stock && p->film_stock != DT_FILMSTOCK_SLIDE && !dt_iop_negadoctor_is_paper(p->paper))
    {
      p->paper = ((const dt_iop_negadoctor_params_t *)self->default_params)->paper;
      // the saturation a Cibachrome starts with goes with it
      if(p->version == DT_NEGADOCTOR_V2 && p->offset == DT_CIBACHROME_SATURATION) p->offset = 0.0f;
      dt_gui_freeze_begin();
      dt_bauhaus_slider_set(g->saturation, p->offset);
      dt_gui_freeze_end();
    }
    if(to_v2)
    {
      p->version = DT_NEGADOCTOR_V2;
      dt_gui_freeze_begin();
      dt_bauhaus_combobox_set_from_value(g->version, DT_NEGADOCTOR_V2);
      dt_gui_freeze_end();
    }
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

  // switching versions moves the black points to the other version's sliders, at the same densities: v1 stores
  // them as fractions of the film's D max, v2 of Cineon's
  if(w == g->version || to_v2)
  {
    dt_iop_negadoctor_params_t v1 = *p;
    v1.version = DT_NEGADOCTOR_V1;
    const float v2_per_v1 = dt_iop_negadoctor_black_point_unit(&v1) / DT_PRINT_REFERENCE_D_MAX;
    if(p->version == DT_NEGADOCTOR_V2)
    {
      for(int c = 0; c < 3; c++)
        p->black_point[c] = CLAMPF(p->offset * p->wb_low[c] * v2_per_v1,
                                   dt_bauhaus_slider_get_hard_min(g->black_point_R),
                                   dt_bauhaus_slider_get_hard_max(g->black_point_R));
      // in v2 the bias field holds the saturation, which starts as v1 renders
      p->offset = 0.0f;
    }
    else
    {
      // the bias is the black point farthest from the film base, which the others scale down from
      const dt_aligned_pixel_t distance
          = { fabsf(p->black_point[0]), fabsf(p->black_point[1]), fabsf(p->black_point[2]), 0.0f };
      const float farthest = p->black_point[_channel_of_max(distance)];
      p->offset = CLAMPF(farthest / v2_per_v1, dt_bauhaus_slider_get_hard_min(g->offset),
                         dt_bauhaus_slider_get_hard_max(g->offset));
      for(int c = 0; c < 3; c++)
        p->wb_low[c] = isnormal(farthest) ? CLAMP(p->black_point[c] / farthest,
                                                  dt_bauhaus_slider_get_hard_min(g->wb_low_R),
                                                  dt_bauhaus_slider_get_hard_max(g->wb_low_R))
                                          : 1.0f;
    }
    _black_point_sliders_set(g, p);
    // D max shows with v1 only
    toggle_stock_controls(self);
  }

  if(IS_NULL_PTR(w) || w == g->version || to_v2)
  {
    const gboolean v1 = (p->version == DT_NEGADOCTOR_V1);
    GtkWidget *const v1_widgets[7] = { g->offset, g->WB_low_section, g->WB_low_row,
                                       g->wb_low_R, g->wb_low_G, g->wb_low_B, g->WB_high_row };
    GtkWidget *const v2_widgets[8] = { g->black_point, g->black_point_R, g->black_point_G, g->black_point_B,
                                       g->saturation, g->neutral_row[0], g->neutral_row[1], g->neutral_row[2] };
    for(int k = 0; k < 7; k++) gtk_widget_set_visible(v1_widgets[k], v1);
    for(int k = 0; k < 8; k++) gtk_widget_set_visible(v2_widgets[k], !v1);
    _neutrals_status_show(g);
  }

  // a paper prints only v2's color negative, and only when the print goes through it; v2's black and white
  // negative has its own list
  if(IS_NULL_PTR(w) || w == g->version || w == g->film_stock || w == g->print)
  {
    const gboolean color_v2 = p->version == DT_NEGADOCTOR_V2 && dt_iop_negadoctor_color_negative(p);
    const gboolean bw_v2 = p->version == DT_NEGADOCTOR_V2 && p->film_stock == DT_FILMSTOCK_NB;
    gtk_widget_set_visible(g->paper_section, color_v2);
    gtk_widget_set_visible(g->print, color_v2);
    gtk_widget_set_visible(g->paper, color_v2 && p->print != DT_NEGADOCTOR_PRINT_NONE);
    gtk_widget_set_visible(g->bw_paper, bw_v2);
  }

  // on a MULTIGRADE paper, the grades are its filters, 000 to 5
  if(IS_NULL_PTR(w) || w == g->version || w == g->film_stock || w == g->bw_paper)
  {
    const gboolean multigrade = dt_iop_negadoctor_multigrade(p) != DT_NEGADOCTOR_MULTIGRADE_NONE;
    dt_bauhaus_slider_set_offset(g->gamma, multigrade ? DT_NEGADOCTOR_MULTIGRADE_SHOWN : 0.0f);
    dt_bauhaus_slider_set_text_func(g->gamma, multigrade ? &dt_negadoctor_multigrade_filter_text : NULL);
    dt_bauhaus_slider_set_hard_min(g->gamma, multigrade ? DT_NEGADOCTOR_MULTIGRADE_GRADE_000 : 1.0f);
    dt_bauhaus_slider_set_hard_max(g->gamma, multigrade ? DT_NEGADOCTOR_MULTIGRADE_GRADE_5 : 20.0f);
    dt_bauhaus_slider_set_soft_range(g->gamma, multigrade ? DT_NEGADOCTOR_MULTIGRADE_GRADE_000 : 1.0f,
                                     multigrade ? DT_NEGADOCTOR_MULTIGRADE_GRADE_5 : 10.0f);
    dt_negadoctor_dodge_gui_set_multigrade(self, multigrade);
    gtk_widget_queue_draw(g->gamma);
  }

  // a slide's film shows or prints it only under the RGB LEDs its matrices are computed for
  if(IS_NULL_PTR(w) || w == g->film_stock || w == g->lightsource)
    gtk_widget_set_visible(g->film,
                           p->film_stock == DT_FILMSTOCK_SLIDE && p->lightsource != DT_SCAN_LIGHTSOURCE_WHITE);

  // The wand prints a negative, or shows or prints a slide, whose white is its clearest point, or a digital image,
  // whose white is its lightest. Leaving a slide may have put the default paper back above.
  if(IS_NULL_PTR(w) || w == g->version || w == g->film_stock || w == g->slide_paper)
  {
    const gboolean slide = (p->film_stock == DT_FILMSTOCK_SLIDE);
    dt_color_picker_set_extremes(g->auto_print, (slide || dt_iop_negadoctor_digital(p)) ? DT_COLOR_PICKER_EXTREMES_MAX
                                                                       : DT_COLOR_PICKER_EXTREMES_MIN);
    _auto_print_tooltip_update(g, p);
  }

  // a film base picked or typed since moves the densities of the pixel the black point picker took, and so does a
  // film stock that reads the scan otherwise; v1 has no such picker
  if(IS_NULL_PTR(w) || w == g->Dmin_R || w == g->Dmin_G || w == g->Dmin_B || w == g->version || w == g->film_stock)
    _black_point_density_update(g, p);

  // the unit of the black points is D max in v1 on a negative only
  if(IS_NULL_PTR(w) || w == g->D_max || w == g->version || w == g->film_stock) _density_sliders_update(g, p);

  // the level of the black points: one of them or the contrast of a layer moves it, and a digital image's layers
  // all weigh the same. After the unit, whose digits round what the slider holds.
  if(IS_NULL_PTR(w) || w == g->black_point_R || w == g->black_point_G || w == g->black_point_B || w == g->wb_high_R
     || w == g->wb_high_G || w == g->wb_high_B || w == g->version || w == g->film_stock)
    _black_point_level_show(g, p);

  if(IS_NULL_PTR(w) || w == g->wb_low_R || w == g->wb_low_G || w == g->wb_low_B || w == g->version)
  {
    WB_low_picker_update(self);
  }

  // A full paper profile prints through the paper's curve, where the paper black's default, the paper's own D max,
  // is not the one without a paper or with its primaries alone. Crossing from one to the other keeps the sliders:
  // the wand sets them again for that side.
  const gboolean paper_mode = dt_iop_negadoctor_paper_mode(p);
  const gboolean veil = paper_mode || p->film_stock == DT_FILMSTOCK_SLIDE;
  if(IS_NULL_PTR(w) || w == g->film_stock || paper_mode != g->paper_mode)
    dt_bauhaus_slider_set_default(g->black, veil ? 0.0f : DT_PRINT_BLACK_WITHOUT_PAPER);
  // Cibachrome starts more saturated than its curve and dyes print
  dt_bauhaus_slider_set_default(g->saturation, (p->version == DT_NEGADOCTOR_V2 && dt_iop_negadoctor_slide_print(p))
                                                   ? DT_CIBACHROME_SATURATION
                                                   : 0.0f);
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
  dt_negadoctor_dodge_gui_update(self);

  // Update custom stuff
  gui_changed(self, NULL, NULL);
}

void gui_focus(struct dt_iop_module_t *self, gboolean in)
{
  dt_negadoctor_dodge_gui_focus(self, in);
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

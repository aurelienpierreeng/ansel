/*
    This file is part of the Ansel project.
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

/**
 * @file silverretention_gui.c
 * @brief Panel half of the silver retention module: one widget per parameter, built from the
 * introspection of the params declared in silverretention.h, the pickers of white and range,
 * and the presets.
 */

#ifdef HAVE_CONFIG_H
#include "config.h" // conditional-ok: generated only when the build system defines HAVE_CONFIG_H
#endif
#include "common/colorspaces_inline_conversions.h"
#include "develop/dev_history.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "gui/color_picker_proxy.h"
#include "gui/presets.h"
#include "system/mem_alloc.h"
#include "widgets/bauhaus.h"
#include "widgets/label.h"
#include "widgets/widget_settings.h"
#include "iop/silverretention.h"
#include "iop/iop_api.h"

#include <math.h>

#include <gtk/gtk.h>

typedef struct dt_iop_silverretention_gui_data_t
{
  GtkWidget *stage, *silver, *white, *range, *hold, *desaturation, *edge, *radius, *flash, *flash_hue;
} dt_iop_silverretention_gui_data_t;

/* Starting points named after the process each one stands for. None is calibrated on film: the
 * amounts are a full and a half retention; doc/silver-retention.md says what else is sourced. */
void init_presets(dt_iop_module_so_t *self)
{
  const dt_iop_silverretention_params_t defaults = {
    .stage = DT_SILVER_STAGE_INTERPOSITIVE,
    .silver = 0.25f,
    .white = 4.0f,
    .range = 10.0f,
    .hold = 0.0f,
    .desaturation = 0.0f,
    .edge = 0.0f,
    .radius = 11.0f,
    .flash = 0.0f,
    .flash_hue = 40.0f,
  };
  dt_iop_silverretention_params_t p = defaults;

  // The silver of a negative makes its highlights denser: held at white, the print would push every
  // tone under white down, so the lab times it on middle grey
  p.stage = DT_SILVER_STAGE_NEGATIVE;
  p.silver = 1.0f;
  p.hold = 1.0f;
  dt_gui_presets_add_generic(_("bleach bypass, negative"), self->op, self->version(), &p, sizeof(p), 1);

  p.silver = 0.5f;
  dt_gui_presets_add_generic(_("half bleach bypass, negative"), self->op, self->version(), &p, sizeof(p), 1);

  // The silver of an interpositive darkens its shadows and leaves white where it was; NEC aimed at
  // contrast and midtones rather than blacker blacks, which a short density range gives
  p = defaults;
  p.silver = 0.5f;
  p.range = 4.0f;
  dt_gui_presets_add_generic(_("NEC, interpositive"), self->op, self->version(), &p, sizeof(p), 1);
}

/* Both read the module's input per channel (doc/color-picker.md), before the flash, which is not part
 * of the scene: the brightest channel of the area is white, and range reaches from that white down
 * to its darkest channel, so that it is picked after white. The channel kept is named to the
 * darkroom, which marks its pixel with a + when the picker's extremes are displayed. */
void color_picker_apply(dt_iop_module_t *self, GtkWidget *picker, dt_dev_pixelpipe_t *pipe,
                        dt_dev_pixelpipe_iop_t *piece)
{
  (void)pipe;
  dt_iop_silverretention_gui_data_t *g = (dt_iop_silverretention_gui_data_t *)dt_iop_gui_data(self);
  dt_iop_silverretention_params_t *p = (dt_iop_silverretention_params_t *)self->params;
  const dt_iop_module_t *sampled = (!IS_NULL_PTR(piece) && !IS_NULL_PTR(piece->module)) ? piece->module : self;
  const float *max = sampled->picked_color_max;
  const float *min = sampled->picked_color_min;

  // An area not sampled yet comes with its minimum above its maximum
  if(max[0] < min[0]) return;

  dt_gui_freeze_begin();
  if(picker == g->white)
  {
    int brightest = 0;
    for(int c = 1; c < 3; c++)
      if(max[c] > max[brightest]) brightest = c;
    dt_iop_color_picker_set_deciding_channel(self, brightest);
    const float exposure = log2f(fmaxf(max[brightest], 1e-6f) / DT_IOP_SILVERRETENTION_MIDDLE_GREY);
    p->white = CLAMP(exposure, 0.0f, 10.0f);
    dt_bauhaus_slider_set(g->white, p->white);
  }
  else if(picker == g->range)
  {
    int darkest = 0;
    for(int c = 1; c < 3; c++)
      if(min[c] < min[darkest]) darkest = c;
    dt_iop_color_picker_set_deciding_channel(self, darkest);
    const float depth = p->white - log2f(fmaxf(min[darkest], 1e-6f) / DT_IOP_SILVERRETENTION_MIDDLE_GREY);
    p->range = CLAMP(depth, 1.0f, 20.0f);
    dt_bauhaus_slider_set(g->range, p->range);
  }
  dt_gui_freeze_end();

  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

void gui_init(struct dt_iop_module_t *self)
{
  dt_iop_silverretention_gui_data_t *g = IOP_GUI_ALLOC(silverretention);

  // The sliders would create this box on first use, but the first section label comes before them
  self->gui->widget = gtk_box_new(GTK_ORIENTATION_VERTICAL, DT_GUI_BOX_SPACING);

  gtk_box_pack_start(GTK_BOX(self->gui->widget), dt_ui_section_label_new(_("silver")), FALSE, FALSE, 0);

  g->stage = dt_bauhaus_combobox_from_params(self, "stage");
  gtk_widget_set_tooltip_text(g->stage, _("Film of the chain where the silver is kept.\n"
                                          "Original negative: dense in the highlights, which the silver brightens\n"
                                          "and hardens, as bleach bypass or skip bleach on the camera negative.\n"
                                          "Interpositive: dense in the shadows, which the silver darkens,\n"
                                          "as NEC does."));

  g->silver = dt_bauhaus_slider_from_params(self, "silver");
  dt_bauhaus_slider_set_format(g->silver, "%");
  gtk_widget_set_tooltip_text(g->silver, _("Silver kept in the film, as a fraction of its dye density.\n"
                                           "More silver raises the contrast."));

  g->white = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, dt_bauhaus_slider_from_params(self, "white"));
  dt_color_picker_set_extremes(g->white, DT_COLOR_PICKER_EXTREMES_MAX);
  dt_bauhaus_slider_set_format(g->white, _(" EV"));
  gtk_widget_set_tooltip_text(g->white, _("Scene exposure, above middle grey, that the print renders as white.\n"
                                          "Interpositive: no silver is kept above it.\n"
                                          "Negative: the silver keeps growing above it.\n"
                                          "The picker sets it on the brightest channel of the area."));

  g->range = dt_color_picker_new(self, DT_COLOR_PICKER_AREA, dt_bauhaus_slider_from_params(self, "range"));
  dt_color_picker_set_extremes(g->range, DT_COLOR_PICKER_EXTREMES_MIN);
  dt_bauhaus_slider_set_format(g->range, _(" EV"));
  gtk_widget_set_tooltip_text(g->range, _("Interpositive: depth below white where the silver stops growing.\n"
                                          "Short puts the contrast in the midtones and only shifts the blacks,\n"
                                          "long keeps the deepest shadows getting denser.\n"
                                          "Negative: depth below white of the negative's base,\n"
                                          "under which the scene gets no silver.\n"
                                          "The picker sets it from white down to the darkest channel of the area."));

  gtk_box_pack_start(GTK_BOX(self->gui->widget), dt_ui_section_label_new(_("print")), FALSE, FALSE, 0);

  g->hold = dt_bauhaus_slider_from_params(self, "hold");
  dt_bauhaus_slider_set_format(g->hold, "%");
  gtk_widget_set_tooltip_text(g->hold, _("Print exposure given back to middle grey, as a lab would time the print.\n"
                                         "0 % keeps white in place, 100 % keeps middle grey in place.\n"
                                         "With a flash, that tone also keeps its neutral color."));

  g->desaturation = dt_bauhaus_slider_from_params(self, "desaturation");
  dt_bauhaus_slider_set_format(g->desaturation, "%");
  gtk_widget_set_tooltip_text(g->desaturation, _("Pull the colors toward grey where the silver is dense.\n"
                                                 "Neutral silver alone keeps the color ratios: this is a look,\n"
                                                 "not part of the physical model."));

  gtk_box_pack_start(GTK_BOX(self->gui->widget), dt_ui_section_label_new(_("edges")), FALSE, FALSE, 0);

  g->edge = dt_bauhaus_slider_from_params(self, "edge");
  dt_bauhaus_slider_set_format(g->edge, "%");
  dt_bauhaus_slider_set_soft_max(g->edge, 1.0f);
  gtk_widget_set_tooltip_text(g->edge, _("Adjacency effect of the development: the silver gets denser\n"
                                         "next to thin areas and thinner next to dense ones.\n"
                                         "Color negatives measure 5 to 30 %; more is a look."));

  g->radius = dt_bauhaus_slider_from_params(self, "radius");
  dt_bauhaus_slider_set_format(g->radius, _(" px"));
  gtk_widget_set_tooltip_text(g->radius, _("Reach of the adjacency effect, in pixels of the full-resolution image.\n"
                                           "On film it is about 70 µm. In a 24 Mpx image, that is 16 px for Super 35,\n"
                                           "11 px for 24x36 and 6 px for 120 (6x6). A smaller radius gives finer edges."));

  gtk_box_pack_start(GTK_BOX(self->gui->widget), dt_ui_section_label_new(_("flash")), FALSE, FALSE, 0);

  g->flash = dt_bauhaus_slider_from_params(self, "flash");
  dt_bauhaus_slider_set_format(g->flash, "%");
  dt_bauhaus_slider_set_soft_max(g->flash, 0.25f);
  gtk_widget_set_tooltip_text(g->flash, _("Uniform exposure given to the negative before development, as a share\n"
                                          "of middle grey. It lifts and tints the shadows, barely the highlights,\n"
                                          "and the more of it, the further up the tint reaches."));

  g->flash_hue = dt_bauhaus_slider_from_params(self, "flash_hue");
  dt_bauhaus_slider_set_format(g->flash_hue, "\302\260");
  gtk_widget_set_tooltip_text(g->flash_hue, _("Hue of the filter in front of the flash."));
  // The hue at full saturation, as the hue sliders of other modules paint it: the filter itself, at
  // the module's fixed purity and display-encoded, is too pale to read the hue from
  for(int i = 0; i < DT_BAUHAUS_SLIDER_MAX_STOPS; i++)
  {
    const float stop = (float)i / (float)(DT_BAUHAUS_SLIDER_MAX_STOPS - 1);
    // The last stop is hue 1, which the HSV conversion does not cover: it is hue 0 again
    const dt_aligned_pixel_t HSV = { (stop < 1.f) ? stop : 0.f, 1.f, 1.f, 0.f };
    dt_aligned_pixel_t RGB = { 0.f };
    dt_HSV_2_RGB(HSV, RGB);
    dt_bauhaus_slider_set_stop(g->flash_hue, stop, RGB[0], RGB[1], RGB[2]);
  }
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

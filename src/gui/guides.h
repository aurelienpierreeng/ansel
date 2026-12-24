/*
    This file is part of darktable,
    Copyright (C) 2012 Richard Wonka.
    Copyright (C) 2012-2016 Tobias Ellinghaus.
    Copyright (C) 2020-2021 Diederik Ter Rahe.
    Copyright (C) 2020 Pascal Obry.
    Copyright (C) 2021 Aldric Renaudin.
    Copyright (C) 2022 Chris Elston.
    Copyright (C) 2022 Martin Bařinka.
    Copyright (C) 2024 Aurélien PIERRE.
    Copyright (C) 2026 Guillaume Stutin.
    
    darktable is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.
    
    darktable is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.
    
    You should have received a copy of the GNU General Public License
    along with darktable.  If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef DT_GUI_GUIDES_H
#define DT_GUI_GUIDES_H

#include "develop/imageop.h"

typedef void (*dt_guides_draw_callback)(cairo_t *cr, const float x, const float y,
                                        const float w, const float h,
                                        const float zoom_scale, void *user_data);

typedef GtkWidget *(*dt_guides_widget_callback)(dt_iop_module_t *self, void *user_data);

typedef struct dt_guides_t
{
  char name[64];
  dt_guides_draw_callback draw;
  dt_guides_widget_callback widget;
  void *user_data;
  GDestroyNotify free;
  gboolean support_flip;
} dt_guides_t;

/** Register the built-in guide overlays. Called by the GUI bootstrap; the list itself is
 * module-private to gui/guides.c -- every reader lives there. */
void dt_guides_init(void);
void dt_guides_cleanup(void);

/** Create a popover to set the guides up, relative to `button`. Each call makes a new one with
 * its own widgets, over the same settings: the darkroom toolbox has one, the camera's live view
 * window another. */
GtkWidget *dt_guides_popover(GtkWidget *button);
/** Load the settings into `popover`'s widgets again, before it shows: another popover may have
 * changed them. */
void dt_guides_update_popover_values(GtkWidget *popover);

/** Draw the chosen guide over the rectangle, if the current view's guides toggle is on. */
void dt_guides_draw(cairo_t *cr, const float left, const float top, const float width, const float height,
                    const float zoom_scale);
/** Draw the chosen guide over the rectangle, whatever the toggle says: for a caller with a
 * toggle of its own. */
void dt_guides_draw_lines(cairo_t *cr, const float left, const float top, const float width, const float height,
                          const float zoom_scale);

// routines for the module toolbar button
void dt_guides_update_button_state();
void dt_guides_button_toggled(gboolean active);

void dt_guides_set_overlay_colors();

#endif // DT_GUI_GUIDES_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

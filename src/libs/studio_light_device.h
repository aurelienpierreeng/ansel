/*
    This file is part of the Ansel project.
    Copyright (C) 2026 Guillaume Stutin.

    Ansel is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    Ansel is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Ansel.  If not, see <http://www.gnu.org/licenses/>.
*/

/** A kind of light the Light module drives: the scanlight, studio flashes some day. Each has a
 * page of its own, in a file of its own, and the module shows the page of the one chosen. The
 * device itself, what talks to the hardware, lives in common/ and has no GTK, as
 * common/scanlight.c. Private to the Light module's files. */

#ifndef DT_LIBS_STUDIO_LIGHT_DEVICE_H
#define DT_LIBS_STUDIO_LIGHT_DEVICE_H

#include <gtk/gtk.h>

typedef struct dt_lib_light_device_t
{
  const char *name;   // untranslated, kept in studio_capture/light/device and in presets
  const char *label;  // marked with N_(), translated where it is shown

  /** Build the page into @p page, a vertical box, and return the page's own data. */
  void *(*gui_init)(GtkWidget *page);
  /** The view was entered: the page refreshes what it shows. */
  void (*view_enter)(void *data);
  /** Another kind was chosen: let go of the hardware, as the page's own Disconnect would. */
  void (*release)(void *data);
  /** Let go of the hardware and free @p data. */
  void (*gui_cleanup)(void *data);
  /** The page's settings, for a preset: newly allocated, *@p size bytes. */
  void *(*get_params)(void *data, int *size);
  /** Apply a preset made by get_params(); non-zero when @p params is not one. */
  int (*set_params)(void *data, const void *params, int size);
} dt_lib_light_device_t;

extern const dt_lib_light_device_t dt_lib_light_scanlight;

#endif

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

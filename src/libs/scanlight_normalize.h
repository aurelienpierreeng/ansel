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
*/

/** The normalization of the scanlight: shoot each colour alone with the camera Ansel holds, measure the
 * shots on the camera's focus point, and set the levels and the shutter speed dt_light_balance_next()
 * gives, until they settle. It runs on a thread of its own and has no GTK: the Light module's scanlight
 * page starts it, shows its progress and takes its outcome. It decodes raws, which is imageio's, so it
 * lives with the page rather than in common/. Private to the Light module's files; doc/scanlight.md has
 * the method and its measures. */

#ifndef DT_LIBS_SCANLIGHT_NORMALIZE_H
#define DT_LIBS_SCANLIGHT_NORMALIZE_H

#include "common/light_balance.h"
#include "common/scanlight.h"

#include <glib.h>
#include <stdint.h>

typedef struct dt_scanlight_normalize_t dt_scanlight_normalize_t;

/** How a normalization ended. */
typedef struct dt_scanlight_normalize_result_t
{
  gboolean white;                       // the white LEDs were normalized, not red, green and blue
  gboolean cancelled;
  dt_light_balance_outcome_t outcome;
  dt_light_balance_t settings;          // set on the camera, and for the sliders; white's three times
  double expected;                      // when too dark: the signal reached, as a fraction of the target
  const char *error;                    // translated: why it stopped, the levels then left as they were
  char *item;                           // what it stopped on, or NULL; the caller frees it
} dt_scanlight_normalize_result_t;

/**
 * @brief Start normalizing on @p light, which stays open until it is finished.
 *
 * @param white the white LEDs alone, one shot a round, instead of red, green and blue.
 * @param levels the levels to start from: red, green and blue, or white's three times.
 * @param pre_ms how long a colour is lit before the camera is fired.
 * @param post_ms how long it stays lit after.
 */
dt_scanlight_normalize_t *dt_scanlight_normalize_start(dt_scanlight_t *light, const gboolean white,
                                                       const uint8_t levels[3], const int pre_ms,
                                                       const int post_ms);

/** Ask it to stop: it cancels its shot and sets the shutter speed back. Returns at once. */
void dt_scanlight_normalize_cancel(dt_scanlight_normalize_t *normalize);

/** Whether it is over: finishing it then does not wait. */
gboolean dt_scanlight_normalize_done(dt_scanlight_normalize_t *normalize);

/** The round it is in, from 1, and the channel of the shot it takes. */
void dt_scanlight_normalize_progress(dt_scanlight_normalize_t *normalize, int *round, int *channel);

/** Wait for it to be over, put its outcome in @p result unless NULL, and free @p normalize. */
void dt_scanlight_normalize_finish(dt_scanlight_normalize_t *normalize, dt_scanlight_normalize_result_t *result);

#endif

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

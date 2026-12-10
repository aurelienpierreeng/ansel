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

/** The camera a capture sequence fires, when one is open: a registry of one, kept apart from the
 * device layers so that the light's sequence, built with or without libgphoto2, can ask for a shot
 * without knowing who takes it. The open camera offers itself; a sequence fires it and waits for
 * the shot. A light's normalization also reads where the camera focuses and sets its shutter speed
 * through it, and has its calibration shots written elsewhere than the import's folder. Any thread.
 * See doc/camera-control.md. */

#ifndef DT_COMMON_CAMERA_TRIGGER_H
#define DT_COMMON_CAMERA_TRIGGER_H

#include <glib.h>

/** What the offered camera does, each called on the caller's thread with the owner offered. Only fire
 * is required; a camera without one of the others is treated as one that cannot do it. */
typedef struct dt_camera_trigger_t
{
  /** Fire the camera and wait for its shot. @return TRUE once the shot is in, FALSE when it failed,
   * timed out or the camera closed: the owner has then told the user why. */
  gboolean (*fire)(void *owner);
  /** Write the files the camera adds into @p folder instead of the import's, untold to the library,
   * until called with NULL. */
  void (*redirect)(void *owner, const char *folder);
  /** The focus point set from Ansel, in fractions of the whole frame from its top left corner.
   * @return FALSE when none was. */
  gboolean (*focus_point)(void *owner, double *x, double *y);
  /** The shutter speeds the camera offers, in seconds and ascending, newly allocated (g_free()), and the
   * one set. Speeds that name no duration, Bulb for one, are left out.
   * @return FALSE when it has no shutter speed to set, or it cannot be set from here, its dial deciding. */
  gboolean (*shutter_speeds)(void *owner, double **speeds, int *count, double *current);
  /** Set the shutter speed to @p seconds, one of shutter_speeds(), and wait for the camera to say so.
   * @return FALSE when it did not, within a few seconds. */
  gboolean (*set_shutter_speed)(void *owner, const double seconds);
} dt_camera_trigger_t;

/** @brief Offer @p owner's camera to capture sequences, in place of any other. @p ops is kept, not
 * copied. */
void dt_camera_trigger_offer(const dt_camera_trigger_t *ops, void *owner);

/** @brief Take back @p owner's offer, and return once no call it was asked for is in progress. The
 * owner first makes a shot in progress give up: this waits for it. Nothing if it is not offered. */
void dt_camera_trigger_withdraw(void *owner);

/** @brief Whether a camera is offered. */
gboolean dt_camera_trigger_available(void);

/** @brief Fire the offered camera and wait for its shot. @return FALSE when none is offered, or the
 * shot failed. */
gboolean dt_camera_trigger_fire(void);

/** @brief Write the offered camera's files into @p folder, or back into the import's with NULL.
 * @return FALSE when none is offered, or it cannot. */
gboolean dt_camera_trigger_redirect(const char *folder);

/** @brief The offered camera's focus point set from Ansel. @return FALSE when none is offered, or none
 * was set. */
gboolean dt_camera_trigger_focus_point(double *x, double *y);

/** @brief The offered camera's shutter speeds: see dt_camera_trigger_t.shutter_speeds. */
gboolean dt_camera_trigger_shutter_speeds(double **speeds, int *count, double *current);

/** @brief Set the offered camera's shutter speed: see dt_camera_trigger_t.set_shutter_speed. */
gboolean dt_camera_trigger_set_shutter_speed(const double seconds);

#endif

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

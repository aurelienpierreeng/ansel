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
 * the shot. Any thread. See doc/camera-control.md. */

#ifndef DT_COMMON_CAMERA_TRIGGER_H
#define DT_COMMON_CAMERA_TRIGGER_H

#include <glib.h>

/** Fire the camera and wait for its shot. @return TRUE once the shot is in, FALSE when it failed,
 * timed out or the camera closed: the owner has then told the user why. */
typedef gboolean (*dt_camera_trigger_fire_t)(void *owner);

/** @brief Offer @p owner's camera to capture sequences, in place of any other. */
void dt_camera_trigger_offer(dt_camera_trigger_fire_t fire, void *owner);

/** @brief Take back @p owner's offer, and return once no shot it was asked for is in progress. The
 * owner first makes a shot in progress give up: this waits for it. Nothing if it is not offered. */
void dt_camera_trigger_withdraw(void *owner);

/** @brief Whether a camera is offered. */
gboolean dt_camera_trigger_available(void);

/** @brief Fire the offered camera and wait for its shot. @return FALSE when none is offered, or the
 * shot failed. */
gboolean dt_camera_trigger_fire(void);

#endif

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

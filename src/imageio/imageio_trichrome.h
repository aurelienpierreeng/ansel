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

#ifndef DT_IMAGEIO_IMAGEIO_TRICHROME_H
#define DT_IMAGEIO_IMAGEIO_TRICHROME_H

#include <glib.h>

/**
 * @brief Correct the mix of a red, a green and a blue LED on raws of film shot under them, measured
 * on three calibration raws of the bare lights.
 *
 * @details Each calibration file is a raw of one LED alone, without film, from the camera of the
 * images. Its colour is read from the shot, as the trichrome merge does: the sensor colour that
 * stands out. The mean of each sensor colour under each LED is how much that LED leaks into the
 * two other colours. For each image, that leak is carried through the image's own white balance,
 * input profile and working profile, and inverted: the inverse is written as a new instance of
 * color calibration, named "LED", right after input color profile, in channel mixer mode. An image
 * that already has that instance gets it rewritten. The work runs in a background job; each
 * image is one undo step of a group, and what cannot be done says so in an alert window.
 *
 * Registered at startup as the handler of dt_control_led_correction() (control/jobs/control_jobs.h).
 *
 * @param imgs the images to correct, owned by the call.
 * @param calibration_paths the three calibration files, NULL-terminated, owned by the call.
 */
void dt_imageio_trichrome_led_correction(GList *imgs, gchar **calibration_paths);

#endif // DT_IMAGEIO_IMAGEIO_TRICHROME_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

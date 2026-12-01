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

#ifndef DT_GUI_TRICHROME_H
#define DT_GUI_TRICHROME_H

/** The windows of the tools for film scanned under a red, a green and a blue light, one at a time.
 * Each window only gathers what its job needs; the work itself is the job's, in control/jobs/. */

/** Open the window that merges the selected shots three by three into raws (dt_control_merge_rgb()).
 * It stays above the main window while the user changes the selection, says how many images are
 * selected and how many will be written, and starts the merge on the selection of the moment.
 * Opening it again brings the open one to the front. */
void dt_gui_trichrome_merge_dialog(void);

/** Open the file chooser that takes the three raws of the bare lights, with the preview of the
 * Import dialog, and on Apply corrects the images acted on with them (dt_control_led_correction()).
 * The images are those of the moment the chooser opens; it is modal. */
void dt_gui_trichrome_led_dialog(void);

#endif // DT_GUI_TRICHROME_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

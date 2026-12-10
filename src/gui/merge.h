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

#ifndef DT_GUI_MERGE_H
#define DT_GUI_MERGE_H

/** Open the window that merges the selected images into raws, one way or the other: exposures of
 * one scene into an HDR (dt_control_merge_hdr()), or shots lit by a red, a green and a blue light,
 * three by three (dt_control_merge_rgb()). It can also remove from the library the images a raw was
 * written from, and delete their files, which it asks about first. The window is not modal: the selection can
 * be changed while it is up, and the images merged are those selected when Run is clicked.
 * Calling it again brings the window to the front. */
void dt_gui_merge_dialog(void);

#endif // DT_GUI_MERGE_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

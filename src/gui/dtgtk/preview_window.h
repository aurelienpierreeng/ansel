/*
    This file is part of the Ansel project.
    Copyright (C) 2025 Aurélien PIERRE.
    Copyright (C) 2026 Roland Sahli.
    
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

#ifndef DT_GUI_DTGTK_PREVIEW_WINDOW_H
#define DT_GUI_DTGTK_PREVIEW_WINDOW_H

#include <stdint.h>

/**
 * @brief Open a preview window for an image.
 * @param imgid Database ID of the image to preview.
 */
void dt_preview_window_spawn(const int32_t imgid);

#endif // DT_GUI_DTGTK_PREVIEW_WINDOW_H

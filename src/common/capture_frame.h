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

/** The frames a light's sequence shoots, one shot per colour, followed from the camera to the
 * library so that their shots are merged once all are in. The sequence opens a frame; the camera
 * says each file it writes while the frame is open; the folder survey says what each file became in
 * the library. A frame whose raws are all in the library goes to the merge handler, which the GUI
 * installs: this layer starts no job. A registry of the process, any thread.
 * See doc/studio-capture.md. */

#ifndef DT_COMMON_CAPTURE_FRAME_H
#define DT_COMMON_CAPTURE_FRAME_H

#include <glib.h>
#include <stdint.h>

/** Merge the shots @p imgs, in the order they were shot, owned by the call. @p first_source is
 * the file the camera wrote for the first one, which the merged raw is named after. Called on the
 * thread that imported the last of them, with the registry locked: it only starts a job. */
typedef void (*dt_capture_frame_merge_t)(GList *imgs, const char *first_source);

/** @brief Install the handler of the frames whose shots are all in. NULL removes it: once this
 * returns, it is not called any more. Frames that complete without a handler are dropped. */
void dt_capture_frame_set_merge_handler(dt_capture_frame_merge_t handler);

/** @brief Open a frame of @p shots shots, of which the first @p merged raws are merged. The
 * files the camera writes from now on, until the next frame opens, are this frame's. */
void dt_capture_frame_begin(const int shots, const int merged);

/** @brief The sequence of the open frame ended with @p taken shots: fewer than it planned drop the
 * frame. Its files may still arrive after this. */
void dt_capture_frame_end(const int taken);

/** @brief The camera wrote @p path. A raw is the open frame's; any other file is not counted. */
void dt_capture_frame_file(const char *path);

/** @brief The file @p source was imported as @p imgid, or failed to be when @p imgid is not
 * positive: that drops its frame. */
void dt_capture_frame_imported(const char *source, const int32_t imgid);

#endif

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

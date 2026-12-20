/*
    This file is part of the Ansel project.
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

/**
 * @file flatfield.h
 * @brief What the two halves of the flat field module share: its params, and the three functions both
 * call. flatfield.c is the operator half, flatfield_gui.c the panel; the module is linked into
 * lib_ansel, so these names are global and carry the module's prefix.
 */

#ifndef DT_IOP_FLATFIELD_H
#define DT_IOP_FLATFIELD_H

#include "common/file_reference.h" // dt_file_reference_status_t

#include <glib.h>
#include <stdint.h>

struct dt_image_t;

#define DT_IOP_FLATFIELD_MAX_PATH 1024

/**
 * A file the user chose, kept so that it is found again once its tree moved, to another disk or to
 * another computer: see common/file_reference.h. No padding: params are compared and hashed as bytes.
 */
typedef struct dt_iop_flatfield_file_t
{
  uint32_t size;                            // in bytes, UINT32_MAX for 4 GiB and above
  uint8_t sha256[32];                       // of its content; zero when it could not be read
  char path[DT_IOP_FLATFIELD_MAX_PATH];     // absolute, as chosen; empty when there is no file
  char relative[DT_IOP_FLATFIELD_MAX_PATH]; // from the image's folder, '/'-separated; empty when none
} dt_iop_flatfield_file_t;

typedef struct dt_iop_flatfield_params_t
{
  dt_iop_flatfield_file_t flat; // the reference raw; none disables the module
  dt_iop_flatfield_file_t dark; // an optional raw shot without light
  float radius;   // $MIN: 0.0 $MAX: 512.0 $DEFAULT: 32.0 $DESCRIPTION: "smoothing"
  gboolean color; // $DEFAULT: TRUE $DESCRIPTION: "correct color"
  float strength; // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 1.0 $DESCRIPTION: "strength"
} dt_iop_flatfield_params_t;

/**
 * @brief Write into @p out where @p file is now, for an image in @p folder -- or where it was chosen
 * when it is not found, for the window that says so to name it. @p others is as for
 * dt_file_reference_find(), and so is what this returns.
 */
dt_file_reference_status_t dt_iop_flatfield_locate(const dt_iop_flatfield_file_t *const file,
                                                   const char *const folder, char *const out, GList **others);

/** @brief Whether the module can correct @p img: the division needs a sensor mosaic, and an already
 * demosaiced raw has no CFA left to correct per colour. */
gboolean dt_iop_flatfield_supported(const struct dt_image_t *img);

/** @brief Take back every line the `Module failed` window holds for the reference file at @p path on
 * the image at @p image: the panel calls it when that file is replaced. */
void dt_iop_flatfield_withdraw_failures(const char *const path, const char *const image);

#endif /* DT_IOP_FLATFIELD_H */

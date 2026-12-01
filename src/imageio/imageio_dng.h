/*
    This file is part of darktable,
    Copyright (C) 2011 Henrik Andersson.
    Copyright (C) 2011, 2013, 2016 johannes hanika.
    Copyright (C) 2011 Karl Mikaelsson.
    Copyright (C) 2011, 2014-2017 Tobias Ellinghaus.
    Copyright (C) 2012 Richard Wonka.
    Copyright (C) 2014, 2016 Roman Lebedev.
    Copyright (C) 2019 Andreas Schneider.
    Copyright (C) 2019 Hanno Schwalm.
    Copyright (C) 2020 Heiko Bauke.
    Copyright (C) 2020 parafin.
    Copyright (C) 2020-2022 Pascal Obry.
    Copyright (C) 2021 Cobert0.
    Copyright (C) 2021 Hubert Kowalski.
    Copyright (C) 2021-2022 Miloš Komarčević.
    Copyright (C) 2021 Ralf Brown.
    Copyright (C) 2022 Martin Bařinka.
    Copyright (C) 2026 Guillaume Stutin.
    
    darktable is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.
    
    darktable is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.
    
    You should have received a copy of the GNU General Public License
    along with darktable.  If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef DT_IMAGEIO_IMAGEIO_DNG_H
#define DT_IMAGEIO_IMAGEIO_DNG_H

#include <stdint.h>

#include "system/simd.h" // dt_aligned_pixel_t

/**
 * @brief Write a mosaic of float samples as an uncompressed DNG, then the Exif blob @p exif into it.
 *
 * The header is written in the machine's byte order, the order the samples are written in. The samples are
 * expected normalised: @p whitelevel is written rounded to an integer, as the DNG spec has it.
 *
 * @param filename the file to write, replaced if it exists.
 * @param pixel @p wd x @p ht samples, one per photosite.
 * @param exif an Exif blob from dt_exif_read_blob() in DNG mode, or NULL for none.
 * @param filter the Bayer pattern in dcraw's form, or 9 for X-Trans, then given by @p xtrans.
 * @param wb_coeffs the white balance, written as AsShotNeutral.
 * @param adobe_XYZ_to_CAM the colour matrix, written as ColorMatrix1; a NaN first element writes XYZ to sRGB.
 * @return 0 once the file is written, 1 if it could not be opened or written whole.
 */
int dt_imageio_write_dng(const char *filename, const float *const pixel, const int wd, const int ht, void *exif,
                          const int exif_len, const uint32_t filter, const uint8_t xtrans[6][6],
                          const float whitelevel, const dt_aligned_pixel_t wb_coeffs,
                          const float adobe_XYZ_to_CAM[4][3]);

#endif // DT_IMAGEIO_IMAGEIO_DNG_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

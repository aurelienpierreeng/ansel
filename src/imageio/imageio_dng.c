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

#include "imageio/imageio_dng.h"

#include "colorprofiles/colorspaces.h" // mat3inv
#include "develop/imageop_math.h"      // FC
#include "imageio/imageio_core.h"      // ADOBE_COEFF_FACTOR
#include "imageio/imageio_jpeg.h"
#include "metadata/exif.h"
#include "system/mem_alloc.h"
#include "system/macros.h"

#include <glib/gstdio.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* TIFF field types of the entries written here. */
#define DNG_BYTE 1
#define DNG_SHORT 3
#define DNG_LONG 4
#define DNG_RATIONAL 5
#define DNG_SRATIONAL 10

// The header is written in the machine's byte order, and says so in its first two bytes: the pixels follow it
// as fwrite() gives them, in that same order, and rawspeed reads 32-bit float samples in the machine's order
// whatever the header names. A header naming another order than its pixels is read wrong by every reader
// that follows the header.
static inline void _write_u16(uint8_t *buf, int adr, uint16_t val)
{
  memcpy(buf + adr, &val, sizeof(val));
}

static inline void _write_u32(uint8_t *buf, int adr, uint32_t val)
{
  memcpy(buf + adr, &val, sizeof(val));
}

// Writes the tag, type and count of an IFD entry and returns its 4-byte value field, to be filled by the caller.
static uint8_t *_make_entry(uint16_t tag, uint16_t type, uint32_t lng, uint8_t *b, uint8_t *cnt)
{
  _write_u16(b, 0, tag);
  _write_u16(b, 2, type);
  _write_u32(b, 4, lng);
  *cnt = *cnt + 1;
  return b + 8;
}

// An entry whose value field holds one 32-bit value: a LONG, or the offset of values that do not fit in it.
static uint8_t *_make_tag(uint16_t tag, uint16_t type, uint32_t lng, uint32_t fld, uint8_t *b, uint8_t *cnt)
{
  uint8_t *value = _make_entry(tag, type, lng, b, cnt);
  _write_u32(value, 0, fld);
  return value + 4;
}

// An entry of one or two SHORT values, held from the start of its value field.
static uint8_t *_make_short_tag(uint16_t tag, uint32_t lng, uint16_t v0, uint16_t v1, uint8_t *b, uint8_t *cnt)
{
  uint8_t *value = _make_entry(tag, DNG_SHORT, lng, b, cnt);
  _write_u16(value, 0, v0);
  _write_u16(value, 2, v1);
  return value + 4;
}

// An entry of four BYTE values, held in the file in the order given, whatever the byte order.
static uint8_t *_make_byte_tag(uint16_t tag, const uint8_t bytes[4], uint8_t *b, uint8_t *cnt)
{
  uint8_t *value = _make_entry(tag, DNG_BYTE, 4, b, cnt);
  memcpy(value, bytes, 4);
  return value + 4;
}

/* The 584 bytes before the pixels: the TIFF header at 0, the IFD at 10, the X-Trans pattern at 400, the
 * colour matrix at 480, the white balance at 556. The Exif of the source is added afterwards by Exiv2,
 * which rewrites the IFD and keeps the byte order. */
static void _write_tiff_header(FILE *fp, uint32_t xs, uint32_t ys, uint32_t filter, const uint8_t xtrans[6][6],
                               const float whitelevel, const dt_aligned_pixel_t wb_coeffs,
                               const float adobe_XYZ_to_CAM[4][3])
{
  const uint32_t channels = 1;
  uint8_t *b;
  uint8_t buf[1024];
  uint8_t cnt = 0;

  // this matrix is generic for XYZ->sRGB / D65
  int m[9] = { 3240454, -1537138, -498531, -969266, 1876010, 41556, 55643, -204025, 1057225 };
  int den = 1000000;

  memset(buf, 0, sizeof(buf));
  /* TIFF file header: II for little-endian, MM for big-endian, then 42 and the offset of the first IFD.  */
  buf[0] = buf[1] = (G_BYTE_ORDER == G_LITTLE_ENDIAN) ? 'I' : 'M';
  _write_u16(buf, 2, 42);
  _write_u32(buf, 4, 10);

  b = buf + 12;
  b = _make_tag(254, DNG_LONG, 1, 0, b, &cnt);                     /* New subfile type.  */
  b = _make_short_tag(256, 1, xs, 0, b, &cnt);                     /* Image width.  */
  b = _make_short_tag(257, 1, ys, 0, b, &cnt);                     /* Image length.  */
  b = _make_short_tag(258, 1, 32, 0, b, &cnt);                     /* Bits per sample: 32-bit float.  */
  b = _make_short_tag(259, 1, 1, 0, b, &cnt);                      /* Compression: none.  */
  b = _make_short_tag(262, 1, 32803, 0, b, &cnt);                  /* Photo interp.: CFA.  */
  b = _make_tag(273, DNG_LONG, 1, 584, b, &cnt);                   /* Strip offset.  */
  b = _make_short_tag(274, 1, 1, 0, b, &cnt);                      /* Orientation. */
  b = _make_short_tag(277, 1, channels, 0, b, &cnt);               /* Samples per pixel.  */
  b = _make_short_tag(278, 1, ys, 0, b, &cnt);                     /* Rows per strip.  */
  b = _make_tag(279, DNG_LONG, 1, ys * xs * channels * 4, b, &cnt); /* Strip byte count: 32 bits/sample.  */
  b = _make_short_tag(284, 1, 1, 0, b, &cnt);                      /* Planar configuration.  */
  b = _make_short_tag(339, 1, 3, 0, b, &cnt);                      /* SampleFormat: IEEE floating point.  */

  if(filter == 9u) // xtrans
    b = _make_short_tag(33421, 2, 6, 6, b, &cnt); /* CFAREPEATEDPATTERNDIM */
  else
    b = _make_short_tag(33421, 2, 2, 2, b, &cnt); /* CFAREPEATEDPATTERNDIM */

  static const uint8_t rggb[4] = { 0, 1, 1, 2 };
  static const uint8_t gbrg[4] = { 1, 2, 0, 1 };
  static const uint8_t grbg[4] = { 1, 0, 2, 1 };
  static const uint8_t bggr[4] = { 2, 1, 1, 0 };
  const uint8_t *cfapattern = bggr; // case 0x16161616
  switch(filter)
  {
    case 0x94949494:
      cfapattern = rggb;
      break;
    case 0x49494949:
      cfapattern = gbrg;
      break;
    case 0x61616161:
      cfapattern = grbg;
      break;
    default:
      break;
  }
  if(filter == 9u) // xtrans
    b = _make_tag(33422, DNG_BYTE, 36, 400, b, &cnt); /* CFAPATTERN */
  else // bayer
    b = _make_byte_tag(33422, cfapattern, b, &cnt); /* CFAPATTERN */

  static const uint8_t dng_version[4] = { 1, 2, 0, 0 };
  static const uint8_t dng_backward_version[4] = { 1, 1, 0, 0 };
  b = _make_byte_tag(50706, dng_version, b, &cnt);
  b = _make_byte_tag(50707, dng_backward_version, b, &cnt);
  // WhiteLevel is an integer in the DNG spec, even over float samples, which readers divide by it: 1 for
  // samples already normalised. Ansel still reads 0x3F800000, the bits of 1.0f, as 1 in the DNGs it wrote so.
  b = _make_tag(50717, DNG_LONG, 1, (uint32_t)roundf(whitelevel), b, &cnt); // WhiteLevel
  b = _make_tag(50721, DNG_SRATIONAL, 9, 480, b, &cnt); // ColorMatrix1 (XYZ->native cam)
  b = _make_tag(50728, DNG_RATIONAL, 3, 556, b, &cnt);  // AsShotNeutral
  b = _make_short_tag(50778, 1, 21, 0, b, &cnt);        // CalibrationIlluminant1: D65

  b = _make_tag(0, 0, 0, 0, b, &cnt); /* Next IFD.  */
  _write_u16(buf, 10, cnt - 1);      // number of directory entries of this ifd, the next-IFD word excluded

  // the X-Trans pattern is an array of bytes, which the byte order does not touch
  memcpy(buf + 400, xtrans, sizeof(uint8_t) * 36);

  // ColorMatrix1 try to get camera matrix else m[k] like before
  if(!isnan(adobe_XYZ_to_CAM[0][0]))
  {
    for(int k = 0; k < 3; k++)
      for(int i = 0; i < 3; i++)
        m[k * 3 + i] = roundf(adobe_XYZ_to_CAM[k][i] * ADOBE_COEFF_FACTOR);
    den = ADOBE_COEFF_FACTOR;
  }

  for(int k = 0; k < 9; k++)
  {
    _write_u32(buf, 480 + k * 8, (uint32_t)m[k]);
    _write_u32(buf, 484 + k * 8, den);
  }

  // TAG AsShotNeutral: for rawspeed Dngdecoder camera white balance
  den = 1000000;
  for(int k = 0; k < 3; k++)
  {
    const float coeff = roundf(((float)den * wb_coeffs[1]) / wb_coeffs[k]);
    _write_u32(buf, 556 + k * 8, (uint32_t)coeff);
    _write_u32(buf, 560 + k * 8, den);
  }

  const int written = fwrite(buf, 1, 584, fp);
  if(written != 584) fprintf(stderr, "[dng_write_header] failed to write image header!\n");
}

/* The long edge of the embedded preview, at most: what the import window and the lighttable show before
 * the raw is developed, not an image to look at closely. */
#define DNG_PREVIEW_SIZE 1024

/**
 * @brief Encode a JPEG preview of the mosaic @p pixel, as a camera embeds one in its raws.
 *
 * Each pixel of the preview averages the photosites of each colour over a square of whole periods of the
 * pattern, so nothing is demosaiced. It then goes through the white balance and the colour matrix the DNG
 * declares, as a DNG reader does, to sRGB: the preview shows what a reader of the file sees. A fourth
 * colour of the pattern is read as green.
 *
 * @param len receives the length of the JPEG, when there is one.
 * @return the JPEG, to free with dt_free(); NULL if the matrix is singular or memory ran short.
 */
static uint8_t *_preview_jpeg(const float *const pixel, const int wd, const int ht, const uint32_t filter,
                              const uint8_t xtrans[6][6], const dt_aligned_pixel_t wb_coeffs,
                              const float adobe_XYZ_to_CAM[4][3], size_t *len)
{
  // Camera to sRGB, as dcraw builds it: ColorMatrix1 times sRGB to XYZ (D65, the illuminant the header
  // declares), each row scaled to sum to 1 so that the white balance's neutral comes out white, inverted.
  // dt_colorspaces_conversion_matrices_rgb() scales the fourth row too, which a 3-colour sensor leaves at
  // zero: its inverse is then NaN. Without a matrix, the header declares the camera channels as sRGB.
  float rgb_cam[9] = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };
  if(!isnan(adobe_XYZ_to_CAM[0][0]))
  {
    static const float srgb_to_xyz[3][3] = { { 0.4124564f, 0.3575761f, 0.1804375f },
                                             { 0.2126729f, 0.7151522f, 0.0721750f },
                                             { 0.0193339f, 0.1191920f, 0.9503041f } };
    float cam_rgb[9] = { 0.0f };
    for(int i = 0; i < 3; i++)
    {
      float sum = 0.0f;
      for(int j = 0; j < 3; j++)
      {
        for(int k = 0; k < 3; k++) cam_rgb[3 * i + j] += adobe_XYZ_to_CAM[i][k] * srgb_to_xyz[k][j];
        sum += cam_rgb[3 * i + j];
      }
      for(int j = 0; j < 3; j++) cam_rgb[3 * i + j] /= sum;
    }
    if(mat3inv(rgb_cam, cam_rgb)) return NULL;
  }

  // the side of the square averaged into one preview pixel: the fewest whole periods that fit the size
  const int period = (filter == 9u) ? 6 : 2;
  const int step = period * MAX(1, (MAX(wd, ht) + period * DNG_PREVIEW_SIZE - 1) / (period * DNG_PREVIEW_SIZE));
  const int pw = wd / step;
  const int ph = ht / step;

  uint8_t *rgba = dt_alloc_align((size_t)pw * ph * 4);
  if(IS_NULL_PTR(rgba)) return NULL;

  __OMP_PARALLEL_FOR__()
  for(int py = 0; py < ph; py++)
    for(int px = 0; px < pw; px++)
    {
      // the mean of each colour over the square; whole periods hold every colour
      double sum[3] = { 0.0, 0.0, 0.0 };
      int count[3] = { 0, 0, 0 };
      for(int y = py * step; y < (py + 1) * step; y++)
        for(int x = px * step; x < (px + 1) * step; x++)
        {
          const int c = (filter == 9u) ? xtrans[y % 6][x % 6] : FC(y, x, filter);
          const int channel = (c == 3) ? 1 : c;
          sum[channel] += pixel[(size_t)y * wd + x];
          count[channel]++;
        }

      // the multipliers of the white balance, which the header writes as AsShotNeutral = 1 / multiplier
      float cam[3];
      for(int c = 0; c < 3; c++) cam[c] = (float)(sum[c] / count[c]) * wb_coeffs[c] / wb_coeffs[1];

      uint8_t *out = rgba + ((size_t)py * pw + px) * 4;
      for(int i = 0; i < 3; i++)
      {
        const float v = CLAMPF(rgb_cam[3 * i] * cam[0] + rgb_cam[3 * i + 1] * cam[1] + rgb_cam[3 * i + 2] * cam[2],
                               0.0f, 1.0f);
        const float encoded = (v <= 0.0031308f) ? 12.92f * v : 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
        out[i] = (uint8_t)roundf(encoded * 255.0f);
      }
      out[3] = 255;
    }

  uint8_t *jpeg = dt_imageio_jpeg_compress(rgba, pw, ph, 90, len);
  dt_free_align(rgba);
  return jpeg;
}

int dt_imageio_write_dng(const char *filename, const float *const pixel, const int wd, const int ht, void *exif,
                          const int exif_len, const uint32_t filter, const uint8_t xtrans[6][6],
                          const float whitelevel, const dt_aligned_pixel_t wb_coeffs,
                          const float adobe_XYZ_to_CAM[4][3])
{
  FILE *f = g_fopen(filename, "wb");
  if(IS_NULL_PTR(f)) return 1;

  _write_tiff_header(f, wd, ht, filter, xtrans, whitelevel, wb_coeffs, adobe_XYZ_to_CAM);
  const size_t samples = (size_t)wd * ht;
  // a full disk may only show when the stream is flushed, and ferror() also holds what the header met
  gboolean failed = fwrite(pixel, sizeof(float), samples, f) != samples || ferror(f);
  if(fclose(f)) failed = TRUE;
  if(failed)
  {
    fprintf(stderr, "[dng_write] Error writing image data to %s\n", filename);
    return 1;
  }

  // The source's Exif brings no usable preview (dt_exif_write_blob() removes its thumbnail, and a makernote's
  // points into the source file): the mosaic gets one of its own, or the import window and the lighttable
  // have nothing to show until the raw is developed.
  size_t preview_len = 0;
  uint8_t *preview = _preview_jpeg(pixel, wd, ht, filter, xtrans, wb_coeffs, adobe_XYZ_to_CAM, &preview_len);
  if(!IS_NULL_PTR(exif) || !IS_NULL_PTR(preview))
    dt_exif_write_blob(exif, exif_len, filename, 0, preview, preview_len);
  dt_free(preview);
  return 0;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

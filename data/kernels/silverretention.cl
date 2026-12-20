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

#include "common.h"

// Width, in EV, of the toe that rounds the start of the silver at the reference: SILVER_TOE in
// silverretention.c
#define SILVER_TOE 1.0f

// Silver of one layer, in EV of light: _layer_silver() in silverretention.c. orientation is +1 on
// the interpositive (density below white), -1 on the negative (density above its base); a shoulder
// of 0 means none.
// log2/exp2/tanh rather than native_*: the native ones are whatever the driver makes of them.
static inline float
_layer_silver(const float value, const float reference, const float shoulder, const float orientation)
{
  const float depth = orientation * log2(reference / fmax(value, 2.3283064365386963e-10f)); // 2^-32
  const float toe = 0.5f * (depth + sqrt(depth * depth + SILVER_TOE * SILVER_TOE));
  return (shoulder > 0.0f) ? shoulder * tanh(toe / shoulder) : toe;
}

kernel void
silverretention_silver(read_only image2d_t in, write_only image2d_t silver, const int width, const int height,
                       const float reference, const float shoulder, const float amount, const float orientation,
                       const float4 flash)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;

  const float4 pix = read_imagef(in, sampleri, (int2)(x, y)) + flash;
  const float s = amount * (_layer_silver(pix.x, reference, shoulder, orientation)
                            + _layer_silver(pix.y, reference, shoulder, orientation)
                            + _layer_silver(pix.z, reference, shoulder, orientation));
  write_imagef(silver, (int2)(x, y), (float4)(s, 0.0f, 0.0f, 0.0f));
}

kernel void
silverretention_apply(read_only image2d_t in, read_only image2d_t silver, read_only image2d_t blurred,
                      write_only image2d_t out, const int width, const int height, const float4 luminance,
                      const float4 flash, const float edge, const float hold, const float desaturation,
                      const float polarity, const float4 printer)
{
  const int x = get_global_id(0);
  const int y = get_global_id(1);
  if(x >= width || y >= height) return;

  // flash.w is 0: the alpha passes through
  const float4 rgb = read_imagef(in, sampleri, (int2)(x, y)) + flash;
  const float s = read_imagef(silver, sampleri, (int2)(x, y)).x;
  const float b = read_imagef(blurred, sampleri, (int2)(x, y)).x;

  const float density = fmax(s + edge * (s - b), 0.0f);
  const float gain = exp2(polarity * (density - hold));
  const float chroma = 1.0f - desaturation * (1.0f - exp2(-density));
  const float Y = rgb.x * luminance.x + rgb.y * luminance.y + rgb.z * luminance.z;

  // printer: the three printer lights of _print_timing() in silverretention.c, 1 in w
  float4 o = gain * printer * ((float4)Y + chroma * (rgb - (float4)Y));
  o.w = rgb.w;
  write_imagef(out, (int2)(x, y), o);
}

/*
    This file is part of darktable,
    Copyright (C) 2020 Aurélien PIERRE.
    Copyright (C) 2023 Luca Zulberti.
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

#include "common.h"

// The film transmittance read at least, -32 EV, and the darkest neutral a print is computed for, 2^-24: 7.2 D,
// past any paper's D max. As in negadoctor.c.
#define THRESHOLD 2.3283064365386963e-10f
#define PAPER_FLOOR 5.9604645e-8f
// Split-grade, how precisely the shift is solved: 2^-20 of the gap between the emulsions' own
#define SPLIT_STEPS 20

// The paper's curve, three normal CDFs of its log exposure
static inline float
paper_curve(const float x, const float4 amplitude, const float4 center, const float4 scale)
{
  return amplitude.x * (0.5f + 0.5f * erf((x - center.x) * scale.x))
         + amplitude.y * (0.5f + 0.5f * erf((x - center.y) * scale.y))
         + amplitude.z * (0.5f + 0.5f * erf((x - center.z) * scale.z));
}

// Split-grade: the density the soft and the hard emulsion print together, log10 of the factors on their light
// ls and lh. On a paper each is the paper at its own contrast and exposure; without one, the light's density at
// its own grade. On a MULTIGRADE paper, paper 2, ls and lh are the green and the blue light, which each of its
// three emulsions takes in its own proportions, emulsion0's share of green: emulsion1 is then the contrast,
// exposure and scale of its log exposure.
static inline float
emulsions(const int paper, const float v, const float ls, const float lh, const float4 emulsion0,
          const float4 emulsion1, const float4 amplitude, const float4 center, const float4 scale,
          const float exposure, const float black)
{
  if(paper == 2)
  {
    const float x = emulsion1.x * v + emulsion1.y;
    const float green = native_exp10(ls);
    const float blue = native_exp10(lh);
    const float4 share = (float4)(emulsion0.x, emulsion0.y, emulsion0.z, 0.0f);
    const float4 light = native_log10(share * green + ((float4)1.0f - share) * blue);
    const float4 e = x + emulsion1.z * light;
    return amplitude.x * (0.5f + 0.5f * erf((e.x - center.x) * scale.x))
           + amplitude.y * (0.5f + 0.5f * erf((e.y - center.y) * scale.y))
           + amplitude.z * (0.5f + 0.5f * erf((e.z - center.z) * scale.z));
  }
  if(paper)
    return paper_curve(emulsion0.x * v + emulsion0.y + emulsion0.z * ls, amplitude, center, scale)
           + paper_curve(emulsion1.x * v + emulsion1.y + emulsion1.z * lh, amplitude, center, scale);
  return -emulsion0.x * native_log10(fmax(-(exposure * native_exp10(v + ls + emulsion0.y) + black), PAPER_FLOOR))
         - emulsion1.x * native_log10(fmax(-(exposure * native_exp10(v + lh + emulsion1.y) + black), PAPER_FLOOR));
}

// The shift of the log light that prints, at the print's grade, what the two emulsions print with their own
// light: between theirs, by bisection, as process() solves it
static inline float
split_shift(const int paper, const float v, const float ls, const float lh, const float4 emulsion0,
            const float4 emulsion1, const float4 amplitude, const float4 center, const float4 scale,
            const float exposure, const float black)
{
  if(ls == lh) return ls;
  float low = fmin(ls, lh);
  float high = fmax(ls, lh);
  const float target = emulsions(paper, v, ls, lh, emulsion0, emulsion1, amplitude, center, scale, exposure, black);
  const int rises = emulsion0.w > 0.0f;
  for(int k = 0; k < SPLIT_STEPS; k++)
  {
    const float mid = 0.5f * (low + high);
    const float density
        = emulsions(paper, v, mid, mid, emulsion0, emulsion1, amplitude, center, scale, exposure, black);
    if((density < target) == rises)
      low = mid;
    else
      high = mid;
  }
  return 0.5f * (low + high);
}


kernel void
negadoctor (read_only image2d_t in, write_only image2d_t out, int width, int height,
            const float4 Dmin, const float4 wb_high, const float4 offset,
            const float exposure, const float black, const float gamma, const float soft_clip, const float soft_clip_comp,
            const float4 luminance, const float color_gamma, const int paper,
            const float4 paper_density0, const float4 paper_density1, const float4 paper_density2,
            const float4 to_work0, const float4 to_work1, const float4 to_work2,
            const float4 paper_amplitude, const float4 paper_center, const float4 paper_scale,
            const float paper_contrast, const float paper_exposure, const float paper_saturation,
            const float paper_black, const int dyes,
            const float4 print_density0, const float4 print_density1, const float4 print_density2,
            read_only image2d_t dodge, const int dodged, const float dodge_scale,
            read_only image2d_t dodge_hard, const float4 emulsion0, const float4 emulsion1, const float shift_scale,
            const float input_power, const float input_gain)
{
  const unsigned int x = get_global_id(0);
  const unsigned int y = get_global_id(1);

  if(x >= width || y >= height) return;

  float4 i = read_imagef(in, sampleri, (int2)(x, y));
  float4 o;

  // Convert transmission to density using Dmin as a fulcrum. A digital image is the scan of its virtual negative,
  // gain · input^power.
  const float4 clamped = fmax(i, (float4)THRESHOLD);
  const float4 scan = (input_power == 1.0f) ? clamped : input_gain * pow(clamped, (float4)input_power);
  o = -native_log10(Dmin / scan);

  // Correct density in log space
  o = wb_high * o + offset;

  // Dodge and burn: log10 of the factor on the light each layer gets here, the soft emulsion's when a shape of
  // its own grade lights the hard one apart
  float4 shift = dodged ? shift_scale * read_imagef(dodge, sampleri, (int2)(x, y)) : (float4)0.0f;
  const float4 hard = (dodged == 2) ? shift_scale * read_imagef(dodge_hard, sampleri, (int2)(x, y)) : shift;

  if(paper)
  {
    // A slide's scan to the paper's layers, then each layer through the paper's curve, three normal CDFs of its
    // log exposure
    const float4 layer = (float4)(dot(print_density0.xyz, o.xyz), dot(print_density1.xyz, o.xyz),
                                  dot(print_density2.xyz, o.xyz), 0.0f);
    if(dodged == 2)
      shift = (float4)(split_shift(paper, layer.x, shift.x, hard.x, emulsion0, emulsion1, paper_amplitude, paper_center,
                                   paper_scale, exposure, black),
                       split_shift(paper, layer.y, shift.y, hard.y, emulsion0, emulsion1, paper_amplitude, paper_center,
                                   paper_scale, exposure, black),
                       split_shift(paper, layer.z, shift.z, hard.z, emulsion0, emulsion1, paper_amplitude, paper_center,
                                   paper_scale, exposure, black),
                       0.0f);
    const float4 e = paper_contrast * layer + paper_exposure + dodge_scale * shift;
    float4 D = paper_amplitude.x * (0.5f + 0.5f * erf((e - paper_center.x) * paper_scale.x))
               + paper_amplitude.y * (0.5f + 0.5f * erf((e - paper_center.y) * paper_scale.y))
               + paper_amplitude.z * (0.5f + 0.5f * erf((e - paper_center.z) * paper_scale.z));

    // The saturation on the channels' densities about the neutral's
    if(paper_saturation != 1.0f)
    {
      const float grey = dot(luminance.xyz, native_exp10(-D.xyz));
      const float neutral = -native_log10(fmax(grey, PAPER_FLOOR));
      D = neutral + paper_saturation * (D - neutral);
    }

    // The paper's dyes, 10^-(M . D), then the veil
    const float4 dye = (float4)(dot(paper_density0.xyz, D.xyz), dot(paper_density1.xyz, D.xyz),
                                dot(paper_density2.xyz, D.xyz), 0.0f);
    o = fmax((native_exp10(-dye) + paper_black) / (1.0f + paper_black), (float4)0.0f);
  }
  else
  {
    // split-grade gives the light of the print's grade here
    if(dodged == 2)
      shift = (float4)(split_shift(0, o.x, shift.x, hard.x, emulsion0, emulsion1, paper_amplitude, paper_center,
                                   paper_scale, exposure, black),
                       split_shift(0, o.y, shift.y, hard.y, emulsion0, emulsion1, paper_amplitude, paper_center,
                                   paper_scale, exposure, black),
                       split_shift(0, o.z, shift.z, hard.z, emulsion0, emulsion1, paper_amplitude, paper_center,
                                   paper_scale, exposure, black),
                       0.0f);

    // Print density on paper : ((1 - 10^corrected_de + black) * exposure)^gamma rewritten for FMA
    o = fmax(-((float4)exposure * native_exp10(o + shift) + (float4)black), (float4)0.0f);

    // The paper grade raises the luminance of the print to its power, and the ratios of the channels to the
    // luminance to color_gamma: at color_gamma = gamma this is each channel raised to gamma.
    if(color_gamma != gamma)
    {
      const float grey = luminance.x * o.x + luminance.y * o.y + luminance.z * o.z;
      o = (grey > 0.0f) ? native_powr(grey, gamma) * ((color_gamma > 0.0f) ? native_powr(o / grey, color_gamma) : (float4)1.0f)
                        : (float4)0.0f;
    }
    else
      o = native_powr(o, gamma); // note : this is always > 0

    // The paper's dyes alone, 10^-(M . D) on the print's channel densities, before the gloss, which is the
    // surface's
    if(dyes)
    {
      const float4 D = -native_log10(fmax(o, (float4)PAPER_FLOOR));
      const float4 dye = (float4)(dot(paper_density0.xyz, D.xyz), dot(paper_density1.xyz, D.xyz),
                                  dot(paper_density2.xyz, D.xyz), 0.0f);
      o = native_exp10(-dye);
    }
  }

  // Compress highlights and clip negatives. from https://lists.gnu.org/archive/html/openexr-devel/2005-03/msg00009.html
  // A paper's curve has its own toe, which takes the highlights to its white: no gloss.
  if(!paper)
    o = (o > (float4)soft_clip) ? soft_clip + ((float4)1.0f - native_exp(-(o - (float4)soft_clip) / (float4)soft_clip_comp)) * (float4)soft_clip_comp
                                : o;

  // the paper's Rec. 2020 to the working RGB
  if(paper || dyes) o = (float4)(dot(to_work0.xyz, o.xyz), dot(to_work1.xyz, o.xyz), dot(to_work2.xyz, o.xyz), o.w);

  // Copy alpha
  o.w = i.w;

  write_imagef(out, (int2)(x, y), o);
}

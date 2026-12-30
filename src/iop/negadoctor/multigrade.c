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

#include "iop/negadoctor/multigrade.h"

#include <glib.h>
#include <math.h>

#define MULTIGRADE_FILTERS 8

// One paper: the three emulsions' amplitudes over the base and green sensitivities, the blue one's being 1; the
// center and 1 / (sigma sqrt 2) of their common curve, its log exposure counted from the one at which filter 2
// prints the mid grey; and the blue and green light of filters 000, 00, 0, 1, 2, 3, 4 and 5.
typedef struct dt_negadoctor_multigrade_paper_t
{
  float amplitude[3];
  float green[3];
  float center;
  float scale;
  float blue_light[MULTIGRADE_FILTERS];
  float green_light[MULTIGRADE_FILTERS];
} dt_negadoctor_multigrade_paper_t;

// Fitted by tools/derive_negadoctor_multigrade.py to Ilford's curves, filters 00 to 5: MULTIGRADE FB CLASSIC's
// (data sheet of October 2013, its chart's vector paths) within 0.024 D rms, 0.079 D at most, on filter 00's
// shoulder; the new MULTIGRADE RC DELUXE's (data sheet of October 2020, read from its chart's pixels) within
// 0.019 D rms, 0.11 D at most, on filter 3's toe. Their log exposure ranges, filters 00 to 5: FB Classic 1.69,
// 1.38, 1.10, 0.90, 0.75, 0.59, 0.57, where Ilford gives ISO R 170, 140, 110, 95, 80, 60, 50; RC Deluxe 1.45,
// 1.27, 1.01, 0.81, 0.72, 0.59, 0.52, where Ilford gives 160, 130, 110, 90, 70, 60, 50.
// Filter 000 has no Ilford filter: filter 00's light with the most green at which the paper still prints 90 % of
// its D max 2 log E past its toe, 0.04 D. More green leaves the blue-only emulsion unexposed, and the black grey,
// at 1.3 to 1.4 D. Its green is 2.10 times filter 00's on FB Classic and 4.31 times on RC Deluxe; both papers'
// range is then 2.00, but the range gained is a shelf at 1.3 to 1.4 D, where the curve all but flattens, and the
// mid tones keep filter 00's gradient; grades between 000 and 00 have a smaller shelf.
static const dt_negadoctor_multigrade_paper_t _papers[DT_NEGADOCTOR_MULTIGRADE_PAPERS] = {
  [DT_NEGADOCTOR_MULTIGRADE_FB_CLASSIC]
  = { .amplitude = { 0.6213820f, 0.7589163f, 0.6693156f },
      .green = { 1.0000000f, 0.1987048f, 0.0000033f },
      .center = 0.0432948f,
      .scale = 4.1789149f,
      .blue_light = { 0.1024792f, 0.1024792f, 0.1902817f, 0.3508136f, 0.5431769f, 0.7963723f, 0.6331412f, 0.6666483f },
      .green_light = { 4.5527733f, 2.1688812f, 1.8822825f, 1.6279871f, 1.3127080f, 1.0127893f, 0.1918780f, 0.0000061f } },
  [DT_NEGADOCTOR_MULTIGRADE_RC_DELUXE]
  = { .amplitude = { 0.6510449f, 0.6595556f, 0.7078818f },
      .green = { 1.0000000f, 0.2062148f, 0.0034112f },
      .center = 0.2109449f,
      .scale = 4.5838910f,
      .blue_light = { 0.2404503f, 0.2404503f, 0.3740979f, 0.6195030f, 0.8660878f, 1.0912822f, 0.8742583f, 0.9854452f },
      .green_light = { 13.2593817f, 3.0742523f, 2.9875733f, 2.4098915f, 1.6696128f, 1.4114112f, 0.5288274f, 0.0000061f } },
};

// the least light an emulsion takes, so that its log stays finite
#define MULTIGRADE_LIGHT_FLOOR 1e-9f

static const dt_negadoctor_multigrade_paper_t *_paper(const dt_negadoctor_multigrade_t paper)
{
  return &_papers[(paper >= 0 && paper < DT_NEGADOCTOR_MULTIGRADE_PAPERS) ? paper : 0];
}

void dt_negadoctor_multigrade_light(const dt_negadoctor_multigrade_t paper, const float grade, float light[2])
{
  const dt_negadoctor_multigrade_paper_t *const m = _paper(paper);
  // filter 000 is the table's first, at grade DT_NEGADOCTOR_MULTIGRADE_GRADE_000
  const float index = fminf(fmaxf(grade - DT_NEGADOCTOR_MULTIGRADE_GRADE_000, 0.0f), MULTIGRADE_FILTERS - 1);
  const int f = ((int)index < MULTIGRADE_FILTERS - 2) ? (int)index : MULTIGRADE_FILTERS - 2;
  const float t = index - f;
  light[0] = (1.0f - t) * m->green_light[f] + t * m->green_light[f + 1];
  light[1] = (1.0f - t) * m->blue_light[f] + t * m->blue_light[f + 1];
}

void dt_negadoctor_multigrade_curve(const dt_negadoctor_multigrade_t paper, const float light[2],
                                    float amplitude[3], float center[3], float scale[3], float green_share[3])
{
  const dt_negadoctor_multigrade_paper_t *const m = _paper(paper);
  for(int i = 0; i < 3; i++)
  {
    const float green = m->green[i] * light[0];
    const float total = fmaxf(light[1] + green, MULTIGRADE_LIGHT_FLOOR);
    amplitude[i] = m->amplitude[i];
    center[i] = m->center - log10f(total);
    scale[i] = m->scale;
    green_share[i] = green / total;
  }
}

char *dt_negadoctor_multigrade_filter_text(const float filter)
{
  const float rounded = roundf(filter * 10.0f) / 10.0f;
  if(rounded <= -2.0f) return g_strdup("000");
  if(rounded == -1.0f) return g_strdup("00");
  return g_strdup_printf("%.1f", rounded == 0.0f ? 0.0f : rounded);
}

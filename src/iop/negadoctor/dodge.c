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

/** @file iop/negadoctor/dodge.c
 *
 * @brief The pipeline half of negadoctor's dodge and burn: the map of the light the shapes give or take. It names
 * no toolkit type; the tab is in dodge_gui.c.
 */

#include "iop/negadoctor/dodge.h"

#include "caches/pixelpipe_cache_alloc.h"
#include "common/imagebuf.h"
#include "develop/blend.h"
#include "develop/masks.h"
#include "develop/masks_group.h"
#include "system/macros.h"
#include "system/openmp.h"

#include <math.h>
#include <string.h>

// The light a dodge leaves at least: a hand never takes all of it away, and the log stays finite
#define DODGE_LIGHT_FLOOR 1e-3f

/* ------------------------------------------------------------------------------------------------------------
 * The pipeline
 * ------------------------------------------------------------------------------------------------------------ */

int dt_negadoctor_dodge_shape_index(const dt_iop_negadoctor_dodge_params_t *const dodge, const int form_id)
{
  if(form_id <= 0) return -1;
  for(int i = 0; i < NEGADOCTOR_DODGE_SHAPES; i++)
    if(dodge->shapes[i].form_id == form_id) return i;
  return -1;
}

dt_iop_negadoctor_dodge_shape_t
dt_negadoctor_dodge_shape_settings(const dt_iop_negadoctor_dodge_params_t *const dodge, const int form_id)
{
  const int index = dt_negadoctor_dodge_shape_index(dodge, form_id);
  if(index >= 0) return dodge->shapes[index];

  dt_iop_negadoctor_dodge_shape_t shape = { .form_id = form_id, .ev = dodge->ev,
                                            .own_grade = dodge->own_grade, .grade = dodge->grade };
  for(int c = 0; c < 3; c++) shape.filter[c] = dodge->filter[c];
  return shape;
}

void dt_negadoctor_dodge_emulsions(const dt_negadoctor_multigrade_t multigrade, const float grade, float light[2])
{
  if(multigrade != DT_NEGADOCTOR_MULTIGRADE_NONE)
  {
    dt_negadoctor_multigrade_light(multigrade, grade, light);
    return;
  }

  // the hard emulsion's share, in proportion to the log of the grade between the two emulsions'. It never
  // reaches 0 or 1: an emulsion that no light reaches in the print cannot be told from one burnt black.
  const float hard = logf(fmaxf(grade, 1.0f) / NEGADOCTOR_DODGE_SOFT_GRADE)
                     / logf(NEGADOCTOR_DODGE_HARD_GRADE / NEGADOCTOR_DODGE_SOFT_GRADE);
  light[1] = CLAMPF(hard, 0.02f, 0.98f);
  light[0] = 1.0f - light[1];
}

// How much more or less light, than the print's grade gives it, a shape's grade gives each emulsion. On a
// MULTIGRADE paper, the filters' own light: one that prints slower gives less for the same EV, as under the
// enlarger.
static void _shape_emulsions(const dt_iop_negadoctor_dodge_shape_t *const shape,
                             const dt_negadoctor_multigrade_t multigrade, const float grade, float ratio[2])
{
  ratio[0] = 1.0f;
  ratio[1] = 1.0f;
  if(!shape->own_grade) return;
  float print[2];
  float own[2];
  dt_negadoctor_dodge_emulsions(multigrade, grade, print);
  dt_negadoctor_dodge_emulsions(multigrade, shape->grade, own);
  for(int e = 0; e < 2; e++) ratio[e] = own[e] / print[e];
}

gboolean dt_negadoctor_dodge_split(const dt_iop_negadoctor_dodge_params_t *const dodge,
                                   const dt_negadoctor_multigrade_t multigrade, const float grade)
{
  // the tool counts too: a shape just drawn has no slot yet and takes it
  dt_iop_negadoctor_dodge_shape_t tool = dt_negadoctor_dodge_shape_settings(dodge, 0);
  float ratio[2];
  _shape_emulsions(&tool, multigrade, grade, ratio);
  if(ratio[0] != ratio[1]) return TRUE;
  for(int i = 0; i < NEGADOCTOR_DODGE_SHAPES; i++)
  {
    if(dodge->shapes[i].form_id <= 0) continue;
    _shape_emulsions(&dodge->shapes[i], multigrade, grade, ratio);
    if(ratio[0] != ratio[1]) return TRUE;
  }
  return FALSE;
}

// The factor on the light of each layer: 2^EV, through the filter's transmission 10^-density
static void _shape_factor(const dt_iop_negadoctor_dodge_shape_t *const shape, float factor[3])
{
  const float light = exp2f(shape->ev);
  for(int c = 0; c < 3; c++) factor[c] = light * powf(10.0f, -shape->filter[c]);
}

gboolean dt_negadoctor_dodge_has_shapes(const dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece)
{
  const dt_develop_blend_params_t *const bp = (const dt_develop_blend_params_t *)piece->blendop_data;
  if(IS_NULL_PTR(bp)) return FALSE;
  return dt_masks_group_copy_members(dt_masks_get_from_id_in_pipe(pipe, bp->mask_id), NULL, 0) > 0;
}

// Add the light of one shape to the map, F - 1 per layer: its mask times its factor - 1, the change of light
// going through the shape's grade, which gives each emulsion its ratio of it. Light held back is held back while
// the light of that grade is given, and of an emulsion it takes no more than that light gave it.
static void _map_add(float *const restrict map, const float *const restrict mask, const size_t npixels,
                     const float factor[3], const float ratio, const float opacity)
{
  float gain[3];
  for(int c = 0; c < 3; c++)
    gain[c] = opacity * (factor[c] - 1.0f) * ((factor[c] < 1.0f) ? fminf(ratio, 1.0f) : ratio);
  __OMP_PARALLEL_FOR_SIMD__(aligned(map, mask : 64) if(npixels > 10000))
  for(size_t k = 0; k < npixels; k++)
    for(int c = 0; c < 3; c++) map[4 * k + c] += mask[k] * gain[c];
}

// log10 of the factor on the light, never below the floor
static void _map_log(float *const restrict map, const size_t npixels)
{
  __OMP_PARALLEL_FOR_SIMD__(aligned(map : 64) if(npixels > 10000))
  for(size_t k = 0; k < npixels; k++)
  {
    for(int c = 0; c < 3; c++) map[4 * k + c] = log10f(fmaxf(1.0f + map[4 * k + c], DODGE_LIGHT_FLOOR));
    map[4 * k + 3] = 0.0f;
  }
}

int dt_negadoctor_dodge_map(dt_iop_module_t *self, const dt_dev_pixelpipe_t *pipe,
                            const dt_dev_pixelpipe_iop_t *piece, const float *const input,
                            const dt_iop_negadoctor_dodge_params_t *dodge,
                            const dt_negadoctor_multigrade_t multigrade, const float grade, float *const map,
                            float *const map_hard)
{
  const dt_iop_roi_t *const roi = &piece->roi_out;
  // The group id is the piece's and the shapes the run's: never the GUI's blend params and dev->forms
  const dt_develop_blend_params_t *const bp = (const dt_develop_blend_params_t *)piece->blendop_data;
  if(IS_NULL_PTR(bp)) return 0;

  dt_masks_member_t members[NEGADOCTOR_DODGE_SHAPES];
  const guint count = MIN(dt_masks_group_copy_members(dt_masks_get_from_id_in_pipe(pipe, bp->mask_id), members,
                                                      NEGADOCTOR_DODGE_SHAPES),
                          NEGADOCTOR_DODGE_SHAPES);

  const size_t npixels = (size_t)roi->width * roi->height;
  float *mask = NULL;
  for(guint i = 0; i < count; i++)
  {
    // a shape hidden from the list does nothing either
    if(members[i].state & DT_MASKS_STATE_HIDDEN) continue;
    dt_masks_form_t *form = dt_masks_get_from_id_in_pipe(pipe, members[i].formid);
    if(IS_NULL_PTR(form)) continue;
    // an inverted shape gives its light all around it: out of the ROI, to all of it
    const gboolean inverse = (members[i].state & DT_MASKS_STATE_INVERSE) != 0;
    const gboolean in_roi = dt_masks_form_is_in_roi(self, pipe, piece, form, roi, roi);
    if(!in_roi && !inverse) continue;

    const dt_iop_negadoctor_dodge_shape_t shape = dt_negadoctor_dodge_shape_settings(dodge, members[i].formid);
    float factor[3];
    _shape_factor(&shape, factor);
    if(factor[0] == 1.0f && factor[1] == 1.0f && factor[2] == 1.0f) continue;

    // the first shape that changes the light here: the buffer of the masks, and the light unchanged so far
    if(IS_NULL_PTR(mask))
    {
      mask = dt_pixelpipe_cache_alloc_align_float(npixels, pipe);
      if(IS_NULL_PTR(mask)) return -1;
      memset(map, 0, 4 * npixels * sizeof(float));
      if(!IS_NULL_PTR(map_hard)) memset(map_hard, 0, 4 * npixels * sizeof(float));
    }

    memset(mask, 0, npixels * sizeof(float));
    const dt_masks_raster_result_t rendered
        = in_roi ? dt_masks_group_render_roi(self, pipe, piece, form, roi, mask) : DT_MASKS_RASTER_EMPTY;
    if(rendered == DT_MASKS_RASTER_EMPTY && !inverse) continue;
    if(inverse) dt_iop_image_invert(mask, 1.0f, roi->width, roi->height, 1);
    // the contours refine what the shape lights, as blending refines a mask; an even mask has none. The print this
    // map is part of is not made yet: the scan is the guide, whichever they ask for.
    if(rendered == DT_MASKS_RASTER_ERROR
       || (rendered == DT_MASKS_RASTER_OK && dt_develop_blend_refine_mask(bp, piece, input, input, 1.0f, mask) != 0))
    {
      dt_pixelpipe_cache_free_align(mask);
      return -1;
    }
    float ratio[2] = { 1.0f, 1.0f };
    if(!IS_NULL_PTR(map_hard)) _shape_emulsions(&shape, multigrade, grade, ratio);
    _map_add(map, mask, npixels, factor, ratio[0], members[i].opacity);
    if(!IS_NULL_PTR(map_hard)) _map_add(map_hard, mask, npixels, factor, ratio[1], members[i].opacity);
  }

  if(IS_NULL_PTR(mask)) return 0;
  dt_pixelpipe_cache_free_align(mask);

  _map_log(map, npixels);
  if(!IS_NULL_PTR(map_hard)) _map_log(map_hard, npixels);
  return 1;
}

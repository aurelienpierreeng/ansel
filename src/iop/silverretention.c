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
 * @file silverretention.c
 * @brief Silver retention (bleach bypass, ENR, NEC) emulated on the original negative or the
 * interpositive, after an optional flash of the negative.
 *
 * @details Skipping part of the bleach leaves metallic silver in the film next to the dyes. Silver
 * is neutral: it adds the same optical density to the three channels, and it is developed where the
 * dyes are, so its density follows the mean dye density of the three layers. Where that film sits
 * in the chain decides where the density goes:
 * - an interpositive is dense where the scene is dark: the silver reaches the print as darker
 *   shadows, growing with the depth below white, and leaves the highlights almost untouched;
 * - an original negative is dense where the scene is bright: the silver reaches the print as
 *   brighter highlights, growing with the height above the negative's base, and leaves the deep
 *   shadows untouched.
 *
 * The model, in EV of light: each channel's distance to the stage's reference (white on the
 * interpositive, the base on the negative) is the dye density of its layer, softened at the
 * reference (the toe); on the interpositive it is also saturated at the density range, its D-max in
 * the deep shadows, while a negative's shoulder lies above the scene's white and is left out. The
 * silver is a fraction of the mean of the three layers.
 * A flash of the negative, a small uniform exposure tinted by its filter, is added to the scene
 * before any of it, since it happens on the negative before the film is developed. The print is
 * timed last, on the film as developed: one exposure takes the silver back from the tone it keeps,
 * and three lights, one per channel, take the flash back from it.
 *
 * The pipeline runs it as two passes shared by the CPU and OpenCL paths: a one-channel silver map,
 * then its application, with an optional blur of the map in between for the adjacency (edge)
 * effect of the redeveloper. Derivation, sources and the calibration protocol are in
 * doc/silver-retention.md.
 *
 * This file is the operator half and names no toolkit; the panel is silverretention_gui.c.
 */

#ifdef HAVE_CONFIG_H
#include "config.h" // conditional-ok: generated only when the build system defines HAVE_CONFIG_H
#endif
#include "caches/pixelpipe_cache_alloc.h"
#include "common/colorspaces_inline_conversions.h"
#include "common/module_versioning.h"
#include "common/opencl.h"
#include "develop/imageop.h"
#include "develop/iop_profile.h"
#include "develop/tiling.h"
#include "pixel/gaussian.h"
#include "system/macros.h"
#include "system/mem_alloc.h"
#include "system/openmp.h"
#include "system/simd.h"
#include "system/target_clones.h"
#include "iop/silverretention.h"
#include "iop/iop_api.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>

DT_MODULE_INTROSPECTION(1, dt_iop_silverretention_params_t)

/** Width, in EV, of the toe that rounds the start of the silver at the stage's reference. */
#define SILVER_TOE 1.0f

/** Purity of the flash filter, as the HSV saturation of its hue in linear Rec.709. Fixed: the
 * panel offers a hue and a strength, and the strength alone decides how far the tint reaches. */
#define SILVER_FLASH_PURITY 0.5f

typedef struct dt_iop_silverretention_data_t
{
  float reference;    // Where the silver starts, linear: white on the interpositive, the base on the negative
  float orientation;  // +1 when the density grows below the reference (interpositive), -1 above it (negative)
  float polarity;     // -1 when the silver darkens the print (interpositive), +1 when it brightens it (negative)
  float shoulder;     // EV where the silver saturates: the density range on the interpositive, 0 (none) on the negative
  float amount;       // Retained silver divided by the 3 layers it is averaged over
  float white;        // Scene white, linear
  float hold;         // Tone the printer timing keeps in place: 0 at white, 1 at middle grey
  float desaturation;
  float edge;
  float radius;       // Edge radius in full-resolution pixels
  float flash;        // Flash exposure, linear luminance
  float flash_hue;    // Flash filter hue, degrees
} dt_iop_silverretention_data_t;

typedef struct dt_iop_silverretention_global_data_t
{
  int kernel_silver;
  int kernel_apply;
} dt_iop_silverretention_global_data_t;


const char *name()
{
  return _("Silver retention");
}

const char **description(struct dt_iop_module_t *self)
{
  return dt_iop_set_description(self, _("Emulate silver retained in the negative or the interpositive\n"
                                        "as bleach bypass, ENR or NEC leave it, and a flash of the negative"),
                                      _("creative"),
                                      _("linear, RGB, scene-referred"),
                                      _("non-linear, RGB"),
                                      _("linear, RGB, scene-referred"));
}

int flags()
{
  return IOP_FLAGS_INCLUDE_IN_STYLES | IOP_FLAGS_SUPPORTS_BLENDING | IOP_FLAGS_ALLOW_TILING;
}

int default_group()
{
  return IOP_GROUP_EFFECTS;
}

int default_colorspace(dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece)
{
  return IOP_CS_RGB;
}

/**
 * @brief Silver of one layer, in EV of light absorbed, before the retained fraction.
 *
 * @details The distance to the reference, in EV, stands for the layer's dye density: below white on
 * an interpositive (orientation +1), above the base on a negative (orientation -1). The toe keeps the
 * tone curve's slope continuous at the reference, where the silver starts. A shoulder above 0 stops
 * it there, beyond which the film has no more density to develop; 0 means no shoulder. Values at or
 * below 0 sit at the same 2^-32 floor as the OpenCL kernel: the deepest density on an interpositive,
 * none on a negative.
 */
static inline float _layer_silver(const float value, const float reference, const float shoulder,
                                  const float orientation)
{
  const float depth = orientation * log2f(reference / fmaxf(value, 0x1p-32f));
  const float toe = 0.5f * (depth + sqrtf(depth * depth + SILVER_TOE * SILVER_TOE));
  return (shoulder > 0.f) ? shoulder * tanhf(toe / shoulder) : toe;
}

/**
 * @brief Standard deviation of the edge blur in pixels of this pipe, 0 when there is no edge effect.
 *
 * @details Below half a pixel the adjacency effect is finer than the pipe can show, so it is skipped
 * rather than blurred at a radius that would exaggerate it.
 */
static float _edge_sigma(const dt_iop_silverretention_data_t *const d, const dt_dev_pixelpipe_t *const pipe,
                         const dt_iop_roi_t *const roi_in)
{
  if(d->edge <= 0.f) return 0.f;
  const float sigma = d->radius / dt_dev_get_module_scale(pipe, roi_in);
  return (sigma >= 0.5f) ? sigma : 0.f;
}

/**
 * @brief Luminance row of the working profile, alpha weighted 0.
 *
 * @details The model is written for a linear working space, so the matrix row is enough and the
 * profile's tone curve is not applied. A profile without matrix (NaN in matrix_in[0][0]) falls back
 * to Rec.709, as a missing one does.
 */
static const dt_iop_order_iccprofile_info_t *_matrix_work_profile(const dt_dev_pixelpipe_t *const pipe)
{
  const dt_iop_order_iccprofile_info_t *const work_profile = dt_ioppr_get_pipe_work_profile_info(pipe);
  return (IS_NULL_PTR(work_profile) || isnan(work_profile->matrix_in[0][0])) ? NULL : work_profile;
}

static void _luminance_coefficients(const dt_iop_order_iccprofile_info_t *const work_profile,
                                    dt_aligned_pixel_t luminance)
{
  const dt_aligned_pixel_t rec709 = { 0.2126f, 0.7152f, 0.0722f, 0.f };
  for(int c = 0; c < 3; c++)
    luminance[c] = IS_NULL_PTR(work_profile) ? rec709[c] : work_profile->matrix_in[1][c];
  luminance[3] = 0.f;
}

/** Colour of the flash filter at SILVER_FLASH_PURITY, in linear Rec.709, brightest channel 1, alpha 0. */
static void _flash_tint(const float hue_degrees, dt_aligned_pixel_t rec709)
{
  // Wrapped to [0, 1): a tiny negative hue would round up to 1, which the HSV conversion does not cover
  const float hue = hue_degrees / 360.f - floorf(hue_degrees / 360.f);
  const dt_aligned_pixel_t HSV = { (hue < 1.f) ? hue : 0.f, SILVER_FLASH_PURITY, 1.f, 0.f };
  dt_HSV_2_RGB(HSV, rec709);
  rec709[3] = 0.f;
}

/**
 * @brief Flash exposure added to every pixel, in working RGB, alpha 0.
 *
 * @details The filter is the flash hue at SILVER_FLASH_PURITY in linear Rec.709, taken to the
 * working space through XYZ D50 and scaled so that its luminance is the flash strength.
 */
static void _flash_rgb(const dt_iop_silverretention_data_t *const d,
                       const dt_iop_order_iccprofile_info_t *const work_profile,
                       const dt_aligned_pixel_t luminance, dt_aligned_pixel_t flash)
{
  for(int c = 0; c < 4; c++) flash[c] = 0.f;
  if(d->flash <= 0.f) return;

  dt_aligned_pixel_t rec709 = { 0.f };
  _flash_tint(d->flash_hue, rec709);

  dt_aligned_pixel_t tint = { rec709[0], rec709[1], rec709[2], 0.f };
  if(!IS_NULL_PTR(work_profile))
  {
    // Linear Rec.709 to XYZ D50 (Bradford), then the working profile's XYZ to RGB
    const float rec709_to_xyz[3][3] = { { 0.4360747f, 0.3850649f, 0.1430804f },
                                        { 0.2225045f, 0.7168786f, 0.0606169f },
                                        { 0.0139322f, 0.0971045f, 0.7141733f } };
    float xyz[3];
    for(int i = 0; i < 3; i++)
      xyz[i] = rec709_to_xyz[i][0] * rec709[0] + rec709_to_xyz[i][1] * rec709[1] + rec709_to_xyz[i][2] * rec709[2];
    for(int i = 0; i < 3; i++)
      tint[i] = work_profile->matrix_out[i][0] * xyz[0] + work_profile->matrix_out[i][1] * xyz[1]
                + work_profile->matrix_out[i][2] * xyz[2];
  }

  const float Y = luminance[0] * tint[0] + luminance[1] * tint[1] + luminance[2] * tint[2];
  if(Y <= 0.f) return;
  for(int c = 0; c < 3; c++) flash[c] = tint[c] * d->flash / Y;
}

/**
 * @brief Printer timing: the silver density it takes back, in EV, and the gain of each printer light.
 *
 * @details The lab times the print on what the film actually received, flash included, and keeps
 * one tone in place: white at a hold of 0, middle grey at 1, in between proportionally in EV. Its
 * three lights are set per channel, so they also take back the light the flash added to that tone
 * in each channel: the tone prints neutral, and the tint stays below it, where the flash outweighs
 * the scene. Without a flash every light is 1.
 */
static void _print_timing(const dt_iop_silverretention_data_t *const d, const dt_aligned_pixel_t flash,
                          float *const silver_hold, dt_aligned_pixel_t printer)
{
  const float grey = DT_IOP_SILVERRETENTION_MIDDLE_GREY;
  float silver_white = 0.f;
  float silver_grey = 0.f;
  for(int c = 0; c < 3; c++)
  {
    silver_white += _layer_silver(d->white + flash[c], d->reference, d->shoulder, d->orientation);
    silver_grey += _layer_silver(grey + flash[c], d->reference, d->shoulder, d->orientation);
    const float lift_white = log2f((d->white + flash[c]) / d->white);
    const float lift_grey = log2f((grey + flash[c]) / grey);
    printer[c] = exp2f(-(lift_white + d->hold * (lift_grey - lift_white)));
  }
  printer[3] = 1.f;
  *silver_hold = d->amount * (silver_white + d->hold * (silver_grey - silver_white));
}

void tiling_callback(struct dt_iop_module_t *self, const struct dt_dev_pixelpipe_t *pipe,
                     const struct dt_dev_pixelpipe_iop_t *piece, struct dt_develop_tiling_t *tiling)
{
  const float sigma = _edge_sigma((const dt_iop_silverretention_data_t *)piece->data, pipe, &piece->roi_in);
  const gboolean edges = sigma > 0.f;

  // In + out + the one-channel silver map, plus the blurred map and the blur's own buffers
  tiling->factor = 2.25f + (edges ? 0.5f : 0.f);
  tiling->factor_cl = 2.25f + (edges ? 0.75f : 0.f);
  tiling->maxbuf = 1.f;
  tiling->maxbuf_cl = 1.f;
  tiling->overhead = 0;
  tiling->overlap = edges ? (int)ceilf(4.f * sigma) : 0;
  tiling->xalign = 1;
  tiling->yalign = 1;
}

#ifdef HAVE_OPENCL
int process_cl(struct dt_iop_module_t *self, const dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece,
               cl_mem dev_in, cl_mem dev_out)
{
  const dt_iop_roi_t *const roi_in = &piece->roi_in;
  const dt_iop_silverretention_data_t *const d = (dt_iop_silverretention_data_t *)piece->data;
  const dt_iop_silverretention_global_data_t *const gd = (dt_iop_silverretention_global_data_t *)self->global_data;

  const int devid = pipe->devid;
  const int width = roi_in->width;
  const int height = roi_in->height;
  const float sigma = _edge_sigma(d, pipe, roi_in);
  const gboolean edges = sigma > 0.f;

  const dt_iop_order_iccprofile_info_t *const work_profile = _matrix_work_profile(pipe);
  dt_aligned_pixel_t luminance, flash, printer;
  float hold = 0.f;
  _luminance_coefficients(work_profile, luminance);
  _flash_rgb(d, work_profile, luminance, flash);
  _print_timing(d, flash, &hold, printer);

  const size_t sizes[] = { ROUNDUPDWD(width, devid), ROUNDUPDHT(height, devid), 1 };
  cl_int err = DT_OPENCL_DEFAULT_ERROR;
  dt_gaussian_cl_t *g = NULL;
  cl_mem dev_silver = dt_opencl_alloc_device(devid, width, height, sizeof(float));
  // Without edge effect the apply kernel reads the silver map twice, which cancels the edge term
  cl_mem dev_blurred = edges ? dt_opencl_alloc_device(devid, width, height, sizeof(float)) : dev_silver;
  if(IS_NULL_PTR(dev_silver) || IS_NULL_PTR(dev_blurred)) goto finish;

  dt_opencl_set_kernel_arg(devid, gd->kernel_silver, 0, sizeof(cl_mem), (void *)&dev_in);
  dt_opencl_set_kernel_arg(devid, gd->kernel_silver, 1, sizeof(cl_mem), (void *)&dev_silver);
  dt_opencl_set_kernel_arg(devid, gd->kernel_silver, 2, sizeof(int), (void *)&width);
  dt_opencl_set_kernel_arg(devid, gd->kernel_silver, 3, sizeof(int), (void *)&height);
  dt_opencl_set_kernel_arg(devid, gd->kernel_silver, 4, sizeof(float), (void *)&d->reference);
  dt_opencl_set_kernel_arg(devid, gd->kernel_silver, 5, sizeof(float), (void *)&d->shoulder);
  dt_opencl_set_kernel_arg(devid, gd->kernel_silver, 6, sizeof(float), (void *)&d->amount);
  dt_opencl_set_kernel_arg(devid, gd->kernel_silver, 7, sizeof(float), (void *)&d->orientation);
  dt_opencl_set_kernel_arg(devid, gd->kernel_silver, 8, 4 * sizeof(float), (void *)&flash);
  err = dt_opencl_enqueue_kernel_2d(devid, gd->kernel_silver, sizes);
  if(err != CL_SUCCESS) goto finish;

  if(edges)
  {
    const float vmax[1] = { FLT_MAX };
    const float vmin[1] = { 0.f };
    g = dt_gaussian_init_cl(devid, width, height, 1, vmax, vmin, sigma, 0);
    if(IS_NULL_PTR(g))
    {
      err = DT_OPENCL_DEFAULT_ERROR;
      goto finish;
    }
    err = dt_gaussian_blur_cl(g, dev_silver, dev_blurred);
    if(err != CL_SUCCESS) goto finish;
  }

  dt_opencl_set_kernel_arg(devid, gd->kernel_apply, 0, sizeof(cl_mem), (void *)&dev_in);
  dt_opencl_set_kernel_arg(devid, gd->kernel_apply, 1, sizeof(cl_mem), (void *)&dev_silver);
  dt_opencl_set_kernel_arg(devid, gd->kernel_apply, 2, sizeof(cl_mem), (void *)&dev_blurred);
  dt_opencl_set_kernel_arg(devid, gd->kernel_apply, 3, sizeof(cl_mem), (void *)&dev_out);
  dt_opencl_set_kernel_arg(devid, gd->kernel_apply, 4, sizeof(int), (void *)&width);
  dt_opencl_set_kernel_arg(devid, gd->kernel_apply, 5, sizeof(int), (void *)&height);
  dt_opencl_set_kernel_arg(devid, gd->kernel_apply, 6, 4 * sizeof(float), (void *)&luminance);
  dt_opencl_set_kernel_arg(devid, gd->kernel_apply, 7, 4 * sizeof(float), (void *)&flash);
  dt_opencl_set_kernel_arg(devid, gd->kernel_apply, 8, sizeof(float), (void *)&d->edge);
  dt_opencl_set_kernel_arg(devid, gd->kernel_apply, 9, sizeof(float), (void *)&hold);
  dt_opencl_set_kernel_arg(devid, gd->kernel_apply, 10, sizeof(float), (void *)&d->desaturation);
  dt_opencl_set_kernel_arg(devid, gd->kernel_apply, 11, sizeof(float), (void *)&d->polarity);
  dt_opencl_set_kernel_arg(devid, gd->kernel_apply, 12, 4 * sizeof(float), (void *)&printer);
  err = dt_opencl_enqueue_kernel_2d(devid, gd->kernel_apply, sizes);

finish:
  dt_gaussian_free_cl(g);
  if(dev_blurred != dev_silver) dt_opencl_release_mem_object(dev_blurred);
  dt_opencl_release_mem_object(dev_silver);
  if(err != CL_SUCCESS) dt_print(DT_DEBUG_OPENCL, "[opencl_silverretention] couldn't enqueue kernel! %d\n", err);
  return err == CL_SUCCESS;
}
#endif

__DT_CLONE_TARGETS__
int process(struct dt_iop_module_t *self, const dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece,
            const void *const ivoid, void *const ovoid)
{
  const dt_iop_roi_t *const roi_in = &piece->roi_in;
  const dt_iop_silverretention_data_t *const d = (dt_iop_silverretention_data_t *)piece->data;
  const float *const restrict in = DT_IS_ALIGNED((const float *const restrict)ivoid);
  float *const restrict out = DT_IS_ALIGNED((float *const restrict)ovoid);

  const int width = roi_in->width;
  const int height = roi_in->height;
  const size_t npixels = (size_t)width * height;
  const float sigma = _edge_sigma(d, pipe, roi_in);
  const gboolean edges = sigma > 0.f;

  const dt_iop_order_iccprofile_info_t *const work_profile = _matrix_work_profile(pipe);
  dt_aligned_pixel_t luminance, flash, printer;
  float hold = 0.f;
  _luminance_coefficients(work_profile, luminance);
  _flash_rgb(d, work_profile, luminance, flash);
  _print_timing(d, flash, &hold, printer);

  float *silver = dt_pixelpipe_cache_alloc_align_float(npixels, pipe);
  // Without edge effect the apply loop reads the silver map twice, which cancels the edge term
  float *blurred = edges ? dt_pixelpipe_cache_alloc_align_float(npixels, pipe) : silver;
  if(IS_NULL_PTR(silver) || IS_NULL_PTR(blurred))
  {
    if(blurred != silver) dt_pixelpipe_cache_free_align(blurred);
    dt_pixelpipe_cache_free_align(silver);
    return 1;
  }

  // Silver map: the retained fraction of the mean of the three layers' silver, on the flashed scene
  const float reference = d->reference;
  const float shoulder = d->shoulder;
  const float orientation = d->orientation;
  __OMP_PARALLEL_FOR__()
  for(size_t k = 0; k < npixels; k++)
  {
    const float *const restrict pix = in + 4 * k;
    silver[k] = d->amount * (_layer_silver(pix[0] + flash[0], reference, shoulder, orientation)
                             + _layer_silver(pix[1] + flash[1], reference, shoulder, orientation)
                             + _layer_silver(pix[2] + flash[2], reference, shoulder, orientation));
  }

  if(edges)
  {
    const float vmax[1] = { FLT_MAX };
    const float vmin[1] = { 0.f };
    dt_gaussian_t *g = dt_gaussian_init(width, height, 1, vmax, vmin, sigma, 0);
    if(IS_NULL_PTR(g))
    {
      dt_pixelpipe_cache_free_align(blurred);
      dt_pixelpipe_cache_free_align(silver);
      return 1;
    }
    dt_gaussian_blur(g, silver, blurred);
    dt_gaussian_free(g);
  }

  const dt_aligned_pixel_simd_t lum = dt_load_simd_aligned(luminance);
  const dt_aligned_pixel_simd_t flash_v = dt_load_simd_aligned(flash);
  const dt_aligned_pixel_simd_t printer_v = dt_load_simd_aligned(printer);
  const float edge = d->edge;
  const float desaturation = d->desaturation;
  const float polarity = d->polarity;

  // The silver darkens (interpositive) or brightens (negative) the three channels alike, the printer
  // exposure gives part of it back, its three lights take the flash back from the tone they keep, and
  // the optional desaturation pulls the chroma toward luminance as the silver deepens
  __OMP_PARALLEL_FOR__()
  for(size_t k = 0; k < npixels; k++)
  {
    const dt_aligned_pixel_simd_t pix = dt_load_simd_aligned(in + 4 * k);
    const dt_aligned_pixel_simd_t rgb = pix + flash_v;
    const float density = fmaxf(silver[k] + edge * (silver[k] - blurred[k]), 0.f);
    const float gain = exp2f(polarity * (density - hold));
    const float chroma = 1.f - desaturation * (1.f - exp2f(-density));
    const dt_aligned_pixel_simd_t weighted = rgb * lum;
    const dt_aligned_pixel_simd_t Y = dt_simd_set1(weighted[0] + weighted[1] + weighted[2]);
    dt_aligned_pixel_simd_t result = dt_simd_set1(gain) * printer_v * (Y + dt_simd_set1(chroma) * (rgb - Y));
    result[3] = rgb[3];
    dt_store_simd_aligned(out + 4 * k, result);
  }

  if(blurred != silver) dt_pixelpipe_cache_free_align(blurred);
  dt_pixelpipe_cache_free_align(silver);
  return 0;
}

void commit_params(struct dt_iop_module_t *self, dt_iop_params_t *p1, dt_dev_pixelpipe_t *pipe,
                   dt_dev_pixelpipe_iop_t *piece)
{
  const dt_iop_silverretention_params_t *const p = (dt_iop_silverretention_params_t *)p1;
  dt_iop_silverretention_data_t *const d = (dt_iop_silverretention_data_t *)piece->data;

  const float white = DT_IOP_SILVERRETENTION_MIDDLE_GREY * exp2f(p->white);
  const gboolean negative = p->stage == DT_SILVER_STAGE_NEGATIVE;
  // The interpositive's density grows downward from white and saturates range EV below it, at its
  // D-max; the negative's grows upward from its base, range EV below white, and its shoulder lies
  // above the scene's white, so it has none here
  d->reference = negative ? white * exp2f(-p->range) : white;
  d->orientation = negative ? -1.f : 1.f;
  d->polarity = negative ? 1.f : -1.f;
  d->shoulder = negative ? 0.f : p->range;
  d->amount = p->silver / 3.f;
  d->flash = p->flash * DT_IOP_SILVERRETENTION_MIDDLE_GREY;
  d->flash_hue = p->flash_hue;
  // The printer timing needs the flash in the working space, which process() knows: _print_timing()
  d->white = white;
  d->hold = p->hold;
  d->desaturation = p->desaturation;
  d->edge = p->edge;
  d->radius = p->radius;
}

void init_pipe(struct dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  piece->data = dt_calloc_align(sizeof(dt_iop_silverretention_data_t));
  piece->data_size = sizeof(dt_iop_silverretention_data_t);
}

void cleanup_pipe(struct dt_iop_module_t *self, dt_dev_pixelpipe_t *pipe, dt_dev_pixelpipe_iop_t *piece)
{
  dt_free_align(piece->data);
}

void init_global(dt_iop_module_so_t *module)
{
  const int program = 40; // silverretention.cl, from programs.conf
  dt_iop_silverretention_global_data_t *gd = malloc(sizeof(dt_iop_silverretention_global_data_t));
  module->data = gd;
  gd->kernel_silver = dt_opencl_create_kernel(program, "silverretention_silver");
  gd->kernel_apply = dt_opencl_create_kernel(program, "silverretention_apply");
}

void cleanup_global(dt_iop_module_so_t *module)
{
  dt_iop_silverretention_global_data_t *gd = (dt_iop_silverretention_global_data_t *)module->data;
  dt_opencl_free_kernel(gd->kernel_silver);
  dt_opencl_free_kernel(gd->kernel_apply);
  dt_free(module->data);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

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

#include "imageio/imageio_trichrome.h"

#include "caches/image_cache.h"
#include "common/image.h"
#include "common/introspection.h"
#include "common/logging.h"
#include "common/paths.h"
#include "common/undo.h"
#include "control/control.h"
#include "control/jobs.h"
#include "control/user_message.h"
#include "develop/dev_history.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_math.h"
#include "develop/iop_order.h"
#include "develop/iop_profile.h"
#include "develop/pixelpipe_hb.h"
#include "history/history_snapshot.h"
#include "imageio/imageio_core.h"
#include "math/matrices.h"
#include "system/macros.h"
#include "system/mem_alloc.h"

#include <glib/gi18n.h>
#include <math.h>
#include <string.h>

/** The name of the colour calibration instance the correction writes. Not translated, so that the
 *  instance is found again whatever the language the history was written in. */
#define LED_INSTANCE_NAME "LED"

typedef struct dt_led_calibration_t
{
  char camera[128];
  /** response[c][led]: mean of sensor colour c in the shot of that LED, over the shot's own colour */
  dt_colormatrix_t response;
} dt_led_calibration_t;

typedef struct dt_led_job_t
{
  GList *imgs;
  gchar **paths;
} dt_led_job_t;

static int _led_cfa_colour(const dt_image_t *img, const int x, const int y)
{
  const uint32_t filters = img->dsc.filters;
  const int c = (filters == 9u) ? FCxtrans(y, x, NULL, (const uint8_t(*const)[6])img->dsc.xtrans)
                                : FC(y, x, filters);
  return (c == 3) ? 1 : c;
}

/**
 * Mean of each sensor colour over the trimmed mosaic, black subtracted; whether the brightest
 * colour stands out, at least 1.5 times each of the two others, as under a single light; and whether
 * it clips: more than one photosite in 10,000 of that colour at the white point.
 */
static void _led_measure_mosaic(const dt_image_t *img, const void *pixels, double mean[3], int *brightest,
                                gboolean *single_light, gboolean *clipped)
{
  double sum[3] = { 0.0 };
  size_t count[3] = { 0 };
  size_t at_white[3] = { 0 };
  const gboolean is_float = (img->dsc.datatype == TYPE_FLOAT);
  const float white = (float)img->raw_white_point;

  for(int y = img->crop_y; y < img->crop_y + img->p_height; y++)
    for(int x = img->crop_x; x < img->crop_x + img->p_width; x++)
    {
      const size_t k = (size_t)y * img->width + x;
      const float v = is_float ? ((const float *)pixels)[k] : (float)((const uint16_t *)pixels)[k];
      const float black = (float)img->raw_black_level_separate[((y & 1) << 1) | (x & 1)];
      const int c = _led_cfa_colour(img, x, y);
      sum[c] += v - black;
      count[c]++;
      if(v >= white - 1e-3f * (white - black)) at_white[c]++;
    }

  for(int c = 0; c < 3; c++) mean[c] = count[c] ? sum[c] / (double)count[c] : 0.0;
  int best = mean[1] >= mean[2] ? 1 : 2;
  if(mean[0] >= mean[best]) best = 0;
  *brightest = best;
  *single_light = mean[best] > 0.0 && mean[best] >= 1.5 * fmax(mean[(best + 1) % 3], mean[(best + 2) % 3]);
  *clipped = (at_white[best] * 10000 > count[best]);
}

/**
 * Decode one calibration raw and measure it.
 *
 * @return NULL on success, or the alert message saying why the shot cannot be used.
 */
static const char *_led_measure_shot(const char *path, double mean[3], int *colour, char *camera,
                                     const size_t camera_size)
{
  dt_image_t *img = dt_alloc_align(sizeof(dt_image_t));
  if(IS_NULL_PTR(img)) return _("This calibration image could not be read as a raw image.");
  dt_image_init(img);
  gchar *basename = g_path_get_basename(path);
  g_strlcpy(img->filename, basename, sizeof(img->filename));
  dt_free(basename);

  const char *error = NULL;
  dt_mipmap_buffer_t buf;
  if(dt_imageio_open_standalone(img, path, &buf) != DT_IMAGEIO_OK || IS_NULL_PTR(buf.buf)
     || img->dsc.filters == 0u || img->p_width <= 0 || img->p_height <= 0)
  {
    error = _("This calibration image could not be read as a raw image.");
  }
  else
  {
    gboolean single_light = FALSE;
    gboolean clipped = FALSE;
    _led_measure_mosaic(img, buf.buf, mean, colour, &single_light, &clipped);

    if(!single_light)
      error = _("One colour of the sensor does not stand out in this image: it is not lit by a single red, "
                "green or blue light.");
    else if(clipped)
      error = _("This calibration image is overexposed: shoot the bare light again with a shorter exposure.");

    g_strlcpy(camera, img->camera_makermodel, camera_size);
  }

  dt_imageio_close_standalone(&buf);
  g_list_free_full(img->dng_gain_maps, dt_free_gpointer);
  dt_free_align(img);
  return error;
}

const char *dt_imageio_trichrome_measure_spot(const char *path, const double x, const double y, const int size,
                                              double mean[3], gboolean clipped[3], int *colour)
{
  dt_image_t *img = dt_alloc_align(sizeof(dt_image_t));
  if(IS_NULL_PTR(img)) return _("This shot could not be read as a raw image.");
  dt_image_init(img);
  gchar *basename = g_path_get_basename(path);
  g_strlcpy(img->filename, basename, sizeof(img->filename));
  dt_free(basename);

  const char *error = NULL;
  dt_mipmap_buffer_t buf;
  if(dt_imageio_open_standalone(img, path, &buf) != DT_IMAGEIO_OK || IS_NULL_PTR(buf.buf)
     || img->dsc.filters == 0u || img->p_width < size || img->p_height < size)
  {
    error = _("This shot could not be read as a raw image.");
  }
  else
  {
    // The square, inside the visible area, around the point.
    const int left = img->crop_x + CLAMP((int)lround(x * img->p_width) - size / 2, 0, img->p_width - size);
    const int top = img->crop_y + CLAMP((int)lround(y * img->p_height) - size / 2, 0, img->p_height - size);
    const gboolean is_float = (img->dsc.datatype == TYPE_FLOAT);
    const float white = (float)img->raw_white_point;
    double sum[3] = { 0.0 };
    double range[3] = { 0.0 };
    size_t count[3] = { 0 };
    size_t at_white[3] = { 0 };
    for(int row = top; row < top + size; row++)
      for(int col = left; col < left + size; col++)
      {
        const size_t k = (size_t)row * img->width + col;
        const float v = is_float ? ((const float *)buf.buf)[k] : (float)((const uint16_t *)buf.buf)[k];
        const float black = (float)img->raw_black_level_separate[((row & 1) << 1) | (col & 1)];
        const int c = _led_cfa_colour(img, col, row);
        sum[c] += v - black;
        range[c] += white - black;
        count[c]++;
        if(v >= white - 1e-3f * (white - black)) at_white[c]++;
      }

    for(int c = 0; c < 3; c++)
    {
      mean[c] = range[c] > 0.0 ? sum[c] / range[c] : 0.0;
      clipped[c] = at_white[c] > 0;
    }
    int best = mean[1] >= mean[2] ? 1 : 2;
    if(mean[0] >= mean[best]) best = 0;
    const gboolean stands_out = mean[best] > 0.0
                                && mean[best] >= 1.5 * fmax(mean[(best + 1) % 3], mean[(best + 2) % 3]);
    *colour = stands_out ? best : -1;
  }

  dt_imageio_close_standalone(&buf);
  g_list_free_full(img->dng_gain_maps, dt_free_gpointer);
  dt_free_align(img);
  return error;
}

/**
 * Measure the three calibration shots into the response of the sensor to each LED.
 *
 * @return TRUE on success; otherwise the reason has been shown in an alert window.
 */
static gboolean _led_measure_calibration(gchar **paths, dt_led_calibration_t *cal)
{
  const char *title = _("RGB LED correction failed");
  if(IS_NULL_PTR(paths) || g_strv_length(paths) != 3)
  {
    dt_control_alert(title, _("Three calibration images are needed: one of each light, red, green and blue."),
                     NULL);
    return FALSE;
  }

  memset(cal, 0, sizeof(*cal));
  gboolean taken[3] = { FALSE };
  for(int i = 0; i < 3; i++)
  {
    double mean[3] = { 0.0 };
    int colour = 0;
    char camera[sizeof(cal->camera)] = { 0 };
    const char *error = _led_measure_shot(paths[i], mean, &colour, camera, sizeof(camera));
    if(error)
    {
      dt_control_alert(title, error, paths[i]);
      return FALSE;
    }
    if(taken[colour])
    {
      dt_control_alert(title,
                       _("Two of the calibration images are lit by the same colour: the correction needs one "
                         "red, one green and one blue."),
                       paths[i]);
      return FALSE;
    }
    if(i == 0)
      g_strlcpy(cal->camera, camera, sizeof(cal->camera));
    else if(strcmp(cal->camera, camera))
    {
      dt_control_alert(title, _("The three calibration images must come from the same camera."), paths[i]);
      return FALSE;
    }
    taken[colour] = TRUE;

    // the exposure of each shot scales its column, which the inversion below cancels out
    for(int c = 0; c < 3; c++) cal->response[c][colour] = (float)(mean[c] / mean[colour]);

    dt_print(DT_DEBUG_IMAGEIO, "[led correction] %s: colour %d, means %g %g %g\n", paths[i], colour, mean[0],
             mean[1], mean[2]);
  }

  dt_colormatrix_t inverse = { { 0.f } };
  if(mat3SSEinv(inverse, cal->response))
  {
    dt_control_alert(title,
                     _("The three lights mix too much in the sensor for their mix to be corrected."), NULL);
    return FALSE;
  }

  for(int c = 0; c < 3; c++)
    dt_print(DT_DEBUG_IMAGEIO, "[led correction] response row %d: %.5f %.5f %.5f\n", c, cal->response[c][0],
             cal->response[c][1], cal->response[c][2]);
  return TRUE;
}

/**
 * The mix that undoes the LED leak for one image, in the working RGB the colour calibration
 * instance after input color profile sees: the leak goes through the image's white balance, input
 * profile and working profile, is inverted, and each row is divided by its sum, so that the white
 * of the working space stays white.
 *
 * @return NULL on success, or the alert message saying why the image cannot be corrected.
 */
static const char *_led_image_mix(dt_develop_t *dev, const dt_led_calibration_t *cal, dt_colormatrix_t mix)
{
  dt_dev_pixelpipe_t pipe;
  if(!dt_dev_pixelpipe_init_dummy(&pipe, dev)) return _("The image could not be loaded.");

  dt_dev_pixelpipe_set_input(&pipe, dev->image_storage.id, dev->image_storage.width,
                             dev->image_storage.height, 1.0f, DT_MIPMAP_NONE);
  dt_dev_pixelpipe_create_nodes(&pipe);
  dt_dev_pixelpipe_synch_all(&pipe);

  dt_aligned_pixel_t wb = { 1.f, 1.f, 1.f, 1.f };
  for(GList *nodes = pipe.nodes; nodes; nodes = g_list_next(nodes))
  {
    const dt_dev_pixelpipe_iop_t *piece = (const dt_dev_pixelpipe_iop_t *)nodes->data;
    if(strcmp(piece->module->op, "temperature")) continue;
    if(piece->enabled && piece->dsc_out.temperature.enabled)
      for(int c = 0; c < 3; c++) wb[c] = piece->dsc_out.temperature.coeffs[c];
    break;
  }

  // an input profile made from the image belongs to the pipe: read it before the cleanup
  const dt_iop_order_iccprofile_info_t *in = dt_ioppr_get_pipe_input_profile_info(&pipe);
  const dt_iop_order_iccprofile_info_t *work = dt_ioppr_get_pipe_work_profile_info(&pipe);
  const char *error = NULL;
  dt_colormatrix_t transform = { { 0.f } };
  if(IS_NULL_PTR(in) || IS_NULL_PTR(work) || isnan(in->matrix_in[0][0]) || isnan(work->matrix_out[0][0])
     || in->nonlinearlut || work->nonlinearlut)
  {
    error = _("The input or working profile of this image is not a matrix profile: the correction cannot be "
              "carried through it.");
  }
  else
  {
    dt_colormatrix_t camera_to_work = { { 0.f } };
    dt_colormatrix_mul(camera_to_work, work->matrix_out, in->matrix_in);
    for(int r = 0; r < 3; r++)
      for(int c = 0; c < 3; c++) transform[r][c] = camera_to_work[r][c] * wb[c];
  }
  dt_dev_pixelpipe_cleanup(&pipe);
  if(error) return error;

  dt_colormatrix_t leak = { { 0.f } };
  dt_colormatrix_mul(leak, transform, cal->response);
  dt_colormatrix_t inverse = { { 0.f } };
  if(mat3SSEinv(inverse, leak)) return _("The three lights mix too much in the sensor for their mix to be corrected.");

  for(int r = 0; r < 3; r++)
  {
    const float sum = inverse[r][0] + inverse[r][1] + inverse[r][2];
    if(!(fabsf(sum) > 1e-6f)) return _("The correction is out of the range of the channel mixer of color calibration.");
    for(int c = 0; c < 3; c++) mix[r][c] = inverse[r][c] / sum;
    dt_print(DT_DEBUG_IMAGEIO, "[led correction] %s: wb %.4f %.4f %.4f, mix row %d: %.5f %.5f %.5f\n",
             dev->image_storage.filename, wb[0], wb[1], wb[2], r, mix[r][0], mix[r][1], mix[r][2]);
  }
  return NULL;
}

static gboolean _led_set_row(dt_iop_module_t *module, const char *name, const float v0, const float v1,
                             const float v2)
{
  const dt_introspection_field_t *f = module->so->get_f(name);
  float *p = module->so->get_p(module->params, name);
  if(IS_NULL_PTR(f) || IS_NULL_PTR(p) || f->header.type != DT_INTROSPECTION_TYPE_ARRAY || f->Array.count < 3
     || f->Array.field->header.type != DT_INTROSPECTION_TYPE_FLOAT)
    return FALSE;

  const float v[3] = { v0, v1, v2 };
  for(int k = 0; k < 3; k++)
  {
    if(v[k] < f->Array.field->Float.Min || v[k] > f->Array.field->Float.Max) return FALSE;
    p[k] = v[k];
  }
  return TRUE;
}

static gboolean _led_set_int(dt_iop_module_t *module, const char *name, const int value)
{
  const dt_introspection_field_t *f = module->so->get_f(name);
  int *p = module->so->get_p(module->params, name);
  if(IS_NULL_PTR(f) || IS_NULL_PTR(p) || f->header.size != sizeof(int)) return FALSE;
  *p = value;
  return TRUE;
}

static gboolean _led_set_enum(dt_iop_module_t *module, const char *name, const char *value_name)
{
  int value = 0;
  return dt_introspection_get_enum_value(module->so->get_f(name), value_name, &value)
         && _led_set_int(module, name, value);
}

static gboolean _led_set_float(dt_iop_module_t *module, const char *name, const float value)
{
  const dt_introspection_field_t *f = module->so->get_f(name);
  float *p = module->so->get_p(module->params, name);
  if(IS_NULL_PTR(f) || IS_NULL_PTR(p) || f->header.type != DT_INTROSPECTION_TYPE_FLOAT) return FALSE;
  *p = value;
  return TRUE;
}

/**
 * Write @p mix as the "LED" colour calibration instance, in channel mixer mode, right after input
 * color profile. An instance of that name is rewritten where it is.
 *
 * @return NULL on success, or the alert message saying why it could not be written.
 */
static const char *_led_write_instance(dt_develop_t *dev, const dt_colormatrix_t mix)
  REQUIRES(dev->history_mutex)
{
  dt_iop_module_t *colorin = dt_iop_get_module_by_op_priority(dev->iop, "colorin", 0);
  dt_iop_module_t *base = dt_iop_get_module_by_op_priority(dev->iop, "channelmixerrgb", 0);
  if(IS_NULL_PTR(colorin) || IS_NULL_PTR(base) || !base->so->get_p || !base->so->get_f)
    return _("Color calibration or input color profile is missing from this image's pipeline.");

  dt_iop_module_t *led = dt_iop_get_module_by_instance_name(dev->iop, "channelmixerrgb", LED_INSTANCE_NAME);
  if(IS_NULL_PTR(led))
  {
    led = dt_dev_module_duplicate(dev, base);
    if(IS_NULL_PTR(led))
      return _("Color calibration or input color profile is missing from this image's pipeline.");
    g_strlcpy(led->multi_name, LED_INSTANCE_NAME, sizeof(led->multi_name));
    if(!dt_ioppr_move_iop_after(dev, led, colorin))
      return _("The color calibration instance could not be placed after input color profile.");
  }

  memcpy(led->params, led->default_params, led->params_size);
  const float zero = 0.f;
  const gboolean written
      = _led_set_row(led, "red", mix[0][0], mix[0][1], mix[0][2])
        && _led_set_row(led, "green", mix[1][0], mix[1][1], mix[1][2])
        && _led_set_row(led, "blue", mix[2][0], mix[2][1], mix[2][2])
        && _led_set_row(led, "saturation", zero, zero, zero) && _led_set_row(led, "lightness", zero, zero, zero)
        && _led_set_row(led, "grey", zero, zero, zero) && _led_set_int(led, "normalize_R", TRUE)
        && _led_set_int(led, "normalize_G", TRUE) && _led_set_int(led, "normalize_B", TRUE)
        && _led_set_int(led, "normalize_sat", FALSE) && _led_set_int(led, "normalize_light", FALSE)
        && _led_set_int(led, "normalize_grey", FALSE) && _led_set_enum(led, "illuminant", "DT_ILLUMINANT_PIPE")
        && _led_set_enum(led, "adaptation", "DT_ADAPTATION_RGB") && _led_set_float(led, "gamut", 0.f)
        && _led_set_int(led, "clip", FALSE);
  if(!written) return _("The correction is out of the range of the channel mixer of color calibration.");

  dt_dev_add_history_item_ext(dev, led, TRUE, TRUE);
  return NULL;
}

/**
 * Correct one image: one undo step of the job's group when it is written, an alert window
 * naming the file when it is not.
 */
static void _led_correct_image(const int32_t imgid, const dt_led_calibration_t *cal)
{
  const char *title = _("RGB LED correction failed");
  dt_develop_t dev = { 0 };
  dt_dev_init(&dev, FALSE);

  if(dt_dev_ensure_image_storage(&dev, imgid) != DT_DEV_IMAGE_STORAGE_OK)
  {
    char path[DT_PATH_MAX] = { 0 };
    gboolean from_cache = FALSE;
    dt_image_full_path(imgid, path, sizeof(path), &from_cache, __FUNCTION__);
    dt_control_alert(title, _("The image could not be loaded."), path[0] ? path : NULL);
    dt_dev_cleanup(&dev);
    return;
  }

  const char *fullpath = dev.image_storage.fullpath;
  const char *error = NULL;
  if(!dt_image_is_raw(&dev.image_storage))
    error = _("The RGB LED correction works on raw images only.");
  else if(strcmp(dev.image_storage.camera_makermodel, cal->camera))
    error = _("The calibration images come from another camera than this image.");
  if(error)
  {
    dt_control_alert(title, error, fullpath);
    dt_dev_cleanup(&dev);
    return;
  }

  const gboolean first_run = dt_dev_reload_history_items(&dev, imgid);

  dt_colormatrix_t mix = { { 0.f } };
  error = _led_image_mix(&dev, cal, mix);
  if(error)
  {
    dt_control_alert(title, error, fullpath);
    dt_dev_cleanup(&dev);
    return;
  }

  dt_undo_lt_history_t *hist = dt_history_snapshot_item_init();
  hist->imgid = imgid;
  dt_history_snapshot_undo_create(imgid, &hist->before, &hist->before_history_end);

  dt_pthread_rwlock_wrlock(&dev.history_mutex);
  error = _led_write_instance(&dev, mix);
  dt_pthread_rwlock_unlock(&dev.history_mutex);
  if(error)
  {
    dt_control_alert(title, error, fullpath);
    dt_history_snapshot_undo_lt_history_data_free(hist);
    dt_dev_cleanup(&dev);
    return;
  }

  if(first_run)
  {
    // keep the state a first opening in darkroom gives the image: defaults, auto-presets, flags
    dt_image_t *image = dt_image_cache_get(imgid, 'w');
    if(!IS_NULL_PTR(image))
    {
      *image = dev.image_storage;
      dt_image_cache_write_release(image, DT_IMAGE_CACHE_SAFE);
    }
  }

  dt_pthread_rwlock_rdlock(&dev.history_mutex);
  dt_dev_write_history_ext(&dev, imgid);
  dt_pthread_rwlock_unlock(&dev.history_mutex);

  dt_history_snapshot_undo_create(imgid, &hist->after, &hist->after_history_end);
  dt_undo_record(dt_undo_get_global(), NULL, DT_UNDO_LT_HISTORY, (dt_undo_data_t)hist,
                 dt_history_snapshot_undo_pop, dt_history_snapshot_undo_lt_history_data_free);

  dt_image_history_changed(imgid, TRUE);
  dt_dev_cleanup(&dev);
}

static int32_t _led_correction_job_run(dt_job_t *job)
{
  dt_led_job_t *params = dt_control_job_get_params(job);
  dt_control_job_set_progress_message(job, _("measuring the calibration images"));

  dt_led_calibration_t cal;
  if(!_led_measure_calibration(params->paths, &cal)) return 1;

  const guint total = g_list_length(params->imgs);
  char message[256] = { 0 };
  snprintf(message, sizeof(message), ngettext("correcting %d image", "correcting %d images", total), total);
  dt_control_job_set_progress_message(job, message);

  dt_undo_start_group(dt_undo_get_global(), DT_UNDO_LT_HISTORY);
  guint done = 0;
  for(GList *l = params->imgs; l; l = g_list_next(l))
  {
    if(dt_control_job_get_state(job) == DT_JOB_STATE_CANCELLED) break;
    _led_correct_image(GPOINTER_TO_INT(l->data), &cal);
    dt_control_job_set_progress(job, (double)++done / total);
  }
  dt_undo_end_group(dt_undo_get_global());
  return 0;
}

static void _led_job_free(void *data)
{
  dt_led_job_t *params = (dt_led_job_t *)data;
  if(IS_NULL_PTR(params)) return;
  g_list_free(params->imgs);
  g_strfreev(params->paths);
  dt_free(params);
}

void dt_imageio_trichrome_led_correction(GList *imgs, gchar **calibration_paths)
{
  if(IS_NULL_PTR(imgs))
  {
    g_strfreev(calibration_paths);
    return;
  }

  dt_led_job_t *params = g_malloc0(sizeof(dt_led_job_t));
  params->imgs = imgs;
  params->paths = calibration_paths;

  dt_job_t *job = dt_control_job_create(&_led_correction_job_run, "%s", N_("RGB LED correction"));
  if(IS_NULL_PTR(job))
  {
    _led_job_free(params);
    return;
  }
  dt_control_job_add_progress(job, _("RGB LED correction"), TRUE);
  dt_control_job_set_params(job, params, _led_job_free);
  dt_control_add_job(dt_control_get_global(), DT_JOB_QUEUE_USER_FG, job);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

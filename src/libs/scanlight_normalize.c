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
*/

#include "libs/scanlight_normalize.h"
#include "common/camera_trigger.h"
#include "common/image_extensions.h"
#include "common/logging.h"
#include "imageio/imageio_trichrome.h"
#include "system/macros.h"
#include "system/mem_alloc.h"

#include <glib/gi18n.h>
#include <glib/gstdio.h>
#include <string.h>

// The spot measured, ten pixels of two photosites a side, and how many rounds of three shots it takes at
// most to settle.
#define NORMALIZE_SPOT 20
#define NORMALIZE_ROUNDS 5
// The offset of red, green and blue, in levels, until a normalization's own rounds tell it: measured on
// a big scanlight (doc/scanlight.md).
static const double NORMALIZE_OFFSETS[3] = { 20., 52., 17. };
// How often the thread looks whether its shot is over.
#define NORMALIZE_WAIT_MS 50

/** The thread reads the first block, set before it starts, and keeps the second to itself; it writes the
 * progress under the lock, and the outcome before it sets done. */
struct dt_scanlight_normalize_t
{
  dt_scanlight_t *light;
  gboolean white;
  dt_light_balance_t start;  // the levels given; its speed is read from the camera
  int pre_ms;
  int post_ms;

  char *folder;              // where the camera's files go while it shoots
  double x;                  // the focus point, in fractions of the frame
  double y;

  GThread *thread;
  gint cancel;
  gint done;
  GMutex lock;
  int round;
  int channel;

  dt_light_balance_outcome_t outcome;
  dt_light_balance_t result;
  double expected;
  const char *error;
  char *item;
};

/** The one raw in the folder, which holds only the shot just taken: newly allocated, or NULL. A raw +
 * JPEG camera writes its JPEG there too. */
static char *_raw(const char *folder)
{
  GDir *dir = g_dir_open(folder, 0, NULL);
  if(IS_NULL_PTR(dir)) return NULL;
  char *raw = NULL;
  for(const char *name = g_dir_read_name(dir); name; name = g_dir_read_name(dir))
  {
    const char *dot = strrchr(name, '.');
    if(!dot || !dt_image_ext_is_raw(dot + 1)) continue;
    raw = g_build_filename(folder, name, NULL);
    break;
  }
  g_dir_close(dir);
  return raw;
}

/** Empty @p folder, which holds only the camera's files: no subfolder. */
static void _empty(const char *folder)
{
  GDir *dir = g_dir_open(folder, 0, NULL);
  if(IS_NULL_PTR(dir)) return;
  for(const char *name = g_dir_read_name(dir); name; name = g_dir_read_name(dir))
  {
    gchar *path = g_build_filename(folder, name, NULL);
    g_unlink(path);
    dt_free(path);
  }
  g_dir_close(dir);
}

/** Light @p channel alone at @p level, fire the camera, and wait for the shot to be over.
 * @return NULL, or why not, translated. */
static const char *_shoot(dt_scanlight_normalize_t *n, const int channel, const uint8_t level)
{
  uint8_t step[1][DT_SCANLIGHT_CHANNELS] = { { 0 } };
  step[0][channel] = level;
  const dt_scanlight_sequence_t sequence = {
    .steps = (const uint8_t(*)[DT_SCANLIGHT_CHANNELS])step,
    .n_steps = 1,
    .pre_ms = n->pre_ms,
    .pulse_ms = 100,  // the jack's, unused: the camera is fired over USB
    .post_ms = n->post_ms,
    .fire = dt_camera_trigger_fire,
  };
  if(dt_scanlight_run_sequence(n->light, &sequence) != DT_SCANLIGHT_OK)
    return _("The light did not take the shot's levels.");

  dt_scanlight_state_t state;
  gboolean cancelled = FALSE;
  for(dt_scanlight_get_state(n->light, &state); state.sequence_running && !state.lost;
      dt_scanlight_get_state(n->light, &state))
  {
    if(!cancelled && g_atomic_int_get(&n->cancel))
    {
      dt_scanlight_cancel_sequence(n->light);
      cancelled = TRUE;
    }
    g_usleep(NORMALIZE_WAIT_MS * 1000);
  }
  if(state.lost) return _("The scanning light stopped answering.");
  // The Camera module says why the camera did not shoot.
  if(state.sequence_shots < 1) return cancelled ? NULL : _("The camera did not take or deliver a picture.");
  return NULL;
}

/** Shoot @p channel alone at @p level and measure the shot on the spot: the mean of each sensor colour
 * and whether it reached white, and which colour stands out, or -1. @return NULL, or why not,
 * translated; NULL as well when cancelled, which the caller checks. */
static const char *_measure(dt_scanlight_normalize_t *n, const int channel, const uint8_t level, double mean[3],
                            gboolean clipped[3], int *stands_out)
{
  static const char *const names[4] = { "red", "green", "blue", "white" };
  g_mutex_lock(&n->lock);
  n->channel = channel;
  g_mutex_unlock(&n->lock);

  const char *error = _shoot(n, channel, level);
  if(error || g_atomic_int_get(&n->cancel)) return error;
  char *raw = _raw(n->folder);
  if(IS_NULL_PTR(raw)) return _("The camera did not write a raw file: set it to shoot raw.");

  error = dt_imageio_trichrome_measure_spot(raw, n->x, n->y, NORMALIZE_SPOT, mean, clipped, stands_out);
  dt_print(DT_DEBUG_CONTROL, "[scanlight] normalization %s at level %d, %s: %.4f %.4f %.4f%s\n", names[channel],
           level, raw, mean[0], mean[1], mean[2], (clipped[0] || clipped[1] || clipped[2]) ? ", at white" : "");
  dt_free(raw);
  _empty(n->folder);
  return error;
}

/** One round at @p shot's levels: red, green and blue in turn, each measured in its own colour, or the
 * white light once, measured in the sensor's brightest colour and given as all three, which the
 * arithmetic then keeps at one level. @return as _measure(). */
static const char *_round(dt_scanlight_normalize_t *n, const dt_light_balance_t *shot, double signal[3],
                          gboolean clipped[3])
{
  double mean[3] = { 0. };
  gboolean white[3] = { FALSE };
  int stands_out = -1;

  if(n->white)
  {
    const char *error = _measure(n, DT_SCANLIGHT_WHITE, shot->levels[0], mean, white, &stands_out);
    if(error || g_atomic_int_get(&n->cancel)) return error;
    for(int c = 0; c < 3; c++)
    {
      signal[c] = MAX(mean[0], MAX(mean[1], mean[2]));
      clipped[c] = white[0] || white[1] || white[2];
    }
    return NULL;
  }

  for(int c = 0; c < 3; c++)
  {
    const char *error = _measure(n, c, shot->levels[c], mean, white, &stands_out);
    if(error || g_atomic_int_get(&n->cancel)) return error;
    // Too dark, no colour stands out, and the next round lights it more; another than the LED's would
    // be a light other than the scanlight's on the spot.
    if(stands_out >= 0 && stands_out != c)
      return _("On the measured spot, the shot under one LED is brightest in another colour: is the spot lit by "
               "the scanning light alone?");
    signal[c] = mean[c];
    clipped[c] = white[c];
  }
  return NULL;
}

static const char *_run(dt_scanlight_normalize_t *n, const double *speeds, const int count)
{
  dt_light_balance_t shot = n->start;
  dt_light_balance_round_t now = { 0 };
  dt_light_balance_round_t before = { 0 };
  n->outcome = DT_LIGHT_BALANCE_AGAIN;
  for(int round = 1; round <= NORMALIZE_ROUNDS && n->outcome == DT_LIGHT_BALANCE_AGAIN; round++)
  {
    g_mutex_lock(&n->lock);
    n->round = round;
    g_mutex_unlock(&n->lock);

    before = now;
    now.shot = shot;
    const char *error = _round(n, &shot, now.signal, now.clipped);
    if(error || g_atomic_int_get(&n->cancel)) return error;

    dt_light_balance_t next;
    n->outcome = dt_light_balance_next(&now, round > 1 ? &before : NULL, n->white ? NULL : NORMALIZE_OFFSETS,
                                       speeds, count, &next, &n->expected);
    dt_print(DT_DEBUG_CONTROL, "[scanlight] normalization round %d at %g s: outcome %d, next %d %d %d at %g s\n",
             round, shot.seconds, n->outcome, next.levels[0], next.levels[1], next.levels[2], next.seconds);
    if(n->outcome == DT_LIGHT_BALANCE_TOO_BRIGHT)
      return _("The spot is white even at the shortest shutter speed and the lowest levels: close the lens's "
               "aperture, or lower the ISO.");
    if(next.seconds != shot.seconds && !dt_camera_trigger_set_shutter_speed(next.seconds))
      return _("The camera did not take the shutter speed it was given.");
    shot = next;
  }
  n->result = shot;
  return NULL;
}

/** The thread: the camera's files go to a folder of its own while it shoots, and the shutter speed is set
 * back as it was when it fails or is cancelled. */
static gpointer _thread(gpointer user_data)
{
  dt_scanlight_normalize_t *n = (dt_scanlight_normalize_t *)user_data;
  double *speeds = NULL;
  int count = 0;
  GError *error = NULL;

  if(!dt_camera_trigger_focus_point(&n->x, &n->y))
    n->error = _("No spot to measure: click it in the Camera module's live view first, to set the camera's focus "
                 "point there.");
  else if(!dt_camera_trigger_shutter_speeds(&speeds, &count, &n->start.seconds))
    n->error = _("The camera's shutter speed cannot be set from Ansel: set the camera to manual exposure.");
  else if(IS_NULL_PTR(n->folder = g_dir_make_tmp("ansel-normalize-XXXXXX", &error)))
  {
    n->error = _("No temporary folder could be made for the shots.");
    n->item = g_strdup(error->message);
    g_clear_error(&error);
  }
  else
  {
    dt_camera_trigger_redirect(n->folder);
    n->error = _run(n, speeds, count);
    dt_camera_trigger_redirect(NULL);
    if(n->error || g_atomic_int_get(&n->cancel)) dt_camera_trigger_set_shutter_speed(n->start.seconds);
    _empty(n->folder);
    g_rmdir(n->folder);
  }
  dt_free(speeds);
  g_atomic_int_set(&n->done, TRUE);
  return NULL;
}

dt_scanlight_normalize_t *dt_scanlight_normalize_start(dt_scanlight_t *light, const gboolean white,
                                                       const uint8_t levels[3], const int pre_ms,
                                                       const int post_ms)
{
  dt_scanlight_normalize_t *n = g_malloc0(sizeof(dt_scanlight_normalize_t));
  n->light = light;
  n->white = white;
  memcpy(n->start.levels, levels, sizeof(n->start.levels));
  n->pre_ms = pre_ms;
  n->post_ms = post_ms;
  n->x = 0.5;
  n->y = 0.5;
  n->round = 1;
  g_mutex_init(&n->lock);
  n->thread = g_thread_new("scanlight normalize", _thread, n);
  return n;
}

void dt_scanlight_normalize_cancel(dt_scanlight_normalize_t *normalize)
{
  g_atomic_int_set(&normalize->cancel, TRUE);
  dt_scanlight_cancel_sequence(normalize->light);
}

gboolean dt_scanlight_normalize_done(dt_scanlight_normalize_t *normalize)
{
  return g_atomic_int_get(&normalize->done);
}

void dt_scanlight_normalize_progress(dt_scanlight_normalize_t *normalize, int *round, int *channel)
{
  g_mutex_lock(&normalize->lock);
  *round = normalize->round;
  *channel = normalize->channel;
  g_mutex_unlock(&normalize->lock);
}

void dt_scanlight_normalize_finish(dt_scanlight_normalize_t *normalize, dt_scanlight_normalize_result_t *result)
{
  g_thread_join(normalize->thread);
  if(result)
    *result = (dt_scanlight_normalize_result_t){ .white = normalize->white,
                                                 .cancelled = g_atomic_int_get(&normalize->cancel),
                                                 .outcome = normalize->outcome,
                                                 .settings = normalize->result,
                                                 .expected = normalize->expected,
                                                 .error = normalize->error,
                                                 .item = g_steal_pointer(&normalize->item) };
  g_mutex_clear(&normalize->lock);
  dt_free(normalize->item);
  dt_free(normalize->folder);
  dt_free(normalize);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

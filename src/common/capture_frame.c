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

    You should have received a copy of the GNU General Public License
    along with Ansel.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "common/capture_frame.h"
#include "common/image_extensions.h"
#include "common/logging.h"
#include "system/mem_alloc.h"

#include <string.h>

// Frames waiting for their imports. The survey imports a few seconds after the camera writes, so
// the next frame may be shot before the last one is in; a frame whose files never come is dropped
// once this many are newer.
#define MAX_FRAMES 8

typedef struct _frame_t
{
  int shots;
  int merged;
  int taken;          // -1 while its sequence runs
  GPtrArray *paths;   // the raws the camera wrote, canonical, in the order written
  GArray *imgids;     // int32_t each, 0 until imported
} _frame_t;

// Statically allocated, a GMutex needs no init.
static GMutex _lock;
static GQueue _frames = G_QUEUE_INIT;   // oldest first
static _frame_t *_open = NULL;          // the frame the camera's files go to
static dt_capture_frame_merge_t _merge = NULL;

static void _frame_free(_frame_t *frame)
{
  g_ptr_array_free(frame->paths, TRUE);
  g_array_free(frame->imgids, TRUE);
  dt_free(frame);
}

static void _drop(_frame_t *frame, const char *why)
{
  dt_print(DT_DEBUG_CONTROL, "[capture frame] dropped, %s: %u raws of %d shots\n", why, frame->paths->len,
           frame->shots);
  g_queue_remove(&_frames, frame);
  if(frame == _open) _open = NULL;
  _frame_free(frame);
}

/** Hand a frame whose raws are all in to the merge, and forget it. */
static void _complete(_frame_t *frame)
{
  if(frame->taken != frame->shots || (int)frame->paths->len != frame->shots) return;
  for(guint k = 0; k < frame->imgids->len; k++)
    if(g_array_index(frame->imgids, int32_t, k) <= 0) return;

  GList *imgs = NULL;
  for(int k = frame->merged - 1; k >= 0; k--)
    imgs = g_list_prepend(imgs, GINT_TO_POINTER(g_array_index(frame->imgids, int32_t, k)));
  dt_print(DT_DEBUG_CONTROL, "[capture frame] %d shots in, merging the first %d from %s\n", frame->shots,
           frame->merged, (const char *)g_ptr_array_index(frame->paths, 0));
  if(_merge)
    _merge(imgs, g_ptr_array_index(frame->paths, 0));
  else
    g_list_free(imgs);
  g_queue_remove(&_frames, frame);
  if(frame == _open) _open = NULL;
  _frame_free(frame);
}

void dt_capture_frame_set_merge_handler(dt_capture_frame_merge_t handler)
{
  g_mutex_lock(&_lock);
  _merge = handler;
  g_mutex_unlock(&_lock);
}

void dt_capture_frame_begin(const int shots, const int merged)
{
  g_mutex_lock(&_lock);
  // The frame open until now gets no more files: short of raws, it never will complete.
  if(_open && (int)_open->paths->len < _open->shots) _drop(_open, "its raws stopped before its shots");
  _open = NULL;
  while(g_queue_get_length(&_frames) >= MAX_FRAMES) _drop(g_queue_peek_head(&_frames), "too old");

  _frame_t *frame = g_new0(_frame_t, 1);
  frame->shots = shots;
  frame->merged = CLAMP(merged, 0, shots);
  frame->taken = -1;
  frame->paths = g_ptr_array_new_with_free_func(g_free);
  frame->imgids = g_array_new(FALSE, TRUE, sizeof(int32_t));
  g_queue_push_tail(&_frames, frame);
  _open = frame;
  g_mutex_unlock(&_lock);
}

void dt_capture_frame_end(const int taken)
{
  g_mutex_lock(&_lock);
  if(_open && _open->taken < 0)
  {
    _open->taken = taken;
    if(taken < _open->shots)
      _drop(_open, "its sequence stopped");
    else
      _complete(_open);
  }
  g_mutex_unlock(&_lock);
}

void dt_capture_frame_file(const char *path)
{
  const char *dot = strrchr(path, '.');
  if(!dot || !dt_image_ext_is_raw(dot + 1)) return;

  g_mutex_lock(&_lock);
  if(_open)
  {
    g_ptr_array_add(_open->paths, g_canonicalize_filename(path, NULL));
    const int32_t none = 0;
    g_array_append_val(_open->imgids, none);
    // More raws than shots: one came from the camera's own button, and which is not known.
    if((int)_open->paths->len > _open->shots) _drop(_open, "more raws than shots");
  }
  g_mutex_unlock(&_lock);
}

/** The frame that waits for @p path, and where in it; NULL when none does. */
static _frame_t *_find(const char *path, guint *index)
{
  for(GList *l = _frames.head; l; l = g_list_next(l))
  {
    _frame_t *frame = (_frame_t *)l->data;
    for(guint k = 0; k < frame->paths->len; k++)
    {
      if(g_strcmp0(g_ptr_array_index(frame->paths, k), path)) continue;
      *index = k;
      return frame;
    }
  }
  return NULL;
}

void dt_capture_frame_imported(const char *source, const int32_t imgid)
{
  char *path = g_canonicalize_filename(source, NULL);
  g_mutex_lock(&_lock);
  guint k = 0;
  _frame_t *frame = _find(path, &k);
  if(frame && imgid <= 0)
    _drop(frame, "a raw was not imported");
  else if(frame)
  {
    g_array_index(frame->imgids, int32_t, k) = imgid;
    _complete(frame);
  }
  g_mutex_unlock(&_lock);
  dt_free(path);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

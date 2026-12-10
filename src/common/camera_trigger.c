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

#include "common/camera_trigger.h"
#include "system/macros.h"

// Statically allocated, a GMutex and a GCond need no init.
static GMutex _lock;
static GCond _idle;
static const dt_camera_trigger_t *_ops = NULL;
static void *_owner = NULL;
static int _calls = 0;  // calls in progress: withdraw() waits for none

void dt_camera_trigger_offer(const dt_camera_trigger_t *ops, void *owner)
{
  g_mutex_lock(&_lock);
  _ops = ops;
  _owner = owner;
  g_mutex_unlock(&_lock);
}

void dt_camera_trigger_withdraw(void *owner)
{
  g_mutex_lock(&_lock);
  if(_owner == owner)
  {
    _ops = NULL;
    _owner = NULL;
  }
  // A call of another owner, offered since, is waited for too: rare, and short.
  while(_calls) g_cond_wait(&_idle, &_lock);
  g_mutex_unlock(&_lock);
}

gboolean dt_camera_trigger_available(void)
{
  g_mutex_lock(&_lock);
  const gboolean available = _ops && _ops->fire;
  g_mutex_unlock(&_lock);
  return available;
}

/** The offered camera, counted as called until _end(): withdraw() does not return under a call. */
static const dt_camera_trigger_t *_begin(void **owner)
{
  g_mutex_lock(&_lock);
  const dt_camera_trigger_t *ops = _ops;
  *owner = _owner;
  if(ops) _calls++;
  g_mutex_unlock(&_lock);
  return ops;
}

static void _end(void)
{
  g_mutex_lock(&_lock);
  _calls--;
  g_cond_broadcast(&_idle);
  g_mutex_unlock(&_lock);
}

gboolean dt_camera_trigger_fire(void)
{
  void *owner = NULL;
  const dt_camera_trigger_t *ops = _begin(&owner);
  if(!ops) return FALSE;
  const gboolean taken = ops->fire && ops->fire(owner);
  _end();
  return taken;
}

gboolean dt_camera_trigger_redirect(const char *folder)
{
  void *owner = NULL;
  const dt_camera_trigger_t *ops = _begin(&owner);
  if(!ops) return FALSE;
  if(ops->redirect) ops->redirect(owner, folder);
  _end();
  return !IS_NULL_PTR(ops->redirect);
}

gboolean dt_camera_trigger_focus_point(double *x, double *y)
{
  void *owner = NULL;
  const dt_camera_trigger_t *ops = _begin(&owner);
  if(!ops) return FALSE;
  const gboolean known = ops->focus_point && ops->focus_point(owner, x, y);
  _end();
  return known;
}

gboolean dt_camera_trigger_shutter_speeds(double **speeds, int *count, double *current)
{
  void *owner = NULL;
  const dt_camera_trigger_t *ops = _begin(&owner);
  if(!ops) return FALSE;
  const gboolean settable = ops->shutter_speeds && ops->shutter_speeds(owner, speeds, count, current);
  _end();
  return settable;
}

gboolean dt_camera_trigger_set_shutter_speed(const double seconds)
{
  void *owner = NULL;
  const dt_camera_trigger_t *ops = _begin(&owner);
  if(!ops) return FALSE;
  const gboolean set = ops->set_shutter_speed && ops->set_shutter_speed(owner, seconds);
  _end();
  return set;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

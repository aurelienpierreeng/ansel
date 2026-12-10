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

// Statically allocated, a GMutex and a GCond need no init.
static GMutex _lock;
static GCond _idle;
static dt_camera_trigger_fire_t _fire = NULL;
static void *_owner = NULL;
static int _firing = 0;  // shots in progress: withdraw() waits for none

void dt_camera_trigger_offer(dt_camera_trigger_fire_t fire, void *owner)
{
  g_mutex_lock(&_lock);
  _fire = fire;
  _owner = owner;
  g_mutex_unlock(&_lock);
}

void dt_camera_trigger_withdraw(void *owner)
{
  g_mutex_lock(&_lock);
  if(_owner == owner)
  {
    _fire = NULL;
    _owner = NULL;
  }
  // A shot of another owner, offered since, is waited for too: rare, and short.
  while(_firing) g_cond_wait(&_idle, &_lock);
  g_mutex_unlock(&_lock);
}

gboolean dt_camera_trigger_available(void)
{
  g_mutex_lock(&_lock);
  const gboolean available = _fire != NULL;
  g_mutex_unlock(&_lock);
  return available;
}

gboolean dt_camera_trigger_fire(void)
{
  g_mutex_lock(&_lock);
  const dt_camera_trigger_fire_t fire = _fire;
  void *owner = _owner;
  if(fire) _firing++;
  g_mutex_unlock(&_lock);
  if(!fire) return FALSE;

  const gboolean taken = fire(owner);

  g_mutex_lock(&_lock);
  _firing--;
  g_cond_broadcast(&_idle);
  g_mutex_unlock(&_lock);
  return taken;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

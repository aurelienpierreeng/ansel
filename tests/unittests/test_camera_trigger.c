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

/** The registry of the camera a capture sequence fires: who is fired, and what a withdrawal does.
 *
 * Checked against the defect: withdraw() taking back the offer whoever asks fails
 * _another_owner_s_withdrawal_leaves_the_offer().
 */

#include "common/camera_trigger.h"

#include <glib.h>
#include <stddef.h>
// cmocka.h declares `extern jmp_buf global_expect_assert_env' at file scope without including
// <setjmp.h> itself. Same suppression as test_pipe_cache_policy.c, and for the same reason.
#include <setjmp.h>  // NOLINT(misc-include-cleaner)
#include <cmocka.h>

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

typedef struct _camera_t
{
  int fired;
  gboolean result;
} _camera_t;

static gboolean _fire(void *owner)
{
  _camera_t *camera = (_camera_t *)owner;
  camera->fired++;
  return camera->result;
}

static const dt_camera_trigger_t _ops = { .fire = _fire };

static int _teardown(void **state)
{
  // The registry is the process's: each test leaves it empty.
  dt_camera_trigger_withdraw(*state);
  return 0;
}

static void _nothing_is_fired_without_an_offer(void **state)
{
  (void)state;
  assert_false(dt_camera_trigger_available());
  assert_false(dt_camera_trigger_fire());
  assert_false(dt_camera_trigger_redirect(NULL));
  assert_false(dt_camera_trigger_focus_point(NULL, NULL));
}

static void _what_the_camera_cannot_do_is_refused(void **state)
{
  static _camera_t camera = { 0, TRUE };
  *state = &camera;
  dt_camera_trigger_offer(&_ops, &camera);
  double x = 0.;
  double y = 0.;
  double current = 0.;
  double *speeds = NULL;
  int count = 0;
  assert_false(dt_camera_trigger_redirect("shots"));
  assert_false(dt_camera_trigger_focus_point(&x, &y));
  assert_false(dt_camera_trigger_shutter_speeds(&speeds, &count, &current));
  assert_false(dt_camera_trigger_set_shutter_speed(0.01));
  assert_null(speeds);
  // And a withdrawal after them does not wait for calls that never ended.
  dt_camera_trigger_withdraw(&camera);
  assert_false(dt_camera_trigger_available());
}

static void _the_offered_camera_is_fired_and_its_answer_returned(void **state)
{
  static _camera_t camera = { 0, TRUE };
  *state = &camera;
  dt_camera_trigger_offer(&_ops, &camera);
  assert_true(dt_camera_trigger_available());
  assert_true(dt_camera_trigger_fire());
  camera.result = FALSE;
  assert_false(dt_camera_trigger_fire());
  assert_int_equal(camera.fired, 2);
}

static void _another_owner_s_withdrawal_leaves_the_offer(void **state)
{
  static _camera_t camera = { 0, TRUE };
  static _camera_t other = { 0, TRUE };
  *state = &camera;
  dt_camera_trigger_offer(&_ops, &camera);
  dt_camera_trigger_withdraw(&other);
  assert_true(dt_camera_trigger_fire());
  assert_int_equal(camera.fired, 1);
}

static void _a_withdrawn_camera_is_not_fired(void **state)
{
  (void)state;
  static _camera_t camera = { 0, TRUE };
  dt_camera_trigger_offer(&_ops, &camera);
  dt_camera_trigger_withdraw(&camera);
  assert_false(dt_camera_trigger_available());
  assert_false(dt_camera_trigger_fire());
  assert_int_equal(camera.fired, 0);
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test_teardown(_nothing_is_fired_without_an_offer, _teardown),
    cmocka_unit_test_teardown(_what_the_camera_cannot_do_is_refused, _teardown),
    cmocka_unit_test_teardown(_the_offered_camera_is_fired_and_its_answer_returned, _teardown),
    cmocka_unit_test_teardown(_another_owner_s_withdrawal_leaves_the_offer, _teardown),
    cmocka_unit_test_teardown(_a_withdrawn_camera_is_not_fired, _teardown),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

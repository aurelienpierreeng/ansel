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

/** How common/gphoto.c shows a shutter speed and steps its zoom. The rest of that file needs a camera;
 * where it writes the camera's files is test_util_unused_path.c's.
 *
 * Checked against the defect: showing 1/N of the rounded seconds, without going back to the nominal
 * speed, fails _rounded_seconds_go_back_to_the_nominal_speed() (1/10000 s for 0,0001s).
 */

#include "common/gphoto.h"

#include <glib.h>
#include <stddef.h>
// cmocka.h declares `extern jmp_buf global_expect_assert_env' at file scope without including
// <setjmp.h> itself. Same suppression as test_pipe_cache_policy.c, and for the same reason.
#include <setjmp.h>  // NOLINT(misc-include-cleaner)
#include <cmocka.h>

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static void _assert_shutter(const char *value, const char *expected)
{
  char *label = dt_gphoto_shutter_label(value);
  assert_string_equal(label, expected);
  g_free(label);
}

static void _a_speed_below_a_second_is_a_fraction(void **state)
{
  (void)state;
  _assert_shutter("1/8000", "1/8000 s");
  _assert_shutter("1/250", "1/250 s");
  // Nikon's shutterspeed2 names 1/2.5 s, 1/1.6 s and 1/1.3 s by their tenths.
  _assert_shutter("10/25", "1/2.5 s");
  _assert_shutter("10/16", "1/1.6 s");
  _assert_shutter("10/13", "1/1.3 s");
}

static void _a_speed_from_a_second_is_in_seconds(void **state)
{
  (void)state;
  _assert_shutter("1", "1 s");
  _assert_shutter("13/10", "1.3 s");
  _assert_shutter("25/10", "2.5 s");
  _assert_shutter("30", "30 s");
  _assert_shutter("1,0000s", "1 s");
  _assert_shutter("2\"", "2 s");
}

static void _rounded_seconds_go_back_to_the_nominal_speed(void **state)
{
  (void)state;
  // Nikon's shutterspeed, in the locale's decimals: 1/8000 is 0,0001s, 1/30 is 0,0333s.
  _assert_shutter("0,0001s", "1/8000 s");
  _assert_shutter("0,0003s", "1/3200 s");
  _assert_shutter("0.0333s", "1/30 s");
  _assert_shutter("0,0769s", "1/13 s");
  _assert_shutter("0,7692s", "1/1.3 s");
}

static void _a_name_that_is_no_duration_is_kept(void **state)
{
  (void)state;
  _assert_shutter("Bulb", "Bulb");
  _assert_shutter("Time", "Time");
  _assert_shutter("x 200", "x 200");
  _assert_shutter("1/0", "1/0");
}

static void _assert_zoom(const char *const *choices, const char *value, const int direction, const char *expected)
{
  char *next = dt_gphoto_zoom_next(choices, value, direction);
  if(expected)
    assert_string_equal(next, expected);
  else
    assert_null(next);
  g_free(next);
}

static void _zoom_steps_go_from_the_whole_frame_to_the_narrowest_area(void **state)
{
  (void)state;
  // The Z6's liveviewzoomarea, as gphoto2 --get-config listed it on 2026-12-10.
  const char *const z6[] = { "0", "512", "1024", "2048", NULL };
  _assert_zoom(z6, "0", 1, "2048");
  _assert_zoom(z6, "2048", 1, "1024");
  _assert_zoom(z6, "1024", 1, "512");
  _assert_zoom(z6, "512", 1, NULL);
  _assert_zoom(z6, "512", -1, "1024");
  _assert_zoom(z6, "2048", -1, "0");
  _assert_zoom(z6, "0", -1, NULL);
}

static void _zoom_steps_need_choices_they_can_order(void **state)
{
  (void)state;
  const char *const words[] = { "3x", "5x", "7x", NULL };
  _assert_zoom(words, "3x", 1, NULL);
  const char *const z6[] = { "0", "512", "1024", "2048", NULL };
  // A value the driver does not list.
  _assert_zoom(z6, "300", 1, NULL);
  _assert_zoom(NULL, "0", 1, NULL);
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_a_speed_below_a_second_is_a_fraction),
    cmocka_unit_test(_a_speed_from_a_second_is_in_seconds),
    cmocka_unit_test(_rounded_seconds_go_back_to_the_nominal_speed),
    cmocka_unit_test(_a_name_that_is_no_duration_is_kept),
    cmocka_unit_test(_zoom_steps_go_from_the_whole_frame_to_the_narrowest_area),
    cmocka_unit_test(_zoom_steps_need_choices_they_can_order),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}

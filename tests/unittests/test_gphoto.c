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

/** Where common/gphoto.c writes a file of the camera: never over a file already there; and how it
 * shows a shutter speed. The rest of that file needs a camera.
 *
 * Checked against the defect: returning `folder/name` without looking fails
 * _a_taken_name_gets_the_next_free_number(); showing 1/N of the rounded seconds, without going back
 * to the nominal speed, fails _rounded_seconds_go_back_to_the_nominal_speed() (1/10000 s for 0,0001s).
 */

#include "common/gphoto.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <stddef.h>
// cmocka.h declares `extern jmp_buf global_expect_assert_env' at file scope without including
// <setjmp.h> itself. Same suppression as test_pipe_cache_policy.c, and for the same reason.
#include <setjmp.h>  // NOLINT(misc-include-cleaner)
#include <cmocka.h>

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

static int _setup(void **state)
{
  *state = g_dir_make_tmp("ansel-gphoto-XXXXXX", NULL);
  return *state ? 0 : -1;
}

static int _teardown(void **state)
{
  char *folder = (char *)*state;
  GDir *dir = g_dir_open(folder, 0, NULL);
  const char *entry = NULL;
  while(dir && (entry = g_dir_read_name(dir)))
  {
    char *path = g_build_filename(folder, entry, NULL);
    g_remove(path);
    g_free(path);
  }
  if(dir) g_dir_close(dir);
  g_rmdir(folder);
  g_free(folder);
  return 0;
}

static void _touch(const char *folder, const char *name)
{
  char *path = g_build_filename(folder, name, NULL);
  assert_true(g_file_set_contents(path, "x", 1, NULL));
  g_free(path);
}

static void _assert_destination(const char *folder, const char *camera_name, const char *expected)
{
  char *path = dt_gphoto_destination_path(folder, camera_name);
  char *want = g_build_filename(folder, expected, NULL);
  assert_string_equal(path, want);
  g_free(want);
  g_free(path);
}

static void _a_free_name_is_kept(void **state)
{
  _assert_destination((const char *)*state, "DSC_0001.NEF", "DSC_0001.NEF");
}

static void _a_taken_name_gets_the_next_free_number(void **state)
{
  const char *folder = (const char *)*state;
  _touch(folder, "DSC_0001.NEF");
  _assert_destination(folder, "DSC_0001.NEF", "DSC_0001_1.NEF");
  _touch(folder, "DSC_0001_1.NEF");
  _assert_destination(folder, "DSC_0001.NEF", "DSC_0001_2.NEF");
  // The JPEG of the same shot is another file.
  _assert_destination(folder, "DSC_0001.JPG", "DSC_0001.JPG");
}

static void _a_name_without_extension_is_numbered_at_its_end(void **state)
{
  const char *folder = (const char *)*state;
  _touch(folder, "capture");
  _assert_destination(folder, "capture", "capture_1");
}

static void _only_the_base_name_of_the_camera_s_path_is_used(void **state)
{
  _assert_destination((const char *)*state, "/store_00010001/DCIM/100NZ6__/DSC_0002.NEF", "DSC_0002.NEF");
}

static void _assert_shutter(const char *value, const char *expected)
{
  char *label = dt_gphoto_shutter_label(value);
  assert_string_equal(label, expected);
  g_free(label);
}

static void _a_speed_below_a_second_is_a_fraction(void **state)
{
  _assert_shutter("1/8000", "1/8000 s");
  _assert_shutter("1/250", "1/250 s");
  // Nikon's shutterspeed2 names 1/2.5 s, 1/1.6 s and 1/1.3 s by their tenths.
  _assert_shutter("10/25", "1/2.5 s");
  _assert_shutter("10/16", "1/1.6 s");
  _assert_shutter("10/13", "1/1.3 s");
}

static void _a_speed_from_a_second_is_in_seconds(void **state)
{
  _assert_shutter("1", "1 s");
  _assert_shutter("13/10", "1.3 s");
  _assert_shutter("25/10", "2.5 s");
  _assert_shutter("30", "30 s");
  _assert_shutter("1,0000s", "1 s");
  _assert_shutter("2\"", "2 s");
}

static void _rounded_seconds_go_back_to_the_nominal_speed(void **state)
{
  // Nikon's shutterspeed, in the locale's decimals: 1/8000 is 0,0001s, 1/30 is 0,0333s.
  _assert_shutter("0,0001s", "1/8000 s");
  _assert_shutter("0,0003s", "1/3200 s");
  _assert_shutter("0.0333s", "1/30 s");
  _assert_shutter("0,0769s", "1/13 s");
  _assert_shutter("0,7692s", "1/1.3 s");
}

static void _a_name_that_is_no_duration_is_kept(void **state)
{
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
  const char *const words[] = { "3x", "5x", "7x", NULL };
  _assert_zoom(words, "3x", 1, NULL);
  const char *const z6[] = { "0", "512", "1024", "2048", NULL };
  // A value the driver does not list.
  _assert_zoom(z6, "300", 1, NULL);
  _assert_zoom(NULL, "0", 1, NULL);
}

int main(void)
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test_setup_teardown(_a_free_name_is_kept, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_a_taken_name_gets_the_next_free_number, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_a_name_without_extension_is_numbered_at_its_end, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_only_the_base_name_of_the_camera_s_path_is_used, _setup, _teardown),
    cmocka_unit_test(_a_speed_below_a_second_is_a_fraction),
    cmocka_unit_test(_a_speed_from_a_second_is_in_seconds),
    cmocka_unit_test(_rounded_seconds_go_back_to_the_nominal_speed),
    cmocka_unit_test(_a_name_that_is_no_duration_is_kept),
    cmocka_unit_test(_zoom_steps_go_from_the_whole_frame_to_the_narrowest_area),
    cmocka_unit_test(_zoom_steps_need_choices_they_can_order),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}

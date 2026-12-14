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

static void _assert_files(const char *quality, const gboolean raw, const gboolean processed)
{
  gboolean has_raw = !raw;
  gboolean has_processed = !processed;
  dt_gphoto_quality_files(quality, &has_raw, &has_processed);
  assert_int_equal(has_raw, raw);
  assert_int_equal(has_processed, processed);
}

static void _the_image_quality_says_which_files_a_shot_gives(void **state)
{
  (void)state;
  // The Z6's imagequality, as gphoto2 --list-all-config listed it on 2026-12-14.
  _assert_files("NEF (Raw)", TRUE, FALSE);
  _assert_files("NEF+Fine*", TRUE, TRUE);
  _assert_files("JPEG Normal", FALSE, TRUE);
  _assert_files("TIFF", FALSE, TRUE);
  // Canon's and Sony's ways of naming both, from ptp2's camlibs/ptp2/config.c.
  _assert_files("RAW", TRUE, FALSE);
  _assert_files("RAW + Large Fine JPEG", TRUE, TRUE);
  _assert_files("RAW & JPEG", TRUE, TRUE);
  // Not known: every setting may apply.
  _assert_files(NULL, TRUE, TRUE);
}

static void _assert_choice(const dt_gphoto_setting_t setting, const char *value, const char *expected)
{
  char *label = dt_gphoto_choice_label(setting, value);
  assert_string_equal(label, expected);
  g_free(label);
}

static void _a_choice_is_shown_under_its_label(void **state)
{
  (void)state;
  _assert_choice(DT_GPHOTO_RAW_BITS, "0", "12 bits");
  _assert_choice(DT_GPHOTO_RAW_BITS, "1", "14 bits");
  _assert_choice(DT_GPHOTO_RAW_BITS, "2", "2");
  _assert_choice(DT_GPHOTO_SHUTTER, "1/250", "1/250 s");
  _assert_choice(DT_GPHOTO_RAW_COMPRESSION, "Lossless", "Lossless");
}

static void _assert_drive(const char *const *choices, const int step, const char *expected)
{
  char *value = dt_gphoto_focus_drive_value(choices, step);
  assert_string_equal(value, expected);
  g_free(value);
}

static void _the_lens_drive_takes_steps_or_choices(void **state)
{
  (void)state;
  // Nikon's, a range of motor steps.
  _assert_drive(NULL, -2, "-500");
  _assert_drive(NULL, -1, "-50");
  _assert_drive(NULL, 1, "50");
  _assert_drive(NULL, 2, "500");
  // Canon's and Olympus's, then Panasonic's, as camlibs/ptp2/config.c lists them.
  const char *const canon[] = { "Near 1", "Near 2", "Near 3", "None", "Far 1", "Far 2", "Far 3", NULL };
  _assert_drive(canon, -2, "Near 3");
  _assert_drive(canon, -1, "Near 1");
  _assert_drive(canon, 1, "Far 1");
  _assert_drive(canon, 2, "Far 3");
  const char *const panasonic[] = { "Near 1", "Near 2", "None", "Far 1", "Far 2", NULL };
  _assert_drive(panasonic, -2, "Near 2");
  _assert_drive(panasonic, 1, "Far 1");
  // Not laid out around one choice that does not move.
  const char *const even[] = { "Near", "Far", NULL };
  assert_null(dt_gphoto_focus_drive_value(even, 1));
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
    cmocka_unit_test(_the_image_quality_says_which_files_a_shot_gives),
    cmocka_unit_test(_a_choice_is_shown_under_its_label),
    cmocka_unit_test(_the_lens_drive_takes_steps_or_choices),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}

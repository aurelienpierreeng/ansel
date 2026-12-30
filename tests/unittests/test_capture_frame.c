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

/** The frames of a light's sequence, followed from the camera's files to the library: which shots
 * are merged, when, and which frames are dropped instead. */

#include "common/capture_frame.h"

#include <glib.h>
#include <stddef.h>
// cmocka.h declares `extern jmp_buf global_expect_assert_env' at file scope without including
// <setjmp.h> itself. Same suppression as test_pipe_cache_policy.c, and for the same reason.
#include <setjmp.h>  // NOLINT(misc-include-cleaner)
#include <cmocka.h>

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

// What the handler was given, for the test to read.
static int _merges = 0;
static int32_t _merged[4];
static int _merged_count = 0;
static char _first_source[256];

static void _merge(GList *imgs, const char *first_source)
{
  _merges++;
  _merged_count = 0;
  for(GList *l = imgs; l && _merged_count < 4; l = g_list_next(l))
    _merged[_merged_count++] = GPOINTER_TO_INT(l->data);
  g_strlcpy(_first_source, first_source, sizeof(_first_source));
  g_list_free(imgs);
}

static int _setup(void **state)
{
  (void)state;
  _merges = 0;
  _merged_count = 0;
  _first_source[0] = '\0';
  dt_capture_frame_set_merge_handler(_merge);
  return 0;
}

static int _teardown(void **state)
{
  (void)state;
  // A frame left open by a test is closed short of shots: dropped, so the next test starts clean.
  dt_capture_frame_begin(1, 0);
  dt_capture_frame_end(0);
  dt_capture_frame_set_merge_handler(NULL);
  return 0;
}

static void _a_frame_is_merged_once_its_raws_are_imported(void **state)
{
  (void)state;
  dt_capture_frame_begin(3, 3);
  dt_capture_frame_file("/in/DSC_0001.NEF");
  dt_capture_frame_file("/in/DSC_0001.JPG");  // RAW+JPEG: the JPEG is not a shot
  dt_capture_frame_file("/in/DSC_0002.NEF");
  dt_capture_frame_file("/in/DSC_0003.nef");
  dt_capture_frame_end(3);
  // Imported in another order than shot: merged in the order shot.
  dt_capture_frame_imported("/in/DSC_0003.nef", 13);
  dt_capture_frame_imported("/in/DSC_0001.JPG", 99);
  dt_capture_frame_imported("/in/DSC_0001.NEF", 11);
  assert_int_equal(_merges, 0);
  dt_capture_frame_imported("/in/DSC_0002.NEF", 12);
  assert_int_equal(_merges, 1);
  assert_int_equal(_merged_count, 3);
  assert_int_equal(_merged[0], 11);
  assert_int_equal(_merged[1], 12);
  assert_int_equal(_merged[2], 13);
  // The path is handed back canonical: on Windows, with backslashes.
  gchar *first = g_canonicalize_filename("/in/DSC_0001.NEF", NULL);
  assert_string_equal(_first_source, first);
  g_free(first);
}

static void _a_frame_waits_for_its_sequence_to_end(void **state)
{
  (void)state;
  dt_capture_frame_begin(3, 3);
  dt_capture_frame_file("/in/a.NEF");
  dt_capture_frame_file("/in/b.NEF");
  dt_capture_frame_file("/in/c.NEF");
  dt_capture_frame_imported("/in/a.NEF", 1);
  dt_capture_frame_imported("/in/b.NEF", 2);
  dt_capture_frame_imported("/in/c.NEF", 3);
  assert_int_equal(_merges, 0);
  dt_capture_frame_end(3);
  assert_int_equal(_merges, 1);
}

static void _only_the_colour_shots_are_merged(void **state)
{
  (void)state;
  // R, G, B, IR: the infrared shot is the frame's, and stays out of the merge.
  dt_capture_frame_begin(4, 3);
  dt_capture_frame_file("/in/r.NEF");
  dt_capture_frame_file("/in/g.NEF");
  dt_capture_frame_file("/in/b.NEF");
  dt_capture_frame_file("/in/ir.NEF");
  dt_capture_frame_end(4);
  dt_capture_frame_imported("/in/r.NEF", 1);
  dt_capture_frame_imported("/in/g.NEF", 2);
  dt_capture_frame_imported("/in/b.NEF", 3);
  assert_int_equal(_merges, 0);
  dt_capture_frame_imported("/in/ir.NEF", 4);
  assert_int_equal(_merges, 1);
  assert_int_equal(_merged_count, 3);
  assert_int_equal(_merged[2], 3);
}

static void _a_sequence_short_of_shots_drops_its_frame(void **state)
{
  (void)state;
  dt_capture_frame_begin(3, 3);
  dt_capture_frame_file("/in/a.NEF");
  dt_capture_frame_file("/in/b.NEF");
  dt_capture_frame_end(2);
  dt_capture_frame_imported("/in/a.NEF", 1);
  dt_capture_frame_imported("/in/b.NEF", 2);
  assert_int_equal(_merges, 0);
}

static void _a_raw_not_imported_drops_its_frame(void **state)
{
  (void)state;
  dt_capture_frame_begin(3, 3);
  dt_capture_frame_file("/in/a.NEF");
  dt_capture_frame_file("/in/b.NEF");
  dt_capture_frame_file("/in/c.NEF");
  dt_capture_frame_end(3);
  dt_capture_frame_imported("/in/a.NEF", 1);
  dt_capture_frame_imported("/in/b.NEF", -1);
  dt_capture_frame_imported("/in/c.NEF", 3);
  assert_int_equal(_merges, 0);
}

static void _more_raws_than_shots_drop_the_frame(void **state)
{
  (void)state;
  // A shot from the camera's own button during the sequence: which raws are the colours is unknown.
  dt_capture_frame_begin(3, 3);
  dt_capture_frame_file("/in/a.NEF");
  dt_capture_frame_file("/in/b.NEF");
  dt_capture_frame_file("/in/c.NEF");
  dt_capture_frame_file("/in/d.NEF");
  dt_capture_frame_end(3);
  dt_capture_frame_imported("/in/a.NEF", 1);
  dt_capture_frame_imported("/in/b.NEF", 2);
  dt_capture_frame_imported("/in/c.NEF", 3);
  assert_int_equal(_merges, 0);
}

static void _a_frame_still_importing_is_merged_after_the_next_one_opens(void **state)
{
  (void)state;
  dt_capture_frame_begin(3, 3);
  dt_capture_frame_file("/in/a.NEF");
  dt_capture_frame_file("/in/b.NEF");
  dt_capture_frame_file("/in/c.NEF");
  dt_capture_frame_end(3);
  // The next frame is shot before the survey imports the first.
  dt_capture_frame_begin(3, 3);
  dt_capture_frame_file("/in/d.NEF");
  dt_capture_frame_imported("/in/a.NEF", 1);
  dt_capture_frame_imported("/in/b.NEF", 2);
  dt_capture_frame_imported("/in/c.NEF", 3);
  assert_int_equal(_merges, 1);
  assert_int_equal(_merged[0], 1);
  dt_capture_frame_imported("/in/d.NEF", 4);
  assert_int_equal(_merges, 1);
}

static void _files_outside_a_frame_are_not_followed(void **state)
{
  (void)state;
  dt_capture_frame_begin(3, 3);
  dt_capture_frame_file("/in/a.NEF");
  dt_capture_frame_file("/in/b.NEF");
  dt_capture_frame_file("/in/c.NEF");
  dt_capture_frame_end(3);
  // The merged raw arriving in the watched folder is imported too: it belongs to no frame.
  dt_capture_frame_imported("/in/a-rgb.dng", 50);
  assert_int_equal(_merges, 0);
  dt_capture_frame_imported("/in/a.NEF", 1);
  dt_capture_frame_imported("/in/b.NEF", 2);
  dt_capture_frame_imported("/in/c.NEF", 3);
  assert_int_equal(_merges, 1);
}

static void _no_handler_merges_nothing(void **state)
{
  (void)state;
  dt_capture_frame_set_merge_handler(NULL);
  dt_capture_frame_begin(3, 3);
  dt_capture_frame_file("/in/a.NEF");
  dt_capture_frame_file("/in/b.NEF");
  dt_capture_frame_file("/in/c.NEF");
  dt_capture_frame_end(3);
  dt_capture_frame_imported("/in/a.NEF", 1);
  dt_capture_frame_imported("/in/b.NEF", 2);
  dt_capture_frame_imported("/in/c.NEF", 3);
  assert_int_equal(_merges, 0);
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test_setup_teardown(_a_frame_is_merged_once_its_raws_are_imported, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_a_frame_waits_for_its_sequence_to_end, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_only_the_colour_shots_are_merged, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_a_sequence_short_of_shots_drops_its_frame, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_a_raw_not_imported_drops_its_frame, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_more_raws_than_shots_drop_the_frame, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_a_frame_still_importing_is_merged_after_the_next_one_opens, _setup,
                                    _teardown),
    cmocka_unit_test_setup_teardown(_files_outside_a_frame_are_not_followed, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_no_handler_merges_nothing, _setup, _teardown),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

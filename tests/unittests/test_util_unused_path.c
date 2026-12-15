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

/** dt_util_unused_path(): where a file goes without replacing one already there, as the camera's
 * files and the merged raws of a light's frames do.
 *
 * Checked against the defect: returning `folder/name` without looking fails
 * _a_taken_name_gets_the_next_free_number().
 */

#include "common/utility.h"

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
  *state = g_dir_make_tmp("ansel-unused-path-XXXXXX", NULL);
  return *state ? 0 : -1;
}

static int _teardown(void **state)
{
  char *folder = (char *)*state;
  GDir *dir = g_dir_open(folder, 0, NULL);
  for(const char *entry = dir ? g_dir_read_name(dir) : NULL; entry; entry = g_dir_read_name(dir))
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

static void _assert_path(const char *folder, const char *name, const char *expected)
{
  char *path = dt_util_unused_path(folder, name);
  char *want = g_build_filename(folder, expected, NULL);
  assert_string_equal(path, want);
  g_free(want);
  g_free(path);
}

static void _a_free_name_is_kept(void **state)
{
  _assert_path((const char *)*state, "DSC_0001.NEF", "DSC_0001.NEF");
}

static void _a_taken_name_gets_the_next_free_number(void **state)
{
  const char *folder = (const char *)*state;
  _touch(folder, "DSC_0001.NEF");
  _assert_path(folder, "DSC_0001.NEF", "DSC_0001_1.NEF");
  _touch(folder, "DSC_0001_1.NEF");
  _assert_path(folder, "DSC_0001.NEF", "DSC_0001_2.NEF");
  // The JPEG of the same shot is another file.
  _assert_path(folder, "DSC_0001.JPG", "DSC_0001.JPG");
}

static void _a_name_without_extension_is_numbered_at_its_end(void **state)
{
  const char *folder = (const char *)*state;
  _touch(folder, "capture");
  _assert_path(folder, "capture", "capture_1");
}

static void _only_the_base_name_of_a_path_is_used(void **state)
{
  _assert_path((const char *)*state, "/store_00010001/DCIM/100NZ6__/DSC_0002.NEF", "DSC_0002.NEF");
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test_setup_teardown(_a_free_name_is_kept, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_a_taken_name_gets_the_next_free_number, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_a_name_without_extension_is_numbered_at_its_end, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_only_the_base_name_of_a_path_is_used, _setup, _teardown),
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

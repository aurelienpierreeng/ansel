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

/** The normalization of red, green and blue: what to set after a round of shots, against a simulated
 * camera whose signal is proportional to the level and the exposure time, and clips at white. */

#include "common/light_balance.h"

#include <glib.h>
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
// cmocka.h declares `extern jmp_buf global_expect_assert_env' at file scope without including
// <setjmp.h> itself. Same suppression as test_pipe_cache_policy.c, and for the same reason.
#include <setjmp.h>  // NOLINT(misc-include-cleaner)
#include <cmocka.h>

#ifdef _WIN32
#include "win/main_wrapper.h"
#endif

// Third stops from 1/8192 s to 32 s.
#define SPEEDS 58
static double _speeds[SPEEDS];

static int _setup(void **state)
{
  (void)state;
  for(int k = 0; k < SPEEDS; k++) _speeds[k] = exp2((k - 39) / 3.);
  return 0;
}

/** One round alone, without the one before it. */
static dt_light_balance_outcome_t _next(const dt_light_balance_t *shot, const double signal[3],
                                        const gboolean clipped[3], const double *speeds, const int count,
                                        dt_light_balance_t *next, double *expected)
{
  dt_light_balance_round_t now = { .shot = *shot };
  for(int c = 0; c < 3; c++)
  {
    now.signal[c] = signal[c];
    now.clipped[c] = clipped[c];
  }
  return dt_light_balance_next(&now, NULL, NULL, speeds, count, next, expected);
}

/** A round of shots of the simulated camera: @p gain is the signal of each colour at level 1 for a
 * second, its light proportional to the level plus @p offset, NULL for none. */
static void _shoot_offset(const double gain[3], const double *offset, const dt_light_balance_t *shot,
                          double signal[3], gboolean clipped[3])
{
  for(int c = 0; c < 3; c++)
  {
    const double s = gain[c] * (shot->levels[c] + (offset ? offset[c] : 0.)) * shot->seconds;
    signal[c] = fmin(s, 1.);
    clipped[c] = s >= 1.;
  }
}

static void _shoot(const double gain[3], const dt_light_balance_t *shot, double signal[3], gboolean clipped[3])
{
  _shoot_offset(gain, NULL, shot, signal, clipped);
}

/** Balance from @p start, as the Light module does, and return the last outcome. */
static dt_light_balance_outcome_t _balance_offset(const double gain[3], const double *offset,
                                                  const dt_light_balance_t *start, dt_light_balance_t *end,
                                                  int *rounds)
{
  dt_light_balance_t shot = *start;
  dt_light_balance_round_t now = { 0 };
  dt_light_balance_round_t before = { 0 };
  dt_light_balance_outcome_t outcome = DT_LIGHT_BALANCE_AGAIN;
  int n = 0;
  while(n < 16 && outcome == DT_LIGHT_BALANCE_AGAIN)
  {
    before = now;
    now.shot = shot;
    _shoot_offset(gain, offset, &shot, now.signal, now.clipped);
    double expected = 0.;
    dt_light_balance_t next;
    outcome = dt_light_balance_next(&now, n ? &before : NULL, NULL, _speeds, SPEEDS, &next, &expected);
    if(outcome != DT_LIGHT_BALANCE_TOO_BRIGHT) shot = next;
    n++;
  }
  *rounds = n;
  *end = shot;
  return outcome;
}

static dt_light_balance_outcome_t _balance(const double gain[3], const dt_light_balance_t *start,
                                           dt_light_balance_t *end, int *rounds)
{
  return _balance_offset(gain, NULL, start, end, rounds);
}

static void _balanced_shots_change_nothing(void **state)
{
  (void)state;
  const dt_light_balance_t shot = { { 200, 120, 255 }, 1. / 64. };
  const double signal[3] = { 0.79, 0.80, 0.78 };
  const gboolean clipped[3] = { FALSE, FALSE, FALSE };
  dt_light_balance_t next;
  double expected = 0.;
  assert_int_equal(_next(&shot, signal, clipped, _speeds, SPEEDS, &next, &expected),
                   DT_LIGHT_BALANCE_DONE);
  // A level or three of correction, the weakest left at full power.
  for(int c = 0; c < 3; c++) assert_true(abs(next.levels[c] - shot.levels[c]) <= 4);
  assert_int_equal(next.levels[2], 255);
  assert_true(next.seconds == shot.seconds);
}

static void _the_weakest_colour_stays_at_full_power_and_the_others_match_it(void **state)
{
  (void)state;
  // Blue gives a quarter of red, green half of red.
  const double gain[3] = { 0.04, 0.02, 0.01 };
  const dt_light_balance_t start = { { 255, 255, 255 }, 1. / 250. };
  dt_light_balance_t end;
  int rounds = 0;
  assert_int_equal(_balance(gain, &start, &end, &rounds), DT_LIGHT_BALANCE_DONE);
  assert_true(rounds <= 3);
  // The weakest at full power: the speed, not its level, takes the third of a stop between two speeds.
  assert_int_equal(end.levels[2], 255);
  assert_true(end.levels[2] > end.levels[1] && end.levels[1] > end.levels[0]);
  double signal[3];
  gboolean clipped[3];
  _shoot(gain, &end, signal, clipped);
  for(int c = 0; c < 3; c++)
  {
    assert_true(signal[c] >= DT_LIGHT_BALANCE_FLOOR * (1. - DT_LIGHT_BALANCE_TOLERANCE));
    assert_true(signal[c] <= DT_LIGHT_BALANCE_TARGET * (1. + DT_LIGHT_BALANCE_TOLERANCE));
    assert_true(fabs(signal[c] / signal[2] - 1.) <= DT_LIGHT_BALANCE_TOLERANCE);
  }
}

static void _a_clipped_shot_is_taken_again_two_stops_shorter(void **state)
{
  (void)state;
  const dt_light_balance_t shot = { { 255, 255, 255 }, 1. / 4. };
  const double signal[3] = { 1., 0.5, 0.3 };
  const gboolean clipped[3] = { TRUE, FALSE, FALSE };
  dt_light_balance_t next;
  double expected = 0.;
  assert_int_equal(_next(&shot, signal, clipped, _speeds, SPEEDS, &next, &expected),
                   DT_LIGHT_BALANCE_AGAIN);
  assert_true(fabs(next.seconds - 1. / 16.) < 1e-9);
  assert_memory_equal(next.levels, shot.levels, 3);
}

static void _clipped_at_the_shortest_speed_the_levels_go_down(void **state)
{
  (void)state;
  const dt_light_balance_t shot = { { 255, 200, 100 }, _speeds[0] };
  const double signal[3] = { 1., 1., 1. };
  const gboolean clipped[3] = { TRUE, TRUE, TRUE };
  dt_light_balance_t next;
  double expected = 0.;
  assert_int_equal(_next(&shot, signal, clipped, _speeds, SPEEDS, &next, &expected),
                   DT_LIGHT_BALANCE_AGAIN);
  assert_true(next.seconds == _speeds[0]);
  assert_int_equal(next.levels[0], 64);
  assert_int_equal(next.levels[1], 50);
  assert_int_equal(next.levels[2], 25);
}

static void _clipped_at_the_lowest_settings_is_too_bright(void **state)
{
  (void)state;
  const double gain[3] = { 1e6, 1e6, 1e6 };
  const dt_light_balance_t start = { { 255, 255, 255 }, 1. / 60. };
  dt_light_balance_t end;
  int rounds = 0;
  assert_int_equal(_balance(gain, &start, &end, &rounds), DT_LIGHT_BALANCE_TOO_BRIGHT);
  assert_true(end.seconds == _speeds[0]);
  assert_int_equal(end.levels[0], 1);
}

static void _too_little_light_sets_the_longest_speed_balanced(void **state)
{
  (void)state;
  // At 32 s and full power, blue reaches a tenth of the target; red gives twice blue, green 1.5 times.
  const double blue = DT_LIGHT_BALANCE_TARGET / 10. / 255. / 32.;
  const double gain[3] = { 2. * blue, 1.5 * blue, blue };
  const dt_light_balance_t start = { { 255, 255, 255 }, 1. };
  dt_light_balance_t end;
  int rounds = 0;
  assert_int_equal(_balance(gain, &start, &end, &rounds), DT_LIGHT_BALANCE_TOO_DARK);
  assert_true(end.seconds == _speeds[SPEEDS - 1]);
  assert_int_equal(end.levels[2], 255);
  double signal[3];
  gboolean clipped[3];
  _shoot(gain, &end, signal, clipped);
  // Balanced all the same: red and green brought down to blue.
  assert_true(fabs(signal[0] / signal[2] - 1.) < 0.02);
  assert_true(fabs(signal[1] / signal[2] - 1.) < 0.02);
}

static void _a_colour_too_dark_to_measure_goes_to_full_power(void **state)
{
  (void)state;
  const dt_light_balance_t shot = { { 255, 255, 10 }, 1. / 100. };
  const double signal[3] = { 0.2, 0.3, 0.0001 };
  const gboolean clipped[3] = { FALSE, FALSE, FALSE };
  dt_light_balance_t next;
  double expected = 0.;
  assert_int_equal(_next(&shot, signal, clipped, _speeds, SPEEDS, &next, &expected),
                   DT_LIGHT_BALANCE_AGAIN);
  // Full power, less the difference between the exposure asked and the speed that is at least as long.
  assert_true(next.levels[2] >= 202);
  assert_true(next.seconds > shot.seconds);
}

static void _without_speeds_only_the_levels_change(void **state)
{
  (void)state;
  const dt_light_balance_t shot = { { 128, 128, 128 }, 1. / 30. };
  const double signal[3] = { 0.6, 0.3, 0.4 };
  const gboolean clipped[3] = { FALSE, FALSE, FALSE };
  dt_light_balance_t next;
  double expected = 0.;
  const dt_light_balance_outcome_t outcome = _next(&shot, signal, clipped, NULL, 0, &next, &expected);
  assert_true(next.seconds == shot.seconds);
  // Green, the weakest, goes as high as it can: full power, short of the target.
  assert_int_equal(outcome, DT_LIGHT_BALANCE_TOO_DARK);
  assert_int_equal(next.levels[1], 255);
  // Red half of green's, blue three quarters, to a level.
  assert_true(abs(next.levels[0] - 128) <= 1);
  assert_true(abs(next.levels[2] - 191) <= 1);
  assert_true(expected > 0.7 && expected < 0.8);
}

static void _close_levels_are_set_without_measuring_them(void **state)
{
  (void)state;
  // The second round of a normalization on the scanlight, 2026-12-10, at a speed that cannot be set:
  // its third round measured 239, 135, 73, which gave 0.796, 0.814, 0.785.
  const dt_light_balance_t shot = { { 244, 148, 68 }, 0.5 };
  const double signal[3] = { 0.8089, 0.8710, 0.7419 };
  const gboolean clipped[3] = { FALSE, FALSE, FALSE };
  dt_light_balance_t next;
  double expected = 0.;
  assert_int_equal(_next(&shot, signal, clipped, NULL, 0, &next, &expected), DT_LIGHT_BALANCE_DONE);
  assert_true(next.seconds == shot.seconds);
  // The same proportions as the third round's levels, at the exposure the speed allows.
  assert_true(fabs((double)next.levels[1] / next.levels[0] / (135. / 239.) - 1.) <= 0.02);
  assert_true(fabs((double)next.levels[2] / next.levels[0] / (73. / 239.) - 1.) <= 0.02);
}

static void _far_levels_are_measured_again(void **state)
{
  (void)state;
  // Green a fifth over the target: its level goes down by more than can be trusted.
  const dt_light_balance_t shot = { { 255, 150, 70 }, 0.5 };
  const double signal[3] = { 0.80, 0.96, 0.79 };
  const gboolean clipped[3] = { FALSE, FALSE, FALSE };
  dt_light_balance_t next;
  double expected = 0.;
  assert_int_equal(_next(&shot, signal, clipped, _speeds, SPEEDS, &next, &expected),
                   DT_LIGHT_BALANCE_AGAIN);
}

static void _the_offset_of_each_led_is_read_from_two_rounds(void **state)
{
  (void)state;
  // Offsets of the scanlight's order on 2026-12-10: green's largest. All at full power, 1/20 s, as the
  // second normalization started; balanced in two rounds, six shots, the second's levels set unmeasured.
  const double gain[3] = { 0.0074, 0.0074, 0.016 };
  const double offset[3] = { 10., 52., 17.5 };
  const dt_light_balance_t start = { { 255, 255, 255 }, 0.05 };
  dt_light_balance_t end;
  int rounds = 0;
  assert_int_equal(_balance_offset(gain, offset, &start, &end, &rounds), DT_LIGHT_BALANCE_DONE);
  assert_int_equal(rounds, 2);
  double signal[3];
  gboolean clipped[3];
  _shoot_offset(gain, offset, &end, signal, clipped);
  for(int c = 0; c < 3; c++)
  {
    assert_true(signal[c] >= DT_LIGHT_BALANCE_FLOOR * (1. - DT_LIGHT_BALANCE_TOLERANCE));
    assert_true(signal[c] <= DT_LIGHT_BALANCE_TARGET * (1. + DT_LIGHT_BALANCE_TOLERANCE));
    assert_true(fabs(signal[c] / signal[0] - 1.) <= DT_LIGHT_BALANCE_TOLERANCE);
  }
}

// The offsets the Light module gives, those of the scanlight.
static const double _prior[3] = { 20., 52., 17. };

static void _the_second_round_of_the_light_sets_its_prediction(void **state)
{
  (void)state;
  // A normalization on the scanlight, 2026-12-10: its third round, 208, 132, 73 at 1/2 s, gave 0.795,
  // 0.832, 0.816, and puts the levels set here within 1 % of each other.
  const dt_light_balance_round_t first = { { { 255, 255, 255 }, 0.05 }, { 0.0949, 0.1309, 0.2308 }, { 0 } };
  const dt_light_balance_round_t second = { { { 213, 155, 88 }, 0.5 }, { 0.8125, 0.935, 0.952 }, { 0 } };
  dt_light_balance_t next;
  double expected = 0.;
  assert_int_equal(dt_light_balance_next(&second, &first, _prior, _speeds, SPEEDS, &next, &expected),
                   DT_LIGHT_BALANCE_DONE);
  assert_true(next.seconds < 0.5 && next.seconds > 0.39);
  assert_int_equal(next.levels[0], 255);
  assert_true(abs(next.levels[1] - 159) <= 1);
  assert_true(abs(next.levels[2] - 88) <= 1);
}

static void _a_very_dark_start_goes_to_the_speed_at_once(void **state)
{
  (void)state;
  // The scanlight from 1/320 s, over seven stops under, 2026-12-10.
  const dt_light_balance_round_t dark = { { { 255, 255, 255 }, 1. / 320. }, { 0.0062, 0.0082, 0.0143 }, { 0 } };
  dt_light_balance_t next;
  double expected = 0.;
  assert_int_equal(dt_light_balance_next(&dark, NULL, _prior, _speeds, SPEEDS, &next, &expected),
                   DT_LIGHT_BALANCE_AGAIN);
  assert_true(next.seconds > 0.39 && next.seconds < 0.4);
  assert_int_equal(next.levels[0], 255);
}

static void _one_light_given_as_three_stays_at_one_level(void **state)
{
  (void)state;
  // The white light: its brightest colour given as the three signals.
  const double gain[3] = { 0.03, 0.03, 0.03 };
  const dt_light_balance_t start = { { 100, 100, 100 }, 1. / 8. };
  dt_light_balance_t end;
  int rounds = 0;
  assert_int_equal(_balance(gain, &start, &end, &rounds), DT_LIGHT_BALANCE_DONE);
  assert_true(rounds <= 2);
  for(int c = 0; c < 3; c++) assert_int_equal(end.levels[c], 255);
  const double signal = gain[0] * 255 * end.seconds;
  assert_true(signal >= DT_LIGHT_BALANCE_FLOOR * (1. - DT_LIGHT_BALANCE_TOLERANCE));
  assert_true(signal <= DT_LIGHT_BALANCE_TARGET * (1. + DT_LIGHT_BALANCE_TOLERANCE));
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_balanced_shots_change_nothing),
    cmocka_unit_test(_the_weakest_colour_stays_at_full_power_and_the_others_match_it),
    cmocka_unit_test(_a_clipped_shot_is_taken_again_two_stops_shorter),
    cmocka_unit_test(_clipped_at_the_shortest_speed_the_levels_go_down),
    cmocka_unit_test(_clipped_at_the_lowest_settings_is_too_bright),
    cmocka_unit_test(_too_little_light_sets_the_longest_speed_balanced),
    cmocka_unit_test(_a_colour_too_dark_to_measure_goes_to_full_power),
    cmocka_unit_test(_without_speeds_only_the_levels_change),
    cmocka_unit_test(_close_levels_are_set_without_measuring_them),
    cmocka_unit_test(_far_levels_are_measured_again),
    cmocka_unit_test(_the_offset_of_each_led_is_read_from_two_rounds),
    cmocka_unit_test(_the_second_round_of_the_light_sets_its_prediction),
    cmocka_unit_test(_a_very_dark_start_goes_to_the_speed_at_once),
    cmocka_unit_test(_one_light_given_as_three_stays_at_one_level),
  };
  return cmocka_run_group_tests(tests, _setup, NULL);
}


// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

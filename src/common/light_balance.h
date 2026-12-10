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

/** The normalization of a light's red, green and blue: from what one shot of each colour measures on a
 * spot of the frame, the levels and the shutter speed that make the three give the same signal there,
 * a third to two thirds of a stop under the sensor's white. Pure arithmetic, no device: the Light module
 * shoots, measures, and asks this what to set next, until it says the shots are balanced.
 *
 * The light a level gives is taken as proportional to the level plus an offset of each LED, read from
 * two rounds (a prior until then), and the signal as proportional to the light and the exposure time, as a
 * raw is: the scanlight's light is not proportional to its PWM's duty (doc/scanlight.md). The weakest
 * colour is kept at full power and the two others lowered to match, so that the shutter speed, the
 * same for the three, is as short as it can be. See doc/scanlight.md. */

#ifndef DT_COMMON_LIGHT_BALANCE_H
#define DT_COMMON_LIGHT_BALANCE_H

#include <glib.h>
#include <stdint.h>

/** The most signal aimed at, as a fraction of the sensor's range from black to white: a third of a stop
 * under white, for the rest of the frame to keep some room. The weakest LED is kept at full power, so
 * the signal ends between this and the floor, a third of a stop lower, the step between two speeds of
 * most cameras. */
#define DT_LIGHT_BALANCE_TARGET 0.7937
#define DT_LIGHT_BALANCE_FLOOR 0.6300

/** How far a signal may stray from what is predicted, 4 %, about 0.06 EV: under the floor by more, it
 * is too dark. */
#define DT_LIGHT_BALANCE_TOLERANCE 0.04

typedef enum dt_light_balance_outcome_t
{
  DT_LIGHT_BALANCE_DONE = 0,    // balanced: the next round would set what this one shot, or levels and a
                                // speed close enough to the ones measured to set without measuring them
  DT_LIGHT_BALANCE_AGAIN,       // changed: shoot again, to measure it
  DT_LIGHT_BALANCE_TOO_DARK,    // the weakest colour at full power and the longest speed stays under the
                                // floor: that is set, balanced, but darker
  DT_LIGHT_BALANCE_TOO_BRIGHT   // white still at the shortest speed and the lowest levels: nothing set
} dt_light_balance_outcome_t;

/** The settings of one round of shots: the levels of red, green and blue, 1 to 255, and the shutter
 * speed. */
typedef struct dt_light_balance_t
{
  uint8_t levels[3];
  double seconds;
} dt_light_balance_t;

/** One round as shot and measured. */
typedef struct dt_light_balance_round_t
{
  dt_light_balance_t shot;  // what the three shots were taken with
  double signal[3];         // the mean of each colour on the spot, in the shot of its own LED, black
                            // subtracted, as a fraction of the range from black to white
  gboolean clipped[3];      // whether a photosite of that colour reached white on the spot: its signal
                            // is then not known, and the exposure is lowered by two stops
} dt_light_balance_round_t;

/**
 * @brief What to set after a round of shots.
 *
 * @param now the round just shot.
 * @param before the round before it, NULL for the first: the light of an LED whose level changed
 * enough between the two is read as proportional to the level plus an offset, which the two tell.
 * @param prior the offset of each LED, in levels, taken until the rounds tell it; NULL for none.
 * @param speeds the shutter speeds the camera offers, in seconds, ascending; none when it cannot be set,
 * and only the levels change.
 * @param count how many @p speeds there are.
 * @param next set to what to shoot next, or to set when done.
 * @param expected set to the signal the three colours should give with @p next, as a fraction of the
 * target: between the floor's and 1, lower when too dark.
 */
dt_light_balance_outcome_t dt_light_balance_next(const dt_light_balance_round_t *now,
                                                 const dt_light_balance_round_t *before, const double *prior,
                                                 const double *speeds, const int count, dt_light_balance_t *next, double *expected);

#endif


// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

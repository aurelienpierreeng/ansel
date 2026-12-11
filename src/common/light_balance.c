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

#include "common/light_balance.h"

#include <math.h>

// A signal under this, a thousandth of the range, is noise: how much its LED gives is not known.
#define BALANCE_DARK 1e-3
// The most one round raises the exposure when a colour is too dark to measure: four stops.
#define BALANCE_DARK_STEP 16.
// The most it changes it from measured signals: eight stops, a raw being proportional to the time.
#define BALANCE_MAX_STEP 256.
// The signal both rounds must reach for an offset to be read from them: from signals under 0.02, green's
// came out at 96 levels instead of about 52.
#define BALANCE_OFFSET_SIGNAL 0.05
// How much two rounds' levels of one LED must differ for its offset to be read from them: closer, the
// noise of the two signals outweighs their difference (5 levels apart gave offsets of 13 and 74).
#define BALANCE_OFFSET_SPAN 0.1
// The largest offset taken: more is a measure gone wrong.
#define BALANCE_OFFSET_MAX 128.
// The most a level may change, at the same speed, for its new signal to be set without a shot to
// measure it: by the offset read from two rounds, or proportionally when there is none. See
// doc/scanlight.md for what these were measured on.
#define BALANCE_TRUSTED_OFFSET 1.35
#define BALANCE_TRUSTED 1.12
// The most the speed may change for the new signal to be set without a shot: a stop. A raw is
// proportional to the time; the speeds are the camera's nominal ones.
#define BALANCE_TRUSTED_SPEED 2.

static gboolean _same(const dt_light_balance_t *a, const dt_light_balance_t *b)
{
  return a->levels[0] == b->levels[0] && a->levels[1] == b->levels[1] && a->levels[2] == b->levels[2]
         && a->seconds == b->seconds;
}

/** The shortest speed of @p speeds that is at least @p seconds, else the longest; @p current when
 * there is none to choose. */
static double _speed_for(const double seconds, const double *speeds, const int count, const double current)
{
  if(count <= 0) return current;
  for(int k = 0; k < count; k++)
    if(speeds[k] >= seconds * (1. - 1e-6)) return speeds[k];
  return speeds[count - 1];
}

/** The longest speed of @p speeds that is at most @p seconds, else the shortest; @p current when there
 * is none to choose. */
static double _speed_under(const double seconds, const double *speeds, const int count, const double current)
{
  if(count <= 0) return current;
  for(int k = count - 1; k >= 0; k--)
    if(speeds[k] <= seconds * (1. + 1e-6)) return speeds[k];
  return speeds[0];
}

/** Set @p next to @p levels lit for @p seconds, through the speed that is at least as long and levels
 * lowered for the difference, over full power held at 255. */
static void _expose(const double levels[3], const double seconds, const double *speeds, const int count,
                    const double current, dt_light_balance_t *next)
{
  const double speed = _speed_for(seconds, speeds, count, current);
  double scale = seconds / speed;
  double brightest = 0.;
  for(int c = 0; c < 3; c++) brightest = fmax(brightest, levels[c]);
  if(brightest * scale > 255.) scale = 255. / brightest;
  for(int c = 0; c < 3; c++) next->levels[c] = (uint8_t)CLAMP(round(levels[c] * scale), 1., 255.);
  next->seconds = speed;
}

/** The offset of the light of colour @p c, in levels: the light taken as proportional to the level plus
 * it, read from the signal per second of the two rounds. @p prior when they cannot tell it. */
static double _offset(const dt_light_balance_round_t *now, const dt_light_balance_round_t *before, const int c,
                      const double prior, gboolean *known)
{
  *known = FALSE;
  if(!before || now->clipped[c] || before->clipped[c]) return prior;
  const double ln = now->shot.levels[c];
  const double lb = before->shot.levels[c];
  if(now->signal[c] < BALANCE_OFFSET_SIGNAL || before->signal[c] < BALANCE_OFFSET_SIGNAL
     || fabs(ln - lb) < BALANCE_OFFSET_SPAN * fmax(ln, lb))
    return prior;
  const double sn = now->signal[c] / now->shot.seconds;
  const double sb = before->signal[c] / before->shot.seconds;
  // sn = a (ln + k) and sb = a (lb + k)
  const double k = (sb * ln - sn * lb) / (sn - sb);
  if(!isfinite(k) || (sn - sb) * (ln - lb) <= 0.) return prior;
  *known = TRUE;
  return CLAMP(k, 0., BALANCE_OFFSET_MAX);
}

dt_light_balance_outcome_t dt_light_balance_next(const dt_light_balance_round_t *now,
                                                 const dt_light_balance_round_t *before, const double *prior,
                                                 const double *speeds, const int count, dt_light_balance_t *next, double *expected)
{
  const dt_light_balance_t *shot = &now->shot;
  const double *signal = now->signal;
  *next = *shot;
  *expected = 1.;
  double levels[3];
  for(int c = 0; c < 3; c++) levels[c] = shot->levels[c];

  if(now->clipped[0] || now->clipped[1] || now->clipped[2])
  {
    // How far over white is not known: two stops down, by the speed first.
    _expose(levels, shot->seconds / 4., speeds, count, shot->seconds, next);
    return _same(next, shot) ? DT_LIGHT_BALANCE_TOO_BRIGHT : DT_LIGHT_BALANCE_AGAIN;
  }

  // A colour too dark to measure goes to full power, and the exposure up by the most a round allows.
  gboolean dark = FALSE;
  for(int c = 0; c < 3; c++)
    if(signal[c] < BALANCE_DARK)
    {
      levels[c] = 255.;
      dark = TRUE;
    }
  if(dark)
  {
    _expose(levels, shot->seconds * BALANCE_DARK_STEP, speeds, count, shot->seconds, next);
    if(!_same(next, shot)) return DT_LIGHT_BALANCE_AGAIN;
    // Already at full power and the longest speed.
    *expected = fmin(fmin(signal[0], signal[1]), signal[2]) / DT_LIGHT_BALANCE_TARGET;
    return DT_LIGHT_BALANCE_TOO_DARK;
  }

  // The signal per second each colour gives per level plus its offset, and at full power; the weakest
  // stays at full power and sets the exposure, and the others are lowered to give what it gives.
  double offset[3];
  double gain[3];
  gboolean known[3];
  double full = INFINITY;
  for(int c = 0; c < 3; c++)
  {
    offset[c] = _offset(now, before, c, prior ? prior[c] : 0., &known[c]);
    gain[c] = signal[c] / shot->seconds / (levels[c] + offset[c]);
    full = fmin(full, gain[c] * (255. + offset[c]));
  }
  const double wanted
      = CLAMP(DT_LIGHT_BALANCE_TARGET / full, shot->seconds / BALANCE_MAX_STEP, shot->seconds * BALANCE_MAX_STEP);
  // The longest speed that does not go over the target by more than the tolerance, so that the weakest
  // stays at full power: the signal ends under the target by less than the step between two speeds.
  // Only a speed longer than wanted, the shortest, lowers the weakest too.
  const double speed = _speed_under(wanted * (1. + DT_LIGHT_BALANCE_TOLERANCE), speeds, count, shot->seconds);
  const double rate = full * fmin(wanted * (1. + DT_LIGHT_BALANCE_TOLERANCE), speed) / speed;
  for(int c = 0; c < 3; c++)
    next->levels[c] = (uint8_t)CLAMP(round(rate / gain[c] - offset[c]), 1., 255.);
  next->seconds = speed;

  const double longest = count > 0 ? speeds[count - 1] : shot->seconds;
  if(speed >= longest * (1. - 1e-6) && speed < wanted * (1. - 1e-6)
     && speed * full < DT_LIGHT_BALANCE_FLOOR * (1. - DT_LIGHT_BALANCE_TOLERANCE))
  {
    // Short of light even with the longest speed: balanced, and as bright as it gets. The exposure
    // asked may have been held to the most a round allows: what is expected is then a guess higher than
    // what will be.
    *expected = speed * full / DT_LIGHT_BALANCE_TARGET;
    return DT_LIGHT_BALANCE_TOO_DARK;
  }
  *expected = fmin(speed, wanted * (1. + DT_LIGHT_BALANCE_TOLERANCE)) * full / DT_LIGHT_BALANCE_TARGET;
  // Rounded to the same levels and speed, another round would measure the same; with levels close to
  // the ones measured and a speed within a stop, it would measure what is predicted.
  if(_same(next, shot)) return DT_LIGHT_BALANCE_DONE;
  const double step = next->seconds / shot->seconds;
  gboolean close = step <= BALANCE_TRUSTED_SPEED && step >= 1. / BALANCE_TRUSTED_SPEED;
  for(int c = 0; c < 3; c++)
  {
    const double most = known[c] ? BALANCE_TRUSTED_OFFSET : BALANCE_TRUSTED;
    const double ratio = (double)next->levels[c] / shot->levels[c];
    close = close && ratio <= most && ratio >= 1. / most;
  }
  return close ? DT_LIGHT_BALANCE_DONE : DT_LIGHT_BALANCE_AGAIN;
}


// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

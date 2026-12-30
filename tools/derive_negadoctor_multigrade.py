#!/usr/bin/env python3
#   This file is part of Ansel,
#   Copyright (C) 2026 Guillaume Stutin.
#
#   Ansel is free software: you can redistribute it and/or modify
#   it under the terms of the GNU General Public License as published by
#   the Free Software Foundation, either version 3 of the License, or
#   (at your option) any later version.
#
#   Ansel is distributed in the hope that it will be useful,
#   but WITHOUT ANY WARRANTY; without even the implied warranty of
#   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
#   GNU General Public License for more details.
#
#   You should have received a copy of the GNU General Public License
#   along with Ansel.  If not, see <http://www.gnu.org/licenses/>.
"""Derive negadoctor's Ilford MULTIGRADE papers from their characteristic curves.

Ilford describes MULTIGRADE ("Contrast control for ILFORD MULTIGRADE", 2010) as three emulsions of the same
contrast and the same speed to blue light, sensitised to green in different amounts. Blue light exposes them
together, which prints hard; green light exposes them one after the other, which prints soft; a filter sets
how much of each the paper gets. Through filter F, emulsion i gets the light b_F + k_i g_F, and the paper prints

    D(x; F) = sum_i A_i (1 + erf((x + log10(b_F + k_i g_F) - m) s)) / 2

over its base, x the log exposure. This script fits A_i, k_i (k_0 = 1), m, s and the blue and green light b_F,
g_F of filters 00 to 5 to Ilford's curves of each paper, with the paper's base density as one more parameter.
At a filter the paper is then three normal CDFs of the log exposure, the form negadoctor's other papers take,
centred at m - log10(b_F + k_i g_F).

Below filter 00 it adds filter 000, which Ilford does not make: filter 00's blue with the most green at which the
paper still prints 90 % of its density range 2 log E past its toe, 0.04 above the base. More green leaves the
emulsion that only blue light exposes unexposed, and the paper's black turns grey. The curves do not pin how much
blue filter 00 lets through, so neither do they pin filter 000's light: two fits of the same curves can give
filter 00 a blue of 0.24 or of almost none, and the second has no softer light. Its range, where it exists, came
out at 2.00 log E in each fit tried; the range gained is a shelf in the dark greys, where the curve all but
flattens, not a softer paper.

It also prints each filter's log exposure range as ISO 6846 measures it, between 0.04 above the base and 90 %
of the density range, to compare with the ISO R Ilford gives. The log exposure is counted from the one at which
filter 2 prints the mid grey, 18 % (0.745 D).

Data, in tools/negadoctor_multigrade_curves.json, log exposure and density over the data sheets' axes:
- MULTIGRADE FB CLASSIC, technical data sheet of October 2013: the curves are vector paths on its chart, read
  from the PDF's drawing at the precision of its coordinates;
- MULTIGRADE RC DELUXE (the new emulsion), technical data sheet of October 2020, page 3: the curves are images
  without loss, read from their pixels at 1/129 log exposure and 1/134 D.

Usage:  python3 tools/derive_negadoctor_multigrade.py [--restarts N]
Needs numpy and scipy.
"""
import argparse
import json
import pathlib

import numpy as np
from scipy.optimize import brentq, least_squares
from scipy.special import erf

FILTERS = ['00', '0', '1', '2', '3', '4', '5']
MID_GREY = -np.log10(0.18)


def unpack(p):
    m, ls, la0, la1, la2, lk1, lk2, base = p[:8]
    return (m, np.exp(np.clip(ls, -3, 4)), np.exp([la0, la1, la2]), np.r_[1.0, np.exp([lk1, lk2])], base,
            np.exp(np.clip(p[8:15], -12, 6)), np.exp(np.clip(p[15:22], -12, 6)))


def density(q, f, x):
    """The paper's density over its base through filter f"""
    m, s, A, k, _, b, g = q
    return sum(A[i] * (0.5 + 0.5 * erf((x + np.log10(b[f] + k[i] * g[f]) - m) * s)) for i in range(3))


def fit(points, restarts):
    data = [np.array(points[F]) for F in FILTERS]

    def residuals(p):
        q = unpack(p)
        return np.concatenate([q[4] + density(q, f, d[:, 0]) - d[:, 1] for f, d in enumerate(data)])

    best = None
    for t in range(restarts):
        rng = np.random.default_rng(t)
        p0 = np.r_[rng.uniform(0.5, 3.0), np.log(4.0) + rng.normal(0, 0.3), np.log([0.7, 0.7, 0.7]) + rng.normal(0, 0.2, 3),
                   np.log([0.2, 0.01]) + rng.normal(0, 1, 2), 0.03,
                   np.log([0.3, 0.7, 1.5, 2.4, 3.6, 3.0, 3.0]) + rng.normal(0, 0.5, 7),
                   np.log([10, 8.6, 7.4, 6, 4.5, 0.6, 0.01]) + rng.normal(0, 0.5, 7)]
        try:
            r = least_squares(residuals, p0, max_nfev=6000)
        except (ValueError, FloatingPointError):
            continue
        if best is None or r.cost < best.cost:
            best = r
    q = unpack(best.x)
    worst = [np.abs(q[4] + density(q, f, d[:, 0]) - d[:, 1]).max() for f, d in enumerate(data)]
    return q, np.sqrt(np.mean(best.fun ** 2)), worst


def log_exposure(q, f, D):
    return brentq(lambda x: density(q, f, x) - D, -20.0, 20.0)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--restarts', type=int, default=30)
    args = ap.parse_args()
    papers = json.loads((pathlib.Path(__file__).parent / 'negadoctor_multigrade_curves.json').read_text())
    for name, points in papers.items():
        q, rms, worst = fit(points, args.restarts)
        m, s, A, k, base, b, g = q
        dmax = A.sum()
        # filter 000: filter 00's blue, its green raised until the black 2 log E past the toe falls to 90 %
        def black_past_toe(green):
            soft = (m, s, A, k, base, b[:1], np.array([green]))
            return density(soft, 0, log_exposure(soft, 0, 0.04) + 2.0) - 0.9 * dmax
        # Ilford's curves do not pin how much blue filter 00 lets through: a fit where it lets none has no softer
        # light, and its filter 000 is filter 00
        soft_green = g[0]
        if black_past_toe(g[0]) > 0.0 > black_past_toe(100.0 * g[0]):
            soft_green = brentq(black_past_toe, g[0], 100.0 * g[0])
        else:
            print('// %s: filter 00 lets almost no blue through in this fit, filter 000 is filter 00' % name)
        b, g = np.r_[b[0], b], np.r_[soft_green, g]
        q = (m, s, A, k, base, b, g)
        # the log exposure range of each filter, and the origin: filter 2's mid grey
        R = np.array([log_exposure(q, f, 0.9 * dmax) - log_exposure(q, f, 0.04) for f in range(8)])
        origin = log_exposure(q, 4, MID_GREY)
        print('// %s: rms %.4f D, worst per filter %s, base %.3f D, D max %.3f over it' % (
            name, rms, ' '.join('%.3f' % w for w in worst), base, dmax))
        print('//   log exposure range per filter %s' % ' '.join('%.2f' % r for r in R))
        print('{ .amplitude = { %s }, .green = { %s }, .center = %.7ff, .scale = %.7ff,' % (
            ', '.join('%.7ff' % a for a in A), ', '.join('%.7ff' % v for v in k), m - origin, s))
        print('  .blue_light = { %s },' % ', '.join('%.7ff' % v for v in b))
        print('  .green_light = { %s } },' % ', '.join('%.7ff' % v for v in g))


if __name__ == '__main__':
    main()

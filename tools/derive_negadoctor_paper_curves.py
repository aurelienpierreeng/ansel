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
"""Derive the tone curve of negadoctor v2's print papers from spektrafilm's paper profiles.

With a paper, negadoctor prints each channel through the paper's characteristic curve: the density of a neutral
as a function of the log exposure the paper receives. A paper profile holds one curve per layer, the amount of
its dye against the log exposure, and the spectral density of each dye. Their densities add in each wavelength,
so the neutral's density is that of the three dyes together, seen under D50 with the paper white as the white:
the visual density e of a grey, which is what negadoctor's paper matrices take in each channel (a neutral of
channel density e has the luminance 10^-e). The layers' exposures are balanced so that a mid grey (L* 50) prints
neutral, as a printer's filtration does.

That curve is fitted with three normal CDFs, the form spektrafilm fits each layer with:

    e(x) = sum_k A_k (1 + erf((x - m_k) s_k)) / 2,    s_k = 1 / (sigma_k sqrt(2))

with x the log exposure from the one that prints the mid grey, 18 % (0.745 D).

The generic paper's curve is the mean of the six papers' neutral curves (the print films left out), each taken
at the same log exposure from its mid grey, so that it prints the mid grey there too.

Data: spektrafilm by Andrea Volpato (https://github.com/andreavolpato/spektrafilm), profiles licensed under
CC BY-SA 4.0: `log_exposure`, `density_curves` and `channel_density`. What this script writes is an adaptation
of them, licensed under the GPL v3 as CC BY-SA 4.0 allows; the profiles are not copied into Ansel.

Ilfochrome Classic (Cibachrome), the positive paper a slide prints on, has no published curve. Ilford's data sheet
for CL M.1K (TDS 302, November 1992) gives three figures: a density range of 2.10, a slope of 1.20 in the midtones
and a copy range of 2.00 log exposure, between densities it does not give. --ilfochrome reads that range two ways:
from 2 % to 98 % of D max, and between the points ISO 6846 measures a black and white paper's log exposure range
at, 0.04 above D min and 90 % of the density range. A logistic cannot meet the slope and the first reading, its
slope at 1.20 spreading it over 3.4 log exposure between those points, so --ilfochrome builds

    e(x) = DMAX (1/2 - u / (2 (1 + |u|^p)^(1/p))),    u = 2 · 1.20 / DMAX · x

linear in the middle, p chosen for the copy range: the first reading gives a short toe and shoulder, the second
softer ones. It fits each with the same three CDFs, whose widths are negative: the paper falls with the exposure.
x is from the log exposure that prints half of D max; negadoctor places the slide's white itself.

Usage:  python3 tools/derive_negadoctor_paper_curves.py <spektrafilm>/src/spektrafilm/data/profiles [--ilfochrome]
        python3 tools/derive_negadoctor_paper_curves.py --ilfochrome
Needs numpy, scipy and colour-science.
"""
import argparse
import json
import pathlib
import warnings

import numpy as np

warnings.filterwarnings("ignore")
import colour  # noqa: E402
from scipy.optimize import brentq, least_squares  # noqa: E402
from scipy.special import erf  # noqa: E402

PAPERS = {
    "DT_NEGADOCTOR_PAPER_KODAK_ENDURA_PREMIER": "kodak_endura_premier",
    "DT_NEGADOCTOR_PAPER_KODAK_PORTRA_ENDURA": "kodak_portra_endura",
    "DT_NEGADOCTOR_PAPER_FUJICOLOR_CRYSTAL_ARCHIVE": "fujifilm_crystal_archive_typeii",
    "DT_NEGADOCTOR_PAPER_KODAK_VISION_2383": "kodak_2383",
    "DT_NEGADOCTOR_PAPER_KODAK_VISION_PREMIER_2393": "kodak_2393",
    "DT_NEGADOCTOR_PAPER_KODAK_SUPRA_ENDURA": "kodak_supra_endura",
    "DT_NEGADOCTOR_PAPER_KODAK_ULTRA_ENDURA": "kodak_ultra_endura",
    "DT_NEGADOCTOR_PAPER_KODAK_EKTACOLOR_EDGE": "kodak_ektacolor_edge",
}
OTHER_NAMES = {"DT_NEGADOCTOR_PAPER_GENERIC": "generic paper",
               "DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC": "Ilfochrome Classic",
               "DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC_SOFT": "Ilfochrome Classic, soft toe and shoulder"}
OBSERVER = "CIE 1931 2 Degree Standard Observer"
D50_XY = colour.CCS_ILLUMINANTS[OBSERVER]["D50"]
GREY = -np.log10(0.18)
# the papers whose mean curve the generic paper takes: the print films are projected, not viewed as a paper
GENERIC_OF = ("DT_NEGADOCTOR_PAPER_KODAK_ENDURA_PREMIER", "DT_NEGADOCTOR_PAPER_KODAK_PORTRA_ENDURA",
              "DT_NEGADOCTOR_PAPER_FUJICOLOR_CRYSTAL_ARCHIVE", "DT_NEGADOCTOR_PAPER_KODAK_SUPRA_ENDURA",
              "DT_NEGADOCTOR_PAPER_KODAK_ULTRA_ENDURA", "DT_NEGADOCTOR_PAPER_KODAK_EKTACOLOR_EDGE")


def neutral_curve(profile):
    """(log exposure, visual density of the neutral above the paper white)"""
    data = json.loads(profile.read_text())["data"]
    wl = np.array(data["wavelengths"], float)
    dyes = np.array(data["channel_density"], float)
    known = np.all(np.isfinite(dyes), 1)
    wl, dyes = wl[known], dyes[known]
    shape = colour.SpectralShape(wl[0], wl[-1], wl[1] - wl[0])
    cmf = colour.MSDS_CMFS[OBSERVER].copy().align(shape).values
    light = colour.SDS_ILLUMINANTS["D50"].copy().align(shape).values
    white = light @ cmf

    log_exposure = np.array(data["log_exposure"], float)
    layers = np.array(data["density_curves"], float)
    known = np.all(np.isfinite(layers), 1)
    log_exposure, layers = log_exposure[known], layers[known] - layers[known].min(0)

    def xyz(amounts):
        return (10.0 ** -(np.atleast_2d(amounts) @ dyes.T) * light) @ cmf / white[1]

    def amounts(x, shift):
        return np.stack([np.interp(x + shift[c], log_exposure, layers[:, c]) for c in range(3)], -1)

    # the filtration: the red and blue layers' exposure shifts that print a mid grey neutral
    mid = np.array([log_exposure[np.argmin(abs(layers.mean(1) - GREY))]])
    def tint(rb):
        return colour.XYZ_to_Lab(xyz(amounts(mid, [rb[0], 0.0, rb[1]])), D50_XY)[0, 1:]
    rb = least_squares(tint, [0.0, 0.0]).x
    shift = np.array([rb[0], 0.0, rb[1]])

    x = np.linspace(log_exposure.min() + 0.5, log_exposure.max() - 0.5, 600)
    e = -np.log10(xyz(amounts(x, shift))[:, 1])
    return x - np.interp(GREY, e, x), e


def cdfs(x, th):
    return sum(th[3 * k] * 0.5 * (1.0 + erf((x - th[3 * k + 1]) * th[3 * k + 2])) for k in range(3))


def fit(x, e, falls=False):
    best = None
    for sigma in (0.15, 0.25, 0.35):
        s = 1.0 / (sigma * np.sqrt(2.0)) * (-1.0 if falls else 1.0)
        th0 = [e.max() / 3, -0.4, s, e.max() / 3, 0.0, s, e.max() / 3, 0.4, s]
        # positive amplitudes, and positive widths when the curve rises with the exposure, from the white to D max;
        # negative on a positive paper, which falls from D max to the white
        lo = [0.0, -np.inf, -np.inf if falls else 1e-3] * 3
        hi = [np.inf, np.inf, -1e-3 if falls else np.inf] * 3
        r = least_squares(lambda th: cdfs(x, th) - e, th0, bounds=(lo, hi))
        if best is None or r.cost < best.cost:
            best = r
    th = best.x.reshape(3, 3)
    th = th[np.argsort(th[:, 1])]
    return th.ravel()


def ilfochrome_curve(soft=False, d_max=2.10, slope=1.20, copy_range=2.00):
    """(log exposure from half D max, visual density) of Ilfochrome Classic, from Ilford's three figures, the copy
    range read from 2 % to 98 % of D max, or, soft, from 0.04 above D min to 90 % of the density range (ISO 6846)"""
    g = 2.0 * slope / d_max

    def u_at(f, p):
        """|u| where the curve is a fraction f of D max from its nearer end"""
        w = 1.0 - 2.0 * f
        return w / (1.0 - w ** p) ** (1.0 / p)

    if soft:
        span = lambda p: (u_at(0.04 / d_max, p) + u_at(0.10, p)) / g
    else:
        span = lambda p: 2.0 * u_at(0.02, p) / g
    p = brentq(lambda p: span(p) - copy_range, 1.01, 50.0)
    x = np.linspace(-3.0, 3.0, 1201)
    u = g * x
    print(f"// Ilfochrome Classic{', soft' if soft else ''}: toe and shoulder exponent p {p:.3f}")
    return x, d_max * (0.5 - 0.5 * u / (1.0 + np.abs(u) ** p) ** (1.0 / p))


def generic_curve(curves):
    """The mean of the papers' neutral curves, over the log exposures they all cover."""
    x = np.linspace(max(curves[k][0].min() for k in GENERIC_OF), min(curves[k][0].max() for k in GENERIC_OF), 600)
    return x, np.mean([np.interp(x, *curves[k]) for k in GENERIC_OF], 0)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("profiles", type=pathlib.Path, nargs="?", help="spektrafilm's data/profiles")
    ap.add_argument("--ilfochrome", action="store_true", help="also the positive Ilfochrome Classic, from its figures")
    args = ap.parse_args()
    rows = []
    curves = {}
    if args.profiles is not None:
        curves = {key: neutral_curve(args.profiles / f"{stock}.json") for key, stock in PAPERS.items()}
        curves["DT_NEGADOCTOR_PAPER_GENERIC"] = generic_curve(curves)
    if args.ilfochrome:
        curves["DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC"] = ilfochrome_curve()
        curves["DT_NEGADOCTOR_PAPER_ILFOCHROME_CLASSIC_SOFT"] = ilfochrome_curve(soft=True)
    for key, (x, e) in curves.items():
        stock = PAPERS.get(key, OTHER_NAMES.get(key))
        falls = "ILFOCHROME" in key
        th = fit(x, e, falls)
        used = (e > 0.005) & (e < e.max() - 0.005)
        err = cdfs(x, th) - e
        xs = np.linspace(-3.0, 3.0, 6001)
        ys = cdfs(xs, th)
        order = np.argsort(ys) if falls else slice(None)
        at = lambda d: np.interp(d, ys[order], xs[order])
        # the exposure range is ISO 6846's, from 0.04 above the white to 90 % of D max
        span = abs(at(0.9 * e.max()) - at(0.04))
        slope = (cdfs(0.01, th) - cdfs(-0.01, th)) / 0.02
        span98 = f", from 2 % to 98 % {abs(at(0.98 * e.max()) - at(0.02 * e.max())):.2f}" if falls else ""
        print(f"// {stock}: D max {e.max():.2f}, exposure range {span:.2f}{span98}, slope at grey {slope:.2f}, "
              f"fit rms {np.sqrt((err[used] ** 2).mean()):.4f} D, max {abs(err[used]).max():.4f} D")
        a, m, s = th[0::3], th[1::3], th[2::3]
        fmt = lambda v: ", ".join(f"{t:.7f}f" for t in v)
        rows.append(f"  [{key}] = {{ {{ {fmt(a)} }},\n    {{ {fmt(m)} }},\n    {{ {fmt(s)} }} }},")
    print("\n".join(rows))


if __name__ == "__main__":
    main()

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

Usage:  python3 tools/derive_negadoctor_paper_curves.py <spektrafilm>/src/spektrafilm/data/profiles
Needs numpy, scipy and colour-science.
"""
import argparse
import json
import pathlib
import warnings

import numpy as np

warnings.filterwarnings("ignore")
import colour  # noqa: E402
from scipy.optimize import least_squares  # noqa: E402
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


def fit(x, e):
    best = None
    for sigma in (0.15, 0.25, 0.35):
        s = 1.0 / (sigma * np.sqrt(2.0))
        th0 = [e.max() / 3, -0.4, s, e.max() / 3, 0.0, s, e.max() / 3, 0.4, s]
        # positive amplitudes and widths: the curve rises with the exposure, from the white to D max
        lo = [0.0, -np.inf, 1e-3] * 3
        r = least_squares(lambda th: cdfs(x, th) - e, th0, bounds=(lo, [np.inf] * 9))
        if best is None or r.cost < best.cost:
            best = r
    th = best.x.reshape(3, 3)
    th = th[np.argsort(th[:, 1])]
    return th.ravel()


def generic_curve(curves):
    """The mean of the papers' neutral curves, over the log exposures they all cover."""
    x = np.linspace(max(curves[k][0].min() for k in GENERIC_OF), min(curves[k][0].max() for k in GENERIC_OF), 600)
    return x, np.mean([np.interp(x, *curves[k]) for k in GENERIC_OF], 0)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("profiles", type=pathlib.Path, help="spektrafilm's data/profiles")
    args = ap.parse_args()
    rows = []
    curves = {key: neutral_curve(args.profiles / f"{stock}.json") for key, stock in PAPERS.items()}
    curves["DT_NEGADOCTOR_PAPER_GENERIC"] = generic_curve(curves)
    for key, (x, e) in curves.items():
        stock = PAPERS.get(key, "generic paper")
        th = fit(x, e)
        used = (e > 0.005) & (e < e.max() - 0.005)
        err = cdfs(x, th) - e
        xs = np.linspace(-3.0, 3.0, 6001)
        ys = cdfs(xs, th)
        span = np.interp(0.9 * e.max(), ys, xs) - np.interp(0.04, ys, xs)
        slope = (cdfs(0.01, th) - cdfs(-0.01, th)) / 0.02
        print(f"// {stock}: D max {e.max():.2f}, exposure range {span:.2f}, slope at grey {slope:.2f}, "
              f"fit rms {np.sqrt((err[used] ** 2).mean()):.4f} D, max {abs(err[used]).max():.4f} D")
        a, m, s = th[0::3], th[1::3], th[2::3]
        fmt = lambda v: ", ".join(f"{t:.7f}f" for t in v)
        rows.append(f"  [{key}] = {{ {{ {fmt(a)} }},\n    {{ {fmt(m)} }},\n    {{ {fmt(s)} }} }},")
    print("\n".join(rows))


if __name__ == "__main__":
    main()

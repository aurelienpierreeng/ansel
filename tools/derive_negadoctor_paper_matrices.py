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
"""Derive the colour of negadoctor v2's print papers from their dyes' spectral densities.

A colour paper is three dyes, cyan, magenta and yellow, each one controlled by one channel of the print
exposure. Their densities add in each wavelength, and none of them absorbs only its own third of the
spectrum, so the colour a print shows is not the three channels taken as the primaries of an RGB space.
Taken as Rec. 2020's, which is what negadoctor did, the print is far more saturated than any paper.

The exact model is spectral: transmittance T(λ) = 10^-(Σ amount · dye(λ)), seen under D50, the light prints
are viewed under and Ansel's working white. This script computes it for the paper's dyes and fits what
negadoctor computes per pixel in its place:

    D_out = M · D_print,  print = 10^-D_out,  XYZ = P · print

where D_print are the three channel densities of the print, M a 3 × 3 whose rows sum to 1 (a neutral stays
neutral and keeps its density) and P the primaries of the RGB the print is rendered in, white at D50. The
dyes' cross absorptions add in density, which a 3 × 3 there follows and a 3 × 3 in linear RGB does not.

The reference is media-relative: the paper white is the white, and a neutral of channel density e has the
luminance 10^-e, as negadoctor's tone controls assume. The END weights make a density of 1 in each channel a
visual neutral, and one shaper on the three channels keeps the gray axis at that luminance.

The fit minimises CIEDE2000 on dye densities around the gray axis (levels 0.3 to 2.25 D, up to 0.9 D off
it), and the report checks it on a second draw.

Data: the spectral dye densities in NegPy's scripts/print_dyes (https://github.com/marcinz606/NegPy, GPL v3).
Its E-4021 and Vision Premier 2393 curves derive from spektrafilm by Andrea Volpato (CC BY-SA 4.0); E-4070,
Vision 2383 and Fujicolor AF3-198E were read from Kodak's and Fujifilm's data sheets. The papers NegPy does not
have, Ultra Endura and Ektacolor Edge, take the `channel_density` of spektrafilm's own profiles
(https://github.com/andreavolpato/spektrafilm, CC BY-SA 4.0); what this script writes from them is an adaptation,
licensed under the GPL v3 as CC BY-SA 4.0 allows. A print film is projected, not viewed under D50; it is rendered
as the papers, its clear base as the white. The data are not copied into Ansel, only the matrices derived from them.

The generic paper is no paper: it takes the mean of the six papers' matrices rendered in Rec. 2020 (Portra and
Supra Endura share their dyes, the print films are left out), then takes out of each dye, each column, its
smallest density, the part of it that is neutral, and scales the rows back to sum to 1. A density added to the
three channels alike only darkens, so each dye shows the chromaticities of the mean's, lighter, and reaches the
edge of Rec. 2020: one of its channels stays at density 0, and taking more out would make it negative. A two-dye
color reaches it only where both dyes have their zero in the same channel; the others keep a neutral part, which
no 3 x 3 with these hues can take out.

Ilfochrome Classic (Cibachrome), the positive paper a slide prints on: Ilford's technical data sheets of November
1992 give the spectral densities of its dyes, normalised to each peak, the same on the four papers they describe
(TDS 300, 302, 303 and 304: CP H.1M, CL M.1K, CP M.1M and CP M.44M) within 0.016. The figure is drawn as vectors:
tools/negadoctor_ilfochrome_classic_dyes.csv has CL M.1K's, from the coordinates of its three curves calibrated on
its axes' ticks, in NegPy's CSV columns (wavelength_nm, cyan, magenta, yellow), 400 to 720 nm, and --ilfochrome
reads that file unless given another.

Usage:  python3 tools/derive_negadoctor_paper_matrices.py <NegPy>/scripts/print_dyes \
            --spektrafilm <spektrafilm>/src/spektrafilm/data/profiles [--ilfochrome [<dyes.csv>]]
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

PAPERS = {
    "kodak_endura_premier": ("kodak_ra4_e4070.csv", "Kodak Professional Endura Premier (E-4070)"),
    "kodak_portra_endura": ("kodak_ra4_e4021.csv", "Kodak Professional Portra and Supra Endura (E-4021)"),
    "fujicolor_crystal_archive": ("fujicolor_ca_af3_198e.csv", "Fujicolor Crystal Archive (AF3-198E)"),
    "kodak_vision_2383": ("kodak_2383_h1_2383.csv", "Kodak Vision Color Print Film 2383 (H-1-2383)"),
    "kodak_vision_premier_2393": ("kodak_2393_h1_2393.csv", "Kodak Vision Premier Color Print Film 2393 (H-1-2393t)"),
    "kodak_ultra_endura": ("kodak_ultra_endura.json", "Kodak Professional Ultra Endura (spektrafilm)"),
    "kodak_ektacolor_edge": ("kodak_ektacolor_edge.json", "Kodak Ektacolor Edge (spektrafilm)"),
}
SHAPE = colour.SpectralShape(400, 700, 5)
WL = np.arange(400, 701, 5.0)
D50_XY = colour.CCS_ILLUMINANTS["CIE 1931 2 Degree Standard Observer"]["D50"]
OUTPUTS = ("ITU-R BT.2020", "Adobe RGB (1998)", "sRGB", "fitted")
# the papers' weights in the generic paper's mean: Portra's dyes are Supra Endura's too
GENERIC_OF = {"kodak_endura_premier": 1, "kodak_portra_endura": 2, "fujicolor_crystal_archive": 1,
              "kodak_ultra_endura": 1, "kodak_ektacolor_edge": 1}


def primaries_to_xyz_d50(xy):
    """RGB -> XYZ for primaries xy, white at D50, as an ICC profile's matrix is."""
    return colour.normalised_primary_matrix(np.asarray(xy).reshape(3, 2), D50_XY)


def standard_primaries(name):
    """A standard RGB's primaries, adapted to D50 by Bradford as an ICC profile carries them."""
    space = colour.RGB_COLOURSPACES[name]
    cat = colour.adaptation.matrix_chromatic_adaptation_VonKries(
        colour.xy_to_XYZ(space.whitepoint), colour.xy_to_XYZ(D50_XY), "Bradford")
    return colour.XYZ_to_xy((cat @ space.matrix_RGB_to_XYZ).T)


def load_dyes(path):
    """The cyan, magenta and yellow spectral densities on WL, from a NegPy CSV or a spektrafilm profile."""
    if path.suffix == ".json":
        data = json.loads(path.read_text())["data"]
        wl, dens = np.array(data["wavelengths"], float), np.array(data["channel_density"], float)
        known = np.all(np.isfinite(dens), 1)
        return np.stack([np.interp(WL, wl[known], dens[known, c]) for c in range(3)], 1)
    a = np.genfromtxt(path, delimiter=",", names=True)
    return np.stack([np.interp(WL, a["wavelength_nm"], a[k]) for k in ("cyan", "magenta", "yellow")], 1)


def spectral_paper(path):
    """(channel densities -> XYZ D50, media-relative), with the END weights and the gray shaper."""
    dyes = load_dyes(path)
    cmf = colour.MSDS_CMFS["CIE 1931 2 Degree Standard Observer"].copy().align(SHAPE).values
    light = colour.SDS_ILLUMINANTS["D50"].copy().align(SHAPE).values
    white = light @ cmf

    def xyz(amounts):
        return (10.0 ** -(amounts @ dyes.T) * light) @ cmf / white[1]

    def lab(x):
        return colour.XYZ_to_Lab(x, D50_XY)

    # END weights: amount w of each dye together is a neutral of density 1
    w, target = np.ones(3), [lab(colour.xy_to_XYZ(D50_XY) * 0.1)[0], 0.0, 0.0]
    for _ in range(50):
        f0 = lab(xyz(w)) - target
        jac = np.stack([(lab(xyz(w + h)) - target - f0) / 1e-6 for h in np.eye(3) * 1e-6], 1)
        w = w - np.linalg.solve(jac, f0)
    # one shaper on the three channels: Y(xyz(w f(e))) = 10^-e on the gray axis
    g = np.linspace(0.0, 4.0, 801)
    lo, hi = np.zeros_like(g), np.full_like(g, 20.0)
    for _ in range(60):
        mid = (lo + hi) / 2
        dark = xyz(mid[:, None] * w)[:, 1] < 10.0 ** -g
        hi, lo = np.where(dark, mid, hi), np.where(dark, lo, mid)
    shaper = (lo + hi) / 2
    return lambda e: xyz(np.interp(e, g, shaper) * w)


def samples(seed, n=3000, top=3.0, radius=0.9):
    """Channel densities around the gray axis, levels 10-75 % of top, up to radius off it."""
    rng = np.random.default_rng(seed)
    level = rng.uniform(0.10, 0.75, (n, 1)) * top
    d = rng.normal(size=(n, 3))
    d -= d.mean(1, keepdims=True)
    d /= np.linalg.norm(d, axis=1, keepdims=True)
    return np.clip(level + rng.uniform(0.0, radius, (n, 1)) * d, 0.0, top)


def rows(p):
    m = np.eye(3)
    m[~np.eye(3, dtype=bool)] = p[:6]
    return m / m.sum(1, keepdims=True)


def model(p, e, xy):
    return (10.0 ** -(e @ rows(p).T)) @ primaries_to_xyz_d50(xy).T


def de2000(a, b):
    return colour.delta_E(colour.XYZ_to_Lab(a, D50_XY), colour.XYZ_to_Lab(b, D50_XY), method="CIE 2000")


def fit(reference, output):
    e_fit, e_test = samples(1), samples(2)
    ref_fit, ref_test = reference(e_fit), reference(e_test)
    if output == "fitted":
        xy0 = standard_primaries("Adobe RGB (1998)").ravel()
        res = lambda p: de2000(ref_fit, model(p, e_fit, p[6:]))
        p = least_squares(res, np.concatenate([np.zeros(6), xy0]), diff_step=1e-4).x
        xy = p[6:].reshape(3, 2)
    else:
        xy = standard_primaries(output)
        p = least_squares(lambda p: de2000(ref_fit, model(p, e_fit, xy)), np.zeros(6), diff_step=1e-4).x
    d = de2000(ref_test, model(p, e_test, xy))
    ident = de2000(ref_test, model(np.zeros(6), e_test, xy))
    return rows(p), xy, d, ident


def widened(m):
    """The matrix less each dye's neutral part, its column's smallest density, its rows summing to 1 again."""
    neutral = m.min(0)
    return (m - neutral) / (1.0 - neutral.sum()), neutral


def c_matrix(m, indent="  "):
    return ",\n".join(f"{indent}{{ {', '.join(f'{v: .7f}f' for v in r)} }}" for r in m)


ILFOCHROME_DYES = pathlib.Path(__file__).resolve().parent / "negadoctor_ilfochrome_classic_dyes.csv"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("dyes", type=pathlib.Path, nargs="?", help="NegPy's scripts/print_dyes")
    ap.add_argument("--spektrafilm", type=pathlib.Path, help="spektrafilm's data/profiles, for the papers NegPy lacks")
    ap.add_argument("--ilfochrome", type=pathlib.Path, nargs="?", const=ILFOCHROME_DYES,
                    help="Ilfochrome Classic's dyes, from its data sheet (default: the CSV next to this script)")
    ap.add_argument("--outputs", nargs="*", default=list(OUTPUTS), help="the RGBs to render the print in")
    args = ap.parse_args()
    rec2020 = {}
    papers = dict(PAPERS)
    if args.ilfochrome is not None:
        papers["ilfochrome_classic"] = (str(args.ilfochrome.resolve()), "Ilfochrome Classic (CL M.1K)")
    for key, (data, name) in papers.items():
        if data.endswith(".json") and args.spektrafilm is None:
            print(f"\n== {name} ({key}): skipped, needs --spektrafilm")
            continue
        if not data.endswith(".json") and args.dyes is None and key != "ilfochrome_classic":
            print(f"\n== {name} ({key}): skipped, needs NegPy's print_dyes")
            continue
        reference = spectral_paper((args.spektrafilm if data.endswith(".json") else args.dyes or pathlib.Path()) / data)
        print(f"\n== {name} ({key})")
        for output in args.outputs:
            m, xy, d, ident = fit(reference, output)
            if output == "ITU-R BT.2020":
                rec2020[key] = m
            print(f"  rendered in {output:17s} CIEDE2000 to the spectral print: mean {d.mean():.2f}, p95 "
                  f"{np.percentile(d, 95):.2f}, max {d.max():.2f}   (without the 3x3: mean {ident.mean():.2f}, "
                  f"p95 {np.percentile(ident, 95):.2f})")
            print(f"    density 3x3:\n{c_matrix(m, '      ')}")
            if output == "fitted":
                print(f"    primaries xy: {np.round(xy, 4).tolist()}")
            print(f"    print RGB -> XYZ D50:\n{c_matrix(primaries_to_xyz_d50(xy), '      ')}")
    if all(key in rec2020 for key in GENERIC_OF):
        mean = sum(n * rec2020[key] for key, n in GENERIC_OF.items()) / sum(GENERIC_OF.values())
        m, neutral = widened(mean)
        print(f"\n== generic paper, rendered in ITU-R BT.2020: the papers' mean, determinant {np.linalg.det(mean):.3f}, "
              f"less its dyes' neutral parts {np.round(neutral, 4).tolist()}, determinant {np.linalg.det(m):.3f}")
        print(f"    density 3x3:\n{c_matrix(m, '      ')}")
    else:
        print("\n== generic paper: skipped, needs every paper rendered in ITU-R BT.2020")


if __name__ == "__main__":
    main()

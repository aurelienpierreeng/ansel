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
"""Derive the colour of a slide scanned under narrow-band RGB LEDs, for negadoctor's slide mode.

A slide is seen as the light through it: under D50, its transmittance T(λ) = 10^-(Σ amount · dye(λ)). A scan
under three narrow LEDs reads three channel densities, each the film's density in one narrow band. Shown as the
primaries of an RGB, as the slide mode shows them, that is not the colour the eye sees: the eye sees the tail of
each dye outside the band the LED reads, the magenta in the red above all. A white light scan does not have the
problem, the camera's input profile sees the dyes as colours; this script is for LED scans only.

It fits what negadoctor computes per pixel in its place, the same model as the papers':

    D_out = M · (g · D_scan),  shown = 10^-D_out in Rec. 2020 primaries, white at D50

g are the gains the neutral wand sets, which make the film's D50 neutral read equal densities in the three
channels, and M a 3 × 3 whose rows sum to 1, so that equal densities stay neutral and keep their density: the
neutral wands and the white point keep their meaning. The film base, the clear film, is the white.

The LEDs are Gaussians, their peaks and widths given on the command line. negadoctor has one table per light,
indexed by its `dt_scan_lightsource_t`:

- the Scanlight, v4 and big (jackw01, Honglitronic HL-AS-2835D15FC red, Tongjia TJ-S2835UG5W8TLC2G green and
  TJ-S2835UG5W8TLC6B blue): the defaults, 665, 525 and 455 nm, their widths, which no data sheet found gives,
  25 nm;
- CineStill's CS-LITE+: --led 626 538 460 --fwhm 25 27 27, read from a published spectrometer plot of it;
- Cute New Design's RGB lights: --led 650 540 450, their published peaks, 25 nm wide;
- Tone Photographic's toneScan RGB System: --led 660 530 448, its published peaks, 25 nm wide.

The matrices change with the LEDs, the green's peak the most and the red's the least: measure them if you can.

The fit minimises CIEDE2000 on dye amounts around the film's neutral (visual densities 0.1 to 2, 0.35 off it),
and the report checks it on a second draw, against the balanced scan shown without a matrix.

A slide printed on Ilfochrome Classic (Cibachrome) is not shown but seen by the paper's three layers, through
their spectral sensitivities, under the enlarger's tungsten light (CIE A). Each LED reads its dye and a part of
the other two, which absorb at its wavelength too; each layer of the paper reads its dye and its own part of the
other two. The scan is not the slide's three layers, and the paper's densities are not the scan's. The second
matrix takes the scan to the paper's densities in the same form, D_paper = P · (g · D_scan), rows summing to 1,
with the paper's densities balanced alike, so that the film's neutral prints the paper's: it is the slide's
layers from the scan, then the paper's densities from them, P = Dp · Ds^-1, the densities one unit of each dye
gives in the paper's layers and in the scan, balanced. Not a least squares fit over the draw: that one follows
the densest colors, where a layer's broad band stops adding densities and which the paper's shoulder packs
anyway, and lost the highlights and midtones for it (Velvia's IT8, printed through the paper's curve, 1.05
CIEDE2000 from its spectral print against 1.03 without a matrix and 0.53 with this one). The report gives the
rms of the paper's densities on the second draw, which weighs those dense colors most. The sensitivities are
CL M.1K's (TDS 302, November 1992), in tools/negadoctor_ilfochrome_classic_sensitivities.csv as log10 of the
sensitivity, read from the vector figure as the dyes are; --ilfochrome reads another file in their place.

Data: the `channel_density` of spektrafilm's reversal profiles by Andrea Volpato
(https://github.com/andreavolpato/spektrafilm, CC BY-SA 4.0); what this script writes from them is an adaptation,
licensed under the GPL v3 as CC BY-SA 4.0 allows. The data are not copied into Ansel, only the matrices.

Usage:  python3 tools/derive_negadoctor_slide_matrices.py <spektrafilm>/src/spektrafilm/data/profiles \
            [--led 665 525 455] [--fwhm 25 25 25] [--ilfochrome <sensitivities.csv>]
Needs numpy, scipy and colour-science.
"""

import argparse
import json
import pathlib

import colour
import numpy as np
from scipy.optimize import least_squares

FILMS = {
    "FUJICHROME_PROVIA_100F": "fujifilm_provia_100f.json",
    "FUJICHROME_VELVIA_100": "fujifilm_velvia_100.json",
    "KODAK_EKTACHROME_E100": "kodak_ektachrome_100.json",
    "KODACHROME_64": "kodak_kodachrome_64.json",
}

# Rec. 2020 primaries, white at D50 (Bradford), to XYZ D50: as negadoctor's dt_iop_negadoctor_rec2020_to_xyz_d50
REC2020_D50 = np.array([[0.6735155, 0.1656973, 0.1250829],
                        [0.2790590, 0.6753180, 0.0456230],
                        [-0.0019324, 0.0299778, 0.7970592]])
WHITE = colour.CCS_ILLUMINANTS["CIE 1931 2 Degree Standard Observer"]["D50"]
ILFOCHROME_SENSITIVITIES = pathlib.Path(__file__).resolve().parent / "negadoctor_ilfochrome_classic_sensitivities.csv"


def load_dyes(path):
    """The film's dye densities per wavelength, extended flat past their measured range"""
    data = json.loads(path.read_text())["data"]
    wavelengths = np.array(data["wavelengths"], dtype=float)
    dyes = np.array([[np.nan if v is None else v for v in row] for row in data["channel_density"]], dtype=float)
    for c in range(3):
        known = np.where(~np.isnan(dyes[:, c]))[0]
        dyes[:known[0], c] = dyes[known[0], c]
        dyes[known[-1] + 1:, c] = dyes[known[-1], c]
    return wavelengths, dyes


def load_sensitivities(path, w):
    """The paper's layers' sensitivities, R G B, on the wavelengths w, 0 where the figure draws none"""
    a = np.genfromtxt(path, delimiter=",", names=True)
    sens = np.zeros((3, len(w)))
    for c, k in enumerate(("red", "green", "blue")):
        known = np.isfinite(a[k])
        lo, hi = a["wavelength_nm"][known].min(), a["wavelength_nm"][known].max()
        inside = (w >= lo) & (w <= hi)
        sens[c, inside] = 10.0 ** np.interp(w[inside], a["wavelength_nm"][known], a[k][known])
    return sens


class Film:
    def __init__(self, path, led, fwhm, sensitivities):
        w, self.dyes = load_dyes(path)
        shape = colour.SpectralShape(w[0], w[-1], w[1] - w[0])
        self.cmfs = colour.MSDS_CMFS["CIE 1931 2 Degree Standard Observer"].copy().align(shape).values
        self.light = colour.SDS_ILLUMINANTS["D50"].copy().align(shape).values
        self.k = 1.0 / np.sum(self.light * self.cmfs[:, 1])
        bands = np.array([np.exp(-0.5 * ((w - p) / (f / 2.3548)) ** 2) for p, f in zip(led, fwhm)])
        self.bands = bands / bands.sum(axis=1, keepdims=True)
        # the paper's layers under the enlarger's tungsten light
        layers = load_sensitivities(sensitivities, w) * colour.SDS_ILLUMINANTS["A"].copy().align(shape).values[None, :]
        self.layers = layers / layers.sum(axis=1, keepdims=True)
        # the dye amounts that show a neutral of visual density 1 under D50
        self.neutral = least_squares(self._neutral_residual, [1.0, 1.0, 1.0]).x
        # the channel densities the LEDs read on it: the neutral wand's gains are their inverses
        self.neutral_scan = self.scan(self.neutral[None, :])[0]
        # the paper's densities of it, which a print balanced on it makes equal
        self.neutral_paper = self.paper(self.neutral[None, :])[0]

    def transmittance(self, amounts):
        return 10.0 ** -(amounts @ self.dyes.T)

    def lab(self, amounts):
        xyz = self.k * (self.transmittance(amounts) * self.light) @ self.cmfs
        return colour.XYZ_to_Lab(xyz, WHITE)

    def scan(self, amounts):
        return -np.log10(self.transmittance(amounts) @ self.bands.T)

    def paper(self, amounts):
        return -np.log10(self.transmittance(amounts) @ self.layers.T)

    def _neutral_residual(self, n):
        lab = self.lab(n[None, :])[0]
        return [lab[1], lab[2], (116.0 * 0.1 ** (1.0 / 3.0) - 16.0) - lab[0]]

    def samples(self, seed, n=3000):
        rng = np.random.default_rng(seed)
        level = rng.uniform(0.1, 2.0, n)
        off = rng.normal(0.0, 0.35, (n, 3))
        return np.clip(level[:, None] * self.neutral[None, :] + off, 0.0, None)


def shown_lab(d_out):
    return colour.XYZ_to_Lab(np.clip(10.0 ** -d_out, 1e-6, None) @ REC2020_D50.T, WHITE)


def rows(q):
    """M from its last two columns, the first making each row sum to 1"""
    m = np.empty((3, 3))
    m[:, 1:] = q.reshape(3, 2)
    m[:, 0] = 1.0 - m[:, 1] - m[:, 2]
    return m


def fit(film):
    amounts = film.samples(1)
    reference = film.lab(amounts)
    balanced = film.scan(amounts) / film.neutral_scan
    error = lambda q: colour.delta_E(reference, shown_lab(balanced @ rows(q).T), method="CIE 2000")
    return rows(least_squares(error, np.array([0.0, 0.0, 1.0, 0.0, 0.0, 1.0])).x)


def check(film, m):
    amounts = film.samples(2)
    reference = film.lab(amounts)
    balanced = film.scan(amounts) / film.neutral_scan
    return (colour.delta_E(reference, shown_lab(balanced), method="CIE 2000"),
            colour.delta_E(reference, shown_lab(balanced @ m.T), method="CIE 2000"))


def fit_print(film):
    """P · L^-1 from one unit of each dye: L its densities in the scan, P in the paper's layers, both balanced"""
    unit = np.eye(3)
    scan = film.scan(unit).T / film.neutral_scan[:, None]
    paper = film.paper(unit).T / film.neutral_paper[:, None]
    m = paper @ np.linalg.inv(scan)
    return m / m.sum(axis=1, keepdims=True)


def check_print(film, m):
    amounts = film.samples(2)
    balanced = film.scan(amounts) / film.neutral_scan
    target = film.paper(amounts) / film.neutral_paper
    rms = lambda d: np.sqrt(np.mean((d - target) ** 2, axis=0))
    return rms(balanced), rms(balanced @ m.T)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("profiles", type=pathlib.Path, help="spektrafilm's data/profiles")
    ap.add_argument("--led", type=float, nargs=3, default=[665.0, 525.0, 455.0], help="the LEDs' peaks, R G B, nm")
    ap.add_argument("--fwhm", type=float, nargs=3, default=[25.0, 25.0, 25.0], help="their full widths at half maximum, nm")
    ap.add_argument("--ilfochrome", type=pathlib.Path, default=ILFOCHROME_SENSITIVITIES,
                    help="Ilfochrome Classic's sensitivities, log10, columns wavelength_nm, red, green, blue")
    args = ap.parse_args()

    stats = lambda e: "%.2f mean, %.2f at 95 %%" % (np.mean(e), np.percentile(e, 95))
    matrix = lambda m: ",\n  ".join("{ %s }" % ", ".join("%.7ff" % v for v in r) for r in m)
    films = {name: Film(args.profiles / file, args.led, args.fwhm, args.ilfochrome) for name, file in FILMS.items()}
    print("// shown")
    for name, film in films.items():
        m = fit(film)
        without, with_m = check(film, m)
        print("// %s: CIEDE2000 %s without, %s with; neutral wand gains %s"
              % (name, stats(without), stats(with_m), np.array2string(1.0 / film.neutral_scan, precision=3)))
        print("[DT_SLIDE_FILM_%s] = { %s }," % (name, matrix(m)))
    print("\n// printed on Ilfochrome Classic")
    for name, film in films.items():
        p = fit_print(film)
        without, with_p = check_print(film, p)
        print("// %s: rms D of the paper's layers R G B %s without, %s with"
              % (name, np.array2string(without, precision=3), np.array2string(with_p, precision=3)))
        print("[DT_SLIDE_FILM_%s] = { %s }," % (name, matrix(p)))


if __name__ == "__main__":
    main()

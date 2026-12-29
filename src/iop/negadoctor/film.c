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


#include "iop/negadoctor/film.h"

// A slide scanned under narrow-band RGB LEDs, its channel densities each the film's in one narrow band, shown
// as the light through it under D50, its clear film as the white: D_shown = M · D, on the densities the neutral
// wand balances, which make the film's D50 neutral read equal densities, so the rows sum to 1 too. Without it,
// the scan shown as Rec. 2020's primaries misses the tail of each dye outside the band its LED reads, the
// magenta's in the red above all, which M adds back from the green: 0.23 to 0.41 D per D.
// tools/derive_negadoctor_slide_matrices.py fits them to spektrafilm's reversal profiles (CC BY-SA 4.0,
// adapted here under the GPL v3) for each light's LEDs, Gaussians, in CIEDE2000 over visual densities 0.1 to 2,
// 0.35 off the neutral. On a second draw, mean / 95th percentile, Provia 100F, Velvia 100, Ektachrome E100 and
// Kodachrome 64:
// - the Scanlight, v4 and big (665, 525 and 455 nm, 25 nm wide): 0.74 / 1.75, 1.36 / 3.14, 1.08 / 2.50,
//   1.26 / 3.09, against 5.9 to 6.6 / 10.4 to 11.7 balanced without it;
// - CineStill's CS-LITE+ (626, 538 and 460 nm, 25, 27 and 27 nm wide, read from a published spectrometer plot):
//   0.73 / 1.68, 1.33 / 3.11, 1.07 / 2.50, 1.18 / 2.79, against 4.2 to 5.3 / 7.3 to 8.5;
// - Cute New Design's RGB lights (650, 540 and 450 nm, their published peaks, 25 nm wide): 0.76 / 1.73,
//   1.41 / 3.20, 1.12 / 2.56, 1.37 / 3.29, against 5.2 to 6.4 / 8.6 to 10.4;
// - Tone Photographic's toneScan RGB System (660, 530 and 448 nm, its published peaks, 25 nm wide): 0.76 / 1.76,
//   1.37 / 3.11, 1.10 / 2.51, 1.28 / 3.11, against 5.8 to 6.5 / 9.9 to 11.1.
// Another light's matrices are 0.9 to 2.3 mean on these, 0.1 to 1.2 more than their own: the green's peak moves
// them the most, the red's the least. Computed, not measured. Under white light, which the camera's input profile
// already sees as colors, or without a film, there is none: dt_slide_film_known() never picks those entries.
static const float _film_shown[][DT_SLIDE_FILM_KODACHROME_64 + 1][3][3] = {
  [DT_SCAN_LIGHTSOURCE_SCANLIGHT] = {
    [DT_SLIDE_FILM_FUJICHROME_PROVIA_100F] = { { 0.7013305f, 0.3256598f, -0.0269902f },
                                               { 0.1510802f, 0.8854914f, -0.0365716f },
                                               { 0.0069791f, 0.0798889f, 0.9131320f } },
    [DT_SLIDE_FILM_FUJICHROME_VELVIA_100] = { { 0.6823580f, 0.3499701f, -0.0323282f },
                                              { 0.1082734f, 0.9239168f, -0.0321902f },
                                              { 0.0088625f, 0.0778639f, 0.9132736f } },
    [DT_SLIDE_FILM_KODAK_EKTACHROME_E100] = { { 0.6561623f, 0.4090311f, -0.0651934f },
                                              { 0.1093892f, 0.9477622f, -0.0571514f },
                                              { 0.0086610f, 0.0665894f, 0.9247496f } },
    [DT_SLIDE_FILM_KODACHROME_64] = { { 0.6298409f, 0.4140915f, -0.0439323f },
                                      { 0.1178694f, 0.9292980f, -0.0471674f },
                                      { 0.0169592f, 0.0853815f, 0.8976593f } },
  },
  [DT_SCAN_LIGHTSOURCE_CSLITE_PLUS] = {
    [DT_SLIDE_FILM_FUJICHROME_PROVIA_100F] = { { 0.7782631f, 0.2275814f, -0.0058445f },
                                               { 0.1250711f, 0.8561904f, 0.0187385f },
                                               { 0.0081876f, 0.0435238f, 0.9482886f } },
    [DT_SLIDE_FILM_FUJICHROME_VELVIA_100] = { { 0.7586200f, 0.2516144f, -0.0102344f },
                                              { 0.1022037f, 0.8759564f, 0.0218399f },
                                              { 0.0103352f, 0.0435901f, 0.9460748f } },
    [DT_SLIDE_FILM_KODAK_EKTACHROME_E100] = { { 0.7529695f, 0.2676064f, -0.0205759f },
                                              { 0.0988341f, 0.8750514f, 0.0261145f },
                                              { 0.0123961f, 0.0369320f, 0.9506719f } },
    [DT_SLIDE_FILM_KODACHROME_64] = { { 0.6902506f, 0.3251026f, -0.0153532f },
                                      { 0.1115280f, 0.8810847f, 0.0073873f },
                                      { 0.0223694f, 0.0508266f, 0.9268040f } },
  },
  [DT_SCAN_LIGHTSOURCE_CUTENEW] = {
    [DT_SLIDE_FILM_FUJICHROME_PROVIA_100F] = { { 0.7045309f, 0.3015630f, -0.0060939f },
                                               { 0.1064935f, 0.8682266f, 0.0252800f },
                                               { -0.0015970f, 0.0997216f, 0.9018754f } },
    [DT_SLIDE_FILM_FUJICHROME_VELVIA_100] = { { 0.6888333f, 0.3196584f, -0.0084917f },
                                              { 0.0901460f, 0.8806365f, 0.0292175f },
                                              { 0.0039230f, 0.0953160f, 0.9007609f } },
    [DT_SLIDE_FILM_KODAK_EKTACHROME_E100] = { { 0.6633068f, 0.3595328f, -0.0228396f },
                                              { 0.0832098f, 0.8813112f, 0.0354791f },
                                              { 0.0022497f, 0.0770913f, 0.9206589f } },
    [DT_SLIDE_FILM_KODACHROME_64] = { { 0.6262319f, 0.3890824f, -0.0153142f },
                                      { 0.1004790f, 0.8854946f, 0.0140264f },
                                      { 0.0081297f, 0.0949313f, 0.8969390f } },
  },
  [DT_SCAN_LIGHTSOURCE_TONESCAN] = {
    [DT_SLIDE_FILM_FUJICHROME_PROVIA_100F] = { { 0.7028562f, 0.3140209f, -0.0168772f },
                                               { 0.1403349f, 0.8673814f, -0.0077163f },
                                               { 0.0005632f, 0.1035035f, 0.8959333f } },
    [DT_SLIDE_FILM_FUJICHROME_VELVIA_100] = { { 0.6834879f, 0.3371646f, -0.0206524f },
                                              { 0.1039823f, 0.8996122f, -0.0035945f },
                                              { 0.0041027f, 0.1016488f, 0.8942485f } },
    [DT_SLIDE_FILM_KODAK_EKTACHROME_E100] = { { 0.6580789f, 0.3876400f, -0.0457189f },
                                              { 0.1026883f, 0.9126229f, -0.0153112f },
                                              { 0.0022160f, 0.0809776f, 0.9168064f } },
    [DT_SLIDE_FILM_KODACHROME_64] = { { 0.6290793f, 0.4019673f, -0.0310466f },
                                      { 0.1139356f, 0.9054388f, -0.0193744f },
                                      { 0.0055589f, 0.0985354f, 0.8959057f } },
  },
};

// A slide printed on Ilfochrome Classic: its scan to the paper's layers, D_paper = P · D, on the densities the
// neutral wand balances, rows summing to 1, so that the film's neutral prints the paper's.
// Each LED reads its dye and a part of the other two, which absorb at its wavelength too, and each layer of the paper
// reads its own part of them, through its sensitivity (TDS 302, CL M.1K) under the enlarger's tungsten light: P is
// the slide's layers from the scan, then the paper's densities from them, Dp · Ds^-1 from the densities one unit of
// each dye gives in the paper and in the scan.
// tools/derive_negadoctor_slide_matrices.py computes them from the same profiles, for each light's LEDs as above.
//
// Under the Scanlight, Velvia's IT8 printed through the paper's curve, against its print
// from the slide's spectra: 0.53 / 1.76 CIEDE2000, mean / 95th percentile, against 1.03 / 2.94 from the scan as it
// is; with the soft toe and shoulder, 0.62 / 1.97 against 1.01 / 2.63. P is the light's own: on most films and
// pairs of lights, another light's takes the paper's layers further from the spectral print than no P at all, by up
// to 0.043 D rms in the worst layer, the CS-LITE+'s on the Scanlight's scan of Ektachrome. Under white light or
// without a film, the print takes the scan as it is.
static const float _film_print[][DT_SLIDE_FILM_KODACHROME_64 + 1][3][3] = {
  [DT_SCAN_LIGHTSOURCE_SCANLIGHT] = {
    [DT_SLIDE_FILM_FUJICHROME_PROVIA_100F] = { { 0.9432970f, 0.0528940f, 0.0038090f },
                                               { 0.0601275f, 0.9652988f, -0.0254263f },
                                               { 0.0233179f, -0.0026342f, 0.9793163f } },
    [DT_SLIDE_FILM_FUJICHROME_VELVIA_100] = { { 0.9519003f, 0.0464865f, 0.0016132f },
                                              { 0.0316390f, 0.9940915f, -0.0257305f },
                                              { 0.0141446f, -0.0173327f, 1.0031881f } },
    [DT_SLIDE_FILM_KODAK_EKTACHROME_E100] = { { 0.9370164f, 0.0676118f, -0.0046282f },
                                              { 0.0385708f, 1.0132652f, -0.0518361f },
                                              { 0.0199142f, -0.0018903f, 0.9819761f } },
    [DT_SLIDE_FILM_KODACHROME_64] = { { 0.9591198f, 0.0416793f, -0.0007991f },
                                      { 0.0214966f, 1.0065079f, -0.0280045f },
                                      { 0.0306595f, 0.0243623f, 0.9449782f } },
  },
  [DT_SCAN_LIGHTSOURCE_CSLITE_PLUS] = {
    [DT_SLIDE_FILM_FUJICHROME_PROVIA_100F] = { { 1.0625557f, -0.0711795f, 0.0086239f },
                                               { 0.0214682f, 0.9484483f, 0.0300835f },
                                               { 0.0296932f, -0.0413201f, 1.0116269f } },
    [DT_SLIDE_FILM_FUJICHROME_VELVIA_100] = { { 1.0621866f, -0.0684939f, 0.0063073f },
                                              { 0.0151043f, 0.9565593f, 0.0283363f },
                                              { 0.0186246f, -0.0455169f, 1.0268923f } },
    [DT_SLIDE_FILM_KODAK_EKTACHROME_E100] = { { 1.0868095f, -0.1000839f, 0.0132744f },
                                              { 0.0166734f, 0.9531716f, 0.0301549f },
                                              { 0.0277568f, -0.0298818f, 1.0021250f } },
    [DT_SLIDE_FILM_KODACHROME_64] = { { 1.0464025f, -0.0540269f, 0.0076244f },
                                      { 0.0062991f, 0.9680630f, 0.0256379f },
                                      { 0.0396880f, -0.0113956f, 0.9717077f } },
  },
  [DT_SCAN_LIGHTSOURCE_CUTENEW] = {
    [DT_SLIDE_FILM_FUJICHROME_PROVIA_100F] = { { 0.9693312f, 0.0263634f, 0.0043054f },
                                               { 0.0116024f, 0.9537384f, 0.0346591f },
                                               { 0.0201566f, 0.0156193f, 0.9642241f } },
    [DT_SLIDE_FILM_FUJICHROME_VELVIA_100] = { { 0.9714722f, 0.0243973f, 0.0041305f },
                                              { 0.0107225f, 0.9565765f, 0.0327010f },
                                              { 0.0115207f, 0.0003594f, 0.9881200f } },
    [DT_SLIDE_FILM_KODAK_EKTACHROME_E100] = { { 0.9635056f, 0.0325579f, 0.0039366f },
                                              { 0.0104803f, 0.9514448f, 0.0380749f },
                                              { 0.0163200f, 0.0091032f, 0.9745768f } },
    [DT_SLIDE_FILM_KODACHROME_64] = { { 0.9686057f, 0.0282544f, 0.0031399f },
                                      { 0.0026074f, 0.9665818f, 0.0308108f },
                                      { 0.0226037f, 0.0347090f, 0.9426873f } },
  },
  [DT_SCAN_LIGHTSOURCE_TONESCAN] = {
    [DT_SLIDE_FILM_FUJICHROME_PROVIA_100F] = { { 0.9509548f, 0.0449941f, 0.0040511f },
                                               { 0.0487010f, 0.9490859f, 0.0022131f },
                                               { 0.0186776f, 0.0207825f, 0.9605399f } },
    [DT_SLIDE_FILM_FUJICHROME_VELVIA_100] = { { 0.9566724f, 0.0404891f, 0.0028385f },
                                              { 0.0268846f, 0.9720653f, 0.0010501f },
                                              { 0.0098867f, 0.0059216f, 0.9841918f } },
    [DT_SLIDE_FILM_KODAK_EKTACHROME_E100] = { { 0.9439553f, 0.0568255f, -0.0007808f },
                                              { 0.0316259f, 0.9795468f, -0.0111726f },
                                              { 0.0144111f, 0.0125907f, 0.9729982f } },
    [DT_SLIDE_FILM_KODACHROME_64] = { { 0.9612567f, 0.0378240f, 0.0009193f },
                                      { 0.0171147f, 0.9846186f, -0.0017333f },
                                      { 0.0192086f, 0.0373823f, 0.9434091f } },
  },
};

// A paper's three dyes, or a print film's, do not each absorb only their third of the spectrum, so the print is not
// its three channels taken as the primaries of an RGB: as Rec. 2020's, it is far more saturated than any paper.
// Their densities add in each wavelength, so a 3 × 3 on the channel densities follows their cross absorptions: the
// print's dye densities are M · D, and 10^-(M · D) its color in Rec. 2020 primaries, the paper white at D50,
// Ansel's white. The rows sum to 1, so a neutral keeps the density its curve gives it.
// tools/derive_negadoctor_paper_matrices.py fits each to the spectral print of the paper's dyes under D50 (END
// weights, CIE 1931 2°), in CIEDE2000 over channel densities 0.3 to 2.25 D and up to 0.9 D off the gray axis.
// Measured against that spectral print on a second draw, mean / 95th percentile, against 6.8 / 13.8 without it:
// Endura Premier 0.80 / 2.09, Portra and Supra Endura 0.99 / 2.27, Crystal Archive 1.12 / 2.59, Vision 2383
// 0.77 / 2.08, Vision Premier 2393 0.75 / 1.97, Ektacolor Edge 0.88 / 2.17, Ultra Endura 3.17 / 7.63. Ultra
// Endura's spectral grey drifts with its density, to C* 7 at 2 D, where the model's stays neutral: against a
// spectral print balanced to neutral at every density, it is 1.44 / 3.85, and its matrix moves by 0.013 at most.
// A print film is projected, not viewed under D50: it is rendered as the papers, its clear base as the white.
// Supra Endura has Portra Endura's dyes (E-4021) and its own curve.
// The dye data are NegPy's (GPL v3): Kodak's E-4070 and H-1-2383 and Fujifilm's AF3-198E data sheets, and
// E-4021 and H-1-2393 from spektrafilm by Andrea Volpato (CC BY-SA 4.0); Ektacolor Edge's and Ultra Endura's
// are spektrafilm's own, adapted here under the GPL v3 as CC BY-SA 4.0 allows.
// The generic paper is no paper: the six papers' mean (the print films left out), less each dye's neutral part,
// its column's smallest density, the rows scaled back to sum to 1, by k = 0.806. A density added to the three
// channels alike only darkens, so each dye shows the mean's chromaticities, those of the mean's dye at 1 / k its
// density (measured within 2e-16 in xy), and reaches the edge of Rec. 2020: one of its channels stays at 0. So
// does the blue, the cyan and the magenta having their 0 in the blue channel; the red and the green keep a neutral
// part, 0.14 and 0.30 D per D, which no 3 × 3 with these hues can take out: the yellow's 0 would have to be in the
// blue channel too. Its determinant is 0.571, against 0.371 for the mean.
static const float _paper_density[][3][3] = {
  [DT_PRINT_PAPER_NONE] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } },
  [DT_PRINT_PAPER_GENERIC] = { { 0.8594889f, 0.1405111f, 0.0f },
                               { 0.1944303f, 0.6962993f, 0.1092704f },
                               { 0.0f, 0.0f, 1.0f } },
  [DT_PRINT_PAPER_KODAK_ENDURA_PREMIER] = { { 0.7573725f, 0.2332178f, 0.0094096f },
                                            { 0.2121844f, 0.7049706f, 0.0828450f },
                                            { 0.0407117f, 0.1460154f, 0.8132730f } },
  [DT_PRINT_PAPER_KODAK_PORTRA_ENDURA] = { { 0.7776672f, 0.2187349f, 0.0035980f },
                                           { 0.2338387f, 0.6932712f, 0.0728901f },
                                           { 0.0588976f, 0.1399799f, 0.8011225f } },
  [DT_PRINT_PAPER_FUJICOLOR_CRYSTAL_ARCHIVE] = { { 0.7458994f, 0.2374480f, 0.0166526f },
                                                 { 0.1882098f, 0.7453835f, 0.0664067f },
                                                 { 0.0453227f, 0.1639074f, 0.7907699f } },
  [DT_PRINT_PAPER_KODAK_VISION_2383] = { { 0.7259505f, 0.2535599f, 0.0204896f },
                                         { 0.2092715f, 0.7158192f, 0.0749094f },
                                         { 0.0751216f, 0.1705344f, 0.7543440f } },
  [DT_PRINT_PAPER_KODAK_VISION_PREMIER_2393] = { { 0.7141036f, 0.2745169f, 0.0113795f },
                                                 { 0.2062870f, 0.7154668f, 0.0782462f },
                                                 { 0.0816884f, 0.1621328f, 0.7561787f } },
  [DT_PRINT_PAPER_KODAK_SUPRA_ENDURA] = { { 0.7776672f, 0.2187349f, 0.0035980f },
                                          { 0.2338387f, 0.6932712f, 0.0728901f },
                                          { 0.0588976f, 0.1399799f, 0.8011225f } },
  [DT_PRINT_PAPER_KODAK_ULTRA_ENDURA] = { { 0.6527095f, 0.3271165f, 0.0201741f },
                                          { 0.1521933f, 0.6170709f, 0.2307358f },
                                          { 0.0665336f, 0.0323016f, 0.9011648f } },
  [DT_PRINT_PAPER_KODAK_EKTACOLOR_EDGE] = { { 0.7720671f, 0.2185249f, 0.0094080f },
                                            { 0.2452554f, 0.6889712f, 0.0657734f },
                                            { 0.0544130f, 0.1517349f, 0.7938521f } },
  // Ilfochrome Classic (Cibachrome): the dyes of Ilford's data sheet for CL M.1K (TDS 302, November 1992), the same
  // on Classic's other papers. Fitted by tools/derive_negadoctor_paper_matrices.py --ilfochrome, as the other
  // papers: 1.77 / 4.11 against 6.73 / 12.07 without it.
  [DT_PRINT_PAPER_ILFOCHROME_CLASSIC] = { { 0.7639828f, 0.2326584f, 0.0033588f },
                                          { 0.1954482f, 0.7683162f, 0.0362356f },
                                          { 0.1202631f, 0.2411578f, 0.6385792f } },
  // the same paper, with a soft toe and shoulder: the same dyes
  [DT_PRINT_PAPER_ILFOCHROME_CLASSIC_SOFT] = { { 0.7639828f, 0.2326584f, 0.0033588f },
                                               { 0.1954482f, 0.7683162f, 0.0362356f },
                                               { 0.1202631f, 0.2411578f, 0.6385792f } },
};

// A paper prints each channel through its characteristic curve, the density of a neutral against the log exposure
// it receives, and not as a power: its toe takes the highlights to the paper white, its straight part sets the
// contrast, and its shoulder packs the shadows into its D max. Each curve is three normal CDFs,
// e(x) = sum A_k (1 + erf((x - m_k) s_k)) / 2, with x the log exposure from the one that prints the mid grey, 18 %:
// the amplitudes A_k, the centers m_k and the scales s_k = 1 / (sigma_k sqrt 2) below.
// tools/derive_negadoctor_paper_curves.py computes the visual density of the neutral, media relative under D50, from
// the layers' curves and the dyes' spectral densities of spektrafilm's profiles, the layers balanced so that the
// mid grey prints neutral, and fits it within 0.001 D rms (0.0033 D at most). D max, the log exposure range from
// 0.04 above the white to 90 % of D max, and the slope at the grey: Endura Premier 2.40, 0.81, 3.48; Portra Endura
// 2.41, 1.19, 2.55; Supra Endura 2.40, 0.99, 2.73; Ultra Endura 2.59, 0.85, 3.58; Ektacolor Edge 2.33, 1.03, 3.11;
// Crystal Archive Type II 2.35, 1.00, 2.72; Vision 2383 3.86, 1.46, 2.50; Vision Premier 2393 5.11, 1.60, 2.52.
// Ektacolor Edge's curve takes two of the CDFs: the fit leaves the third a constant of 0.001 D. The generic
// paper's is the mean of the six papers', each at the same log exposure from its mid grey: 2.41, 0.98, 3.02.
// The curves are adapted from spektrafilm's profiles by Andrea Volpato (https://github.com/andreavolpato/spektrafilm),
// licensed under CC BY-SA 4.0, and licensed here under the GPL v3 as CC BY-SA 4.0 allows.
static const float _paper_curve[][3][3] = {
  [DT_PRINT_PAPER_NONE] = { { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f } },
  [DT_PRINT_PAPER_GENERIC] = { { 1.7522165f, 0.3774140f, 0.2836806f },
                               { 0.0963443f, 0.1763108f, 0.3235120f },
                               { 2.4722965f, 4.6693717f, 1.9409413f } },
  [DT_PRINT_PAPER_KODAK_ENDURA_PREMIER] = { { 1.1322514f, 1.2410851f, 0.0282995f },
                                            { -0.0127669f, 0.2213855f, 0.5971184f },
                                            { 3.3935019f, 3.7259880f, 5.6651377f } },
  [DT_PRINT_PAPER_KODAK_PORTRA_ENDURA] = { { 0.9602966f, 0.7006972f, 0.7486496f },
                                           { -0.0691279f, 0.1953007f, 0.4645205f },
                                           { 2.5457589f, 3.7426288f, 2.0897625f } },
  [DT_PRINT_PAPER_FUJICOLOR_CRYSTAL_ARCHIVE] = { { 0.6972720f, 1.1179645f, 0.5350437f },
                                                 { -0.1773932f, 0.1649042f, 0.4151382f },
                                                 { 3.2874924f, 4.3284553f, 3.2710213f } },
  [DT_PRINT_PAPER_KODAK_VISION_2383] = { { 1.3475865f, 1.4601282f, 1.0488198f },
                                         { 0.0382114f, 0.3611540f, 0.6858147f },
                                         { 2.0252179f, 2.8212336f, 2.1519592f } },
  [DT_PRINT_PAPER_KODAK_VISION_PREMIER_2393] = { { 2.4441105f, 2.1447543f, 0.5247953f },
                                                 { 0.2139574f, 0.6062598f, 0.9956919f },
                                                 { 1.8441452f, 2.4285674f, 2.3214402f } },
  [DT_PRINT_PAPER_KODAK_SUPRA_ENDURA] = { { 0.7116335f, 1.1270764f, 0.5569461f },
                                          { -0.1712257f, 0.1700835f, 0.4115749f },
                                          { 3.2947519f, 4.3299987f, 3.2731073f } },
  [DT_PRINT_PAPER_KODAK_ULTRA_ENDURA] = { { 2.2114455f, 0.2835243f, 0.0969164f },
                                          { 0.1087182f, 0.2068435f, 0.5327155f },
                                          { 2.9186960f, 4.9159671f, 3.7266148f } },
  [DT_PRINT_PAPER_KODAK_EKTACOLOR_EDGE] = { { 0.0018488f, 0.8377900f, 1.4917534f },
                                            { -60.3571276f, 0.0680223f, 0.1865254f },
                                            { 0.0010000f, 3.6380452f, 2.0511375f } },
  // Ilfochrome Classic is a positive paper, which falls with the exposure: its widths are negative. Ilford gives no
  // curve, only figures, those of CL M.1K: a density range of 2.10, a slope of 1.20 in the midtones and a copy range
  // of 2.00 log exposure, without saying between which densities: it is taken here from 2 % to 98 % of D max. A
  // logistic cannot meet both, its slope at 1.20 spreads it over 3.4 log exposure between those points: this is
  // DMAX · (1/2 - u / (2 (1 + |u|^p)^(1/p))), u = 2 · 1.20 / 2.10 · x, p = 7.59 for the range, linear in the middle
  // with a short toe and shoulder, fitted within 0.004 D by tools/derive_negadoctor_paper_curves.py --ilfochrome.
  [DT_PRINT_PAPER_ILFOCHROME_CLASSIC] = { { 0.8039764f, 0.4740510f, 0.8210756f },
                                          { -0.5352451f, -0.0059285f, 0.5289040f },
                                          { -2.4848600f, -3.0434571f, -2.4491692f } },
  // The same figures with a soft toe and shoulder: the copy range read between the points ISO 6846 measures a
  // black and white paper's log exposure range at, 0.04 above D min and 90 % of the density range, where the curve
  // above spans 1.73 log exposure. p = 4.70 for the range: from 2 % to 98 % of D max, the curve spans 2.42 log
  // exposure, against 2.00. Fitted within 0.002 D by tools/derive_negadoctor_paper_curves.py --ilfochrome.
  [DT_PRINT_PAPER_ILFOCHROME_CLASSIC_SOFT] = { { 0.9067472f, 0.2986506f, 0.8941638f },
                                               { -0.4071031f, 0.0089100f, 0.4109404f },
                                               { -1.9031269f, -0.7666527f, -1.9173036f } },
};

// the scan as it is: no film's matrix
static const float _identity[3][3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } };

dt_slide_film_t dt_slide_film_known(const dt_scan_lightsource_t lightsource, const dt_slide_film_t film)
{
  const int rgb = lightsource > DT_SCAN_LIGHTSOURCE_WHITE && lightsource <= DT_SCAN_LIGHTSOURCE_TONESCAN;
  const int known = film > DT_SLIDE_FILM_NONE && film <= DT_SLIDE_FILM_KODACHROME_64;
  return (rgb && known) ? film : DT_SLIDE_FILM_NONE;
}

const float (*dt_slide_film_shown(const dt_scan_lightsource_t lightsource, const dt_slide_film_t film))[3]
{
  return (dt_slide_film_known(lightsource, film) != DT_SLIDE_FILM_NONE) ? _film_shown[lightsource][film]
                                                                        : _identity;
}

const float (*dt_slide_film_print(const dt_scan_lightsource_t lightsource, const dt_slide_film_t film))[3]
{
  return (dt_slide_film_known(lightsource, film) != DT_SLIDE_FILM_NONE) ? _film_print[lightsource][film]
                                                                        : _identity;
}

const float (*dt_print_paper_dyes(const dt_print_paper_t paper))[3]
{
  const int known = paper > DT_PRINT_PAPER_NONE && paper <= DT_PRINT_PAPER_ILFOCHROME_CLASSIC_SOFT;
  return known ? _paper_density[paper] : _identity;
}

void dt_print_paper_curve(const dt_print_paper_t paper, float amplitude[3], float center[3], float scale[3])
{
  const int known = paper > DT_PRINT_PAPER_NONE && paper <= DT_PRINT_PAPER_ILFOCHROME_CLASSIC_SOFT;
  const dt_print_paper_t curve = known ? paper : DT_PRINT_PAPER_NONE;
  for(int k = 0; k < 3; k++)
  {
    amplitude[k] = _paper_curve[curve][0][k];
    center[k] = _paper_curve[curve][1][k];
    scale[k] = _paper_curve[curve][2][k];
  }
}

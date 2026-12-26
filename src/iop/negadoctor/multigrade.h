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

/** @file iop/negadoctor/multigrade.h
 *
 * @brief Ilford's MULTIGRADE black and white papers, as Ilford describes them: three emulsions of the same
 * curve and the same speed to blue light, sensitised to green in different amounts. A filter gives the paper
 * blue and green light in its own amounts: blue exposes the three together and prints hard, green exposes
 * them one after the other and prints soft.
 *
 * @details Through a filter of blue light b and green light g, emulsion i gets b + k_i g, and the paper prints
 * the sum of the three emulsions' curves at their own log exposure: three normal CDFs of the paper's log
 * exposure, the form negadoctor's other papers take. The grade picks the filter, its number + 2: grade 4 is
 * filter 2, the paper's normal grade, as on negadoctor's other papers, 1 filter 00 and 7 filter 5.
 * See doc/negadoctor.md.
 */

#ifndef DT_IOP_NEGADOCTOR_MULTIGRADE_H
#define DT_IOP_NEGADOCTOR_MULTIGRADE_H

// The grades of filters 000, 2 and 5: a filter's number + 2, 00 coming one below 0 and 000 two
#define DT_NEGADOCTOR_MULTIGRADE_GRADE_000 0.0f
#define DT_NEGADOCTOR_MULTIGRADE_GRADE_2 4.0f
#define DT_NEGADOCTOR_MULTIGRADE_GRADE_5 7.0f
// What a grade slider adds to the grade to show the filter's number
#define DT_NEGADOCTOR_MULTIGRADE_SHOWN -2.0f

// The MULTIGRADE papers, in the order of their table; none is the virtual paper of two emulsions dodge and burn
// splits the light on when the print is not on one of them
typedef enum dt_negadoctor_multigrade_t
{
  DT_NEGADOCTOR_MULTIGRADE_NONE = -1,
  DT_NEGADOCTOR_MULTIGRADE_FB_CLASSIC = 0,
  DT_NEGADOCTOR_MULTIGRADE_RC_DELUXE = 1,
  DT_NEGADOCTOR_MULTIGRADE_PAPERS = 2
} dt_negadoctor_multigrade_t;

/**
 * @brief The light of the filter @p grade picks on @p paper, green in light[0] and blue in light[1]: between
 * two of the filters, a mix of their light, as a half grade or a colour head gives: Ilford's 00 to 5, and 000
 * below 00, the most green light that still prints the paper's black, whose curve flattens in the dark greys.
 * A grade beyond filter 000 or 5 takes that filter's light.
 */
void dt_negadoctor_multigrade_light(dt_negadoctor_multigrade_t paper, float grade, float light[2]);

/**
 * @brief The curve @p paper prints under @p light, green then blue: the amplitude, center and 1 / (sigma sqrt 2)
 * of each emulsion's normal CDF of the log exposure, from the one at which filter 2 prints the mid grey; and
 * the share of green in the light each emulsion gets.
 */
void dt_negadoctor_multigrade_curve(dt_negadoctor_multigrade_t paper, const float light[2], float amplitude[3],
                                    float center[3], float scale[3], float green_share[3]);

/**
 * @brief A filter's number as Ilford writes it, 00 below 0 and 000 below 00, newly allocated: the text of a grade
 * slider on a MULTIGRADE paper, which shows the grade + DT_NEGADOCTOR_MULTIGRADE_SHOWN.
 */
char *dt_negadoctor_multigrade_filter_text(float filter);

#endif

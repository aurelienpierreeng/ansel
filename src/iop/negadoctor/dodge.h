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

/** @file iop/negadoctor/dodge.h
 *
 * @brief negadoctor's dodge and burn: shapes drawn on the print that give their area more or less light
 * from the enlarger, and a color filter, as a hand under the enlarger does.
 *
 * @details Each shape multiplies the light of its area by 2^EV and by the filter's transmission,
 * 10^-density per layer. The shapes add up as light does, in linear exposure, weighted by their masks:
 * F = 1 + sum of mask × (factor - 1). The pipeline takes log10 F per layer as a shift of the paper's log
 * exposure, or F as a factor on the light through the negative without a paper.
 *
 * A shape may be inverted, and acts then everywhere but in its area. The contours of the module's blend params, which
 * refine a blending mask, refine the mask of every shape here.
 *
 * A shape may give or take its light through its own grade, as a multigrade filter does: the paper is then
 * two emulsions, a soft and a hard one, which a filter lights in its own proportions, and the light of each adds
 * up on its own. On one of Ilford's MULTIGRADE papers, the two are the filter's green and blue light, which its
 * three emulsions take in their own proportions. See doc/negadoctor.md.
 *
 * dodge.c computes the map and names no toolkit type; dodge_gui.c is the tab.
 */

#ifndef DT_IOP_NEGADOCTOR_DODGE_H
#define DT_IOP_NEGADOCTOR_DODGE_H

#include "develop/imageop.h"         // dt_iop_module_t, dt_dev_pixelpipe_t, dt_dev_pixelpipe_iop_t, dt_iop_roi_t
#include "iop/negadoctor/multigrade.h" // dt_negadoctor_multigrade_t

#define NEGADOCTOR_DODGE_SHAPES 64

// The grades of the two emulsions of the virtual multigrade paper, in the print's grade: a filter lights them in
// proportions that give its grade, and a grade outside them lights one of them alone
#define NEGADOCTOR_DODGE_SOFT_GRADE 2.0f
#define NEGADOCTOR_DODGE_HARD_GRADE 8.0f

// One shape of the module's mask group and what it does. A slot whose form_id is 0 is free.
typedef struct dt_iop_negadoctor_dodge_shape_t
{
  int form_id;
  float ev;           // in EV: positive adds light to the area (burn), negative takes some away (dodge)
  float filter[3];    // the filter's density on the red, green and blue layers: cyan, magenta, yellow
  gboolean own_grade; // whether the light goes through a grade of its own rather than the print's
  float grade;        // that grade, in the print's grade
} dt_iop_negadoctor_dodge_shape_t;

// The tool's settings, which the next shape takes and the selected shape shows, then the shapes
typedef struct dt_iop_negadoctor_dodge_params_t
{
  float ev;                            /* $MIN: -3.0 $MAX: 3.0 $DEFAULT: 0.5 $DESCRIPTION: "strength" */
  float filter[3];                     /* $MIN: 0.0 $MAX: 1.5 $DEFAULT: 0.0 $DESCRIPTION: "filter" */
  gboolean own_grade;                  /* $DEFAULT: FALSE $DESCRIPTION: "split grade" */
  float grade;                         /* $MIN: 0.0 $MAX: 20.0 $DEFAULT: 4.0 $DESCRIPTION: "grade" */
  dt_iop_negadoctor_dodge_shape_t shapes[NEGADOCTOR_DODGE_SHAPES];
} dt_iop_negadoctor_dodge_params_t;

/**
 * @brief The light a filter of @p grade gives the soft then the hard side of the paper. On the virtual paper,
 * @p multigrade none, the share of each emulsion: they add up to 1. On a MULTIGRADE paper, the filter's green
 * then blue light.
 */
void dt_negadoctor_dodge_emulsions(dt_negadoctor_multigrade_t multigrade, float grade, float light[2]);

/**
 * @brief Whether a shape gives or takes its light through a grade other than the print's @p grade, on the
 * paper @p multigrade: the two emulsions then get different light, and the map of the hard one is needed.
 */
gboolean dt_negadoctor_dodge_split(const dt_iop_negadoctor_dodge_params_t *dodge, dt_negadoctor_multigrade_t multigrade,
                                   float grade);

/**
 * @brief Write log10 of the light factor of the shapes on each layer, 4 floats per pixel of the output, in @p map,
 * and the factor on the hard emulsion's light in @p map_hard when it is not NULL, the first being then the soft
 * one's: on a MULTIGRADE paper, the factors on the green and the blue light. @p grade is the print's, on the
 * paper @p multigrade: a shape of its grade lights both emulsions alike.
 *
 * @p input is the module's, whose edges guide the contours' feathering: NULL will do without a feathering radius.
 *
 * Runs on the pipeline thread: resolves the shapes in the run's snapshot of the forms.
 *
 * @return 1 when a shape lights the output and the maps were written, 0 when none does and they were not
 *         touched, -1 when a mask could not be rendered or refined, or its buffer allocated.
 */
int dt_negadoctor_dodge_map(dt_iop_module_t *self, const dt_dev_pixelpipe_t *pipe,
                            const dt_dev_pixelpipe_iop_t *piece, const float *input,
                            const dt_iop_negadoctor_dodge_params_t *dodge, dt_negadoctor_multigrade_t multigrade,
                            float grade, float *map, float *map_hard);

/** @brief Whether the module's mask group holds a shape in this run: the map may then be needed. */
gboolean dt_negadoctor_dodge_has_shapes(const dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece);

/** @brief The slot of the shape @p form_id in @p dodge, -1 when the params do not know it. Id 0 is no shape: an
 * unused slot holds it. */
int dt_negadoctor_dodge_shape_index(const dt_iop_negadoctor_dodge_params_t *dodge, int form_id);

/** @brief What the shape @p form_id does, from its slot, or from the tool when the params do not know it yet: a
 * shape drawn is committed before the module's params take it in, and the tool is what they give it. */
dt_iop_negadoctor_dodge_shape_t dt_negadoctor_dodge_shape_settings(const dt_iop_negadoctor_dodge_params_t *dodge,
                                                                   int form_id);

/** The GUI of the dodge and burn section, owned by negadoctor's GUI data */
typedef struct dt_negadoctor_dodge_gui_t dt_negadoctor_dodge_gui_t;

/** @brief Build the section at the end of the notebook page self->gui->widget is, and leave self->gui->widget in it.
 * Freed by dt_negadoctor_dodge_gui_cleanup(). */
dt_negadoctor_dodge_gui_t *dt_negadoctor_dodge_gui_init(dt_iop_module_t *self);
void dt_negadoctor_dodge_gui_cleanup(dt_negadoctor_dodge_gui_t *g);

/** @brief Take the shapes added or deleted since into the params, and show the params. */
void dt_negadoctor_dodge_gui_update(dt_iop_module_t *self);

/** @brief A setting of the tool changed: the selected shape takes it. The caller commits. */
void dt_negadoctor_dodge_gui_changed(dt_iop_module_t *self);

/** @brief Name and scale the grade as the print's is: a slide's is a contrast, its grade times @p factor. */
void dt_negadoctor_dodge_gui_set_slide(const dt_iop_module_t *self, gboolean slide, float factor);

/**
 * @brief Show the shapes' grade in Ilford's filter numbers, 000 to 5, when the print is on a MULTIGRADE paper.
 */
void dt_negadoctor_dodge_gui_set_multigrade(const dt_iop_module_t *self, gboolean multigrade);

/** @brief Show the shapes when the module gets the focus with this section shown and unfolded, hide them when it
 * loses it. */
void dt_negadoctor_dodge_gui_focus(dt_iop_module_t *self, gboolean in);

/** @brief negadoctor's own, for the module's entry points the section implements: its GUI, NULL without one,
 * and the dodge and burn part of its params. */
dt_negadoctor_dodge_gui_t *dt_negadoctor_dodge_gui(const dt_iop_module_t *self);
dt_iop_negadoctor_dodge_params_t *dt_negadoctor_dodge_params(dt_iop_module_t *self);

#endif

/*
    This file is part of the Ansel project.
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

/**
 * @file silverretention.h
 * @brief What both halves of the silver retention module share: the params, which
 * silverretention.c renders and silverretention_gui.c writes into its presets, and the middle grey
 * that white is counted from, which the pickers of the second use too.
 */

#ifndef DT_IOP_SILVERRETENTION_H
#define DT_IOP_SILVERRETENTION_H

/** Middle grey of the scene-referred pipeline, the reference of the white exposure. */
#define DT_IOP_SILVERRETENTION_MIDDLE_GREY 0.1845f

/** Film of the chain where the silver is kept: a field of the module's params. */
typedef enum dt_iop_silverretention_stage_t
{
  DT_SILVER_STAGE_NEGATIVE = 0,     // $DESCRIPTION: "original negative"
  DT_SILVER_STAGE_INTERPOSITIVE = 1 // $DESCRIPTION: "interpositive"
} dt_iop_silverretention_stage_t;

/** The module's params, version 1, read by the introspection from this header. */
typedef struct dt_iop_silverretention_params_t
{
  dt_iop_silverretention_stage_t stage; // $DEFAULT: DT_SILVER_STAGE_INTERPOSITIVE $DESCRIPTION: "stage"
  float silver;       // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.25 $DESCRIPTION: "retained silver"
  float white;        // $MIN: 0.0 $MAX: 10.0 $DEFAULT: 4.0 $DESCRIPTION: "white relative exposure"
  float range;        // $MIN: 1.0 $MAX: 20.0 $DEFAULT: 10.0 $DESCRIPTION: "density range"
  float hold;         // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.0 $DESCRIPTION: "middle grey hold"
  float desaturation; // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.0 $DESCRIPTION: "additional desaturation"
  float edge;         // $MIN: 0.0 $MAX: 2.0 $DEFAULT: 0.0 $DESCRIPTION: "edge effect"
  float radius;       // $MIN: 1.0 $MAX: 256.0 $DEFAULT: 11.0 $DESCRIPTION: "edge radius"
  float flash;        // $MIN: 0.0 $MAX: 1.0 $DEFAULT: 0.0 $DESCRIPTION: "flash strength"
  float flash_hue;    // $MIN: 0.0 $MAX: 360.0 $DEFAULT: 40.0 $DESCRIPTION: "flash tint"
} dt_iop_silverretention_params_t;

#endif // DT_IOP_SILVERRETENTION_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

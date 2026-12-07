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

#include "iop/negadoctor/dodge.h"

#include "caches/pixelpipe_cache_alloc.h"
#include "common/conf.h"
#include "control/signal.h"
#include "control/user_message.h"
#include "develop/blend.h"
#include "develop/dev_history.h"
#include "develop/imageop_gui.h"
#include "develop/masks.h"
#include "develop/masks_group.h"
#include "develop/masks_gui.h"
#include "gui/actions/menu.h"
#include "system/macros.h"
#include "system/openmp.h"
#include "widgets/bauhaus.h"
#include "widgets/draw.h"
#include "widgets/label.h"
#include "widgets/paint.h"
#include "widgets/scroll_wrap.h"

#include <math.h>
#include <string.h>

// The light a dodge leaves at least: a hand never takes all of it away, and the log stays finite
#define DODGE_LIGHT_FLOOR 1e-3f

#define DODGE_FILTER_MODE_CONF "plugins/darkroom/negadoctor/dodge/filter_mode"

typedef enum dodge_filter_mode_t
{
  DODGE_FILTER_YMC = 0,
  DODGE_FILTER_HUE = 1
} dodge_filter_mode_t;

enum
{
  DODGE_COL_FORM_ID = 0,
  DODGE_COL_EYE,
  DODGE_COL_NAME,
  DODGE_COL_VALUE,
  DODGE_COL_COUNT
};

struct dt_negadoctor_dodge_gui_t
{
  GtkWidget *page; // the notebook page of the tab
  GtkWidget *edit; // show and edit the shapes
  GtkWidget *shape_buttons[DEVELOP_MASKS_NB_SHAPES];
  GtkWidget *dodge;
  GtkWidget *burn;
  GtkWidget *ev;
  GtkWidget *filter_mode;
  GtkWidget *filter[3]; // cyan, magenta, yellow
  GtkWidget *hue;
  GtkWidget *density;
  GtkWidget *own_grade;
  GtkWidget *grade;
  GtkWidget *list;
  GtkListStore *store;
  GtkTreeViewColumn *eye_column;
  GtkTreeViewColumn *delete_column;
  GdkPixbuf *eye_icons[2]; // shown, hidden: painted in the list's color, once it has one
  int selected; // the shape selected in the list or on the image, 0 for none
  // the tool as the widgets last showed it: a change gives the selected shape the setting that changed only
  dt_iop_negadoctor_dodge_shape_t shown;
};


/* ------------------------------------------------------------------------------------------------------------
 * The pipeline
 * ------------------------------------------------------------------------------------------------------------ */

// The slot of a shape, -1 when the params do not know it. Id 0 is no shape: an unused slot holds it.
static int _shape_index(const dt_iop_negadoctor_dodge_params_t *const dodge, const int form_id)
{
  if(form_id <= 0) return -1;
  for(int i = 0; i < NEGADOCTOR_DODGE_SHAPES; i++)
    if(dodge->shapes[i].form_id == form_id) return i;
  return -1;
}

// What a shape does, from its slot, or from the tool when the params do not know it yet: a shape drawn
// is committed before the module's params take it in, and the tool is what they give it
static dt_iop_negadoctor_dodge_shape_t _shape_settings(const dt_iop_negadoctor_dodge_params_t *const dodge,
                                                       const int form_id)
{
  const int index = _shape_index(dodge, form_id);
  if(index >= 0) return dodge->shapes[index];

  dt_iop_negadoctor_dodge_shape_t shape = { .form_id = form_id, .tool = dodge->tool, .ev = dodge->ev,
                                            .own_grade = dodge->own_grade, .grade = dodge->grade };
  for(int c = 0; c < 3; c++) shape.filter[c] = dodge->filter[c];
  return shape;
}

void dt_negadoctor_dodge_emulsions(const dt_negadoctor_multigrade_t multigrade, const float grade, float light[2])
{
  if(multigrade != DT_NEGADOCTOR_MULTIGRADE_NONE)
  {
    dt_negadoctor_multigrade_light(multigrade, grade, light);
    return;
  }

  // the hard emulsion's share, in proportion to the log of the grade between the two emulsions'. It never
  // reaches 0 or 1: an emulsion that no light reaches in the print cannot be told from one burnt black.
  const float hard = logf(fmaxf(grade, 1.0f) / NEGADOCTOR_DODGE_SOFT_GRADE)
                     / logf(NEGADOCTOR_DODGE_HARD_GRADE / NEGADOCTOR_DODGE_SOFT_GRADE);
  light[1] = CLAMPF(hard, 0.02f, 0.98f);
  light[0] = 1.0f - light[1];
}

// How much more or less light, than the print's grade gives it, a shape's grade gives each emulsion. On a
// MULTIGRADE paper, the filters' own light: one that prints slower gives less for the same EV, as under the
// enlarger.
static void _shape_emulsions(const dt_iop_negadoctor_dodge_shape_t *const shape,
                             const dt_negadoctor_multigrade_t multigrade, const float grade, float ratio[2])
{
  ratio[0] = 1.0f;
  ratio[1] = 1.0f;
  if(!shape->own_grade) return;
  float print[2];
  float own[2];
  dt_negadoctor_dodge_emulsions(multigrade, grade, print);
  dt_negadoctor_dodge_emulsions(multigrade, shape->grade, own);
  for(int e = 0; e < 2; e++) ratio[e] = own[e] / print[e];
}

gboolean dt_negadoctor_dodge_split(const dt_iop_negadoctor_dodge_params_t *const dodge,
                                   const dt_negadoctor_multigrade_t multigrade, const float grade)
{
  // the tool counts too: a shape just drawn has no slot yet and takes it
  dt_iop_negadoctor_dodge_shape_t tool = _shape_settings(dodge, 0);
  float ratio[2];
  _shape_emulsions(&tool, multigrade, grade, ratio);
  if(ratio[0] != ratio[1]) return TRUE;
  for(int i = 0; i < NEGADOCTOR_DODGE_SHAPES; i++)
  {
    if(dodge->shapes[i].form_id <= 0) continue;
    _shape_emulsions(&dodge->shapes[i], multigrade, grade, ratio);
    if(ratio[0] != ratio[1]) return TRUE;
  }
  return FALSE;
}

// The factor on the light of each layer: 2^±EV, through the filter's transmission 10^-density
static void _shape_factor(const dt_iop_negadoctor_dodge_shape_t *const shape, float factor[3])
{
  const float light = exp2f(shape->tool == DT_NEGADOCTOR_BURN ? shape->ev : -shape->ev);
  for(int c = 0; c < 3; c++) factor[c] = light * powf(10.0f, -shape->filter[c]);
}

gboolean dt_negadoctor_dodge_has_shapes(const dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece)
{
  const dt_develop_blend_params_t *const bp = (const dt_develop_blend_params_t *)piece->blendop_data;
  if(IS_NULL_PTR(bp)) return FALSE;
  return dt_masks_group_copy_members(dt_masks_get_from_id_in_pipe(pipe, bp->mask_id), NULL, 0) > 0;
}

// Add the light of one shape to the map, F - 1 per layer: its mask times its factor - 1, the change of light
// going through the shape's grade, which gives each emulsion its ratio of it. Light held back is held back while
// the light of that grade is given, and of an emulsion it takes no more than that light gave it.
static void _map_add(float *const restrict map, const float *const restrict mask, const size_t npixels,
                     const float factor[3], const float ratio, const float opacity, const gboolean inverse)
{
  float gain[3];
  for(int c = 0; c < 3; c++)
    gain[c] = opacity * (factor[c] - 1.0f) * ((factor[c] < 1.0f) ? fminf(ratio, 1.0f) : ratio);
  __OMP_PARALLEL_FOR_SIMD__(aligned(map, mask : 64) if(npixels > 10000))
  for(size_t k = 0; k < npixels; k++)
  {
    const float m = inverse ? 1.0f - mask[k] : mask[k];
    for(int c = 0; c < 3; c++) map[4 * k + c] += m * gain[c];
  }
}

// log10 of the factor on the light, never below the floor
static void _map_log(float *const restrict map, const size_t npixels)
{
  __OMP_PARALLEL_FOR_SIMD__(aligned(map : 64) if(npixels > 10000))
  for(size_t k = 0; k < npixels; k++)
  {
    for(int c = 0; c < 3; c++) map[4 * k + c] = log10f(fmaxf(1.0f + map[4 * k + c], DODGE_LIGHT_FLOOR));
    map[4 * k + 3] = 0.0f;
  }
}

int dt_negadoctor_dodge_map(dt_iop_module_t *self, const dt_dev_pixelpipe_t *pipe,
                            const dt_dev_pixelpipe_iop_t *piece, const dt_iop_negadoctor_dodge_params_t *dodge,
                            const dt_negadoctor_multigrade_t multigrade, const float grade, const dt_iop_roi_t *roi,
                            float *const map, float *const map_hard)
{
  // The group id is the piece's and the shapes the run's: never the GUI's blend params and dev->forms
  const dt_develop_blend_params_t *const bp = (const dt_develop_blend_params_t *)piece->blendop_data;
  if(IS_NULL_PTR(bp)) return 0;

  dt_masks_member_t members[NEGADOCTOR_DODGE_SHAPES];
  const guint count = MIN(dt_masks_group_copy_members(dt_masks_get_from_id_in_pipe(pipe, bp->mask_id), members,
                                                      NEGADOCTOR_DODGE_SHAPES),
                          NEGADOCTOR_DODGE_SHAPES);

  const size_t npixels = (size_t)roi->width * roi->height;
  float *mask = NULL;
  for(guint i = 0; i < count; i++)
  {
    // a shape hidden from the list does nothing either
    if(members[i].state & DT_MASKS_STATE_HIDDEN) continue;
    dt_masks_form_t *form = dt_masks_get_from_id_in_pipe(pipe, members[i].formid);
    if(IS_NULL_PTR(form) || !dt_masks_form_is_in_roi(self, pipe, piece, form, roi, roi)) continue;

    const dt_iop_negadoctor_dodge_shape_t shape = _shape_settings(dodge, members[i].formid);
    float factor[3];
    _shape_factor(&shape, factor);
    if(factor[0] == 1.0f && factor[1] == 1.0f && factor[2] == 1.0f) continue;

    // the first shape that changes the light here: the buffer of the masks, and the light unchanged so far
    if(IS_NULL_PTR(mask))
    {
      mask = dt_pixelpipe_cache_alloc_align_float(npixels, pipe);
      if(IS_NULL_PTR(mask)) return -1;
      memset(map, 0, 4 * npixels * sizeof(float));
      if(!IS_NULL_PTR(map_hard)) memset(map_hard, 0, 4 * npixels * sizeof(float));
    }

    memset(mask, 0, npixels * sizeof(float));
    const dt_masks_raster_result_t rendered = dt_masks_group_render_roi(self, pipe, piece, form, roi, mask);
    if(rendered == DT_MASKS_RASTER_ERROR)
    {
      dt_pixelpipe_cache_free_align(mask);
      return -1;
    }
    if(rendered == DT_MASKS_RASTER_OK)
    {
      const gboolean inverse = (members[i].state & DT_MASKS_STATE_INVERSE) != 0;
      float ratio[2] = { 1.0f, 1.0f };
      if(!IS_NULL_PTR(map_hard)) _shape_emulsions(&shape, multigrade, grade, ratio);
      _map_add(map, mask, npixels, factor, ratio[0], members[i].opacity, inverse);
      if(!IS_NULL_PTR(map_hard)) _map_add(map_hard, mask, npixels, factor, ratio[1], members[i].opacity, inverse);
    }
  }

  if(IS_NULL_PTR(mask)) return 0;
  dt_pixelpipe_cache_free_align(mask);

  _map_log(map, npixels);
  if(!IS_NULL_PTR(map_hard)) _map_log(map_hard, npixels);
  return 1;
}


/* ------------------------------------------------------------------------------------------------------------
 * The filter, as Y, M, C densities or as the hue of the color the filter shows and the density of that color
 * ------------------------------------------------------------------------------------------------------------ */

// The hue, in degrees, and the density of the filter's color, over its neutral part, min(C, M, Y), which the
// hue leaves alone. A neutral filter has no hue: @p hue is left as it was.
static void _filter_to_hue(const float filter[3], float *const hue, float *const density)
{
  const float neutral = fminf(filter[0], fminf(filter[1], filter[2]));
  const float d = fmaxf(filter[0], fmaxf(filter[1], filter[2])) - neutral;
  *density = d;
  if(d <= 0.0f) return;

  // the color the filter shows, as RGB from 0 to 1: the layer it holds back least passes it all
  float rgb[3];
  for(int c = 0; c < 3; c++) rgb[c] = 1.0f - (filter[c] - neutral) / d;
  float h;
  if(rgb[0] == 1.0f)
    h = 60.0f * (rgb[1] - rgb[2]);
  else if(rgb[1] == 1.0f)
    h = 60.0f * (2.0f + rgb[2] - rgb[0]);
  else
    h = 60.0f * (4.0f + rgb[0] - rgb[1]);
  *hue = (h < 0.0f) ? h + 360.0f : h;
}

// The filter of that hue and density, its neutral part kept
static void _filter_from_hue(float filter[3], const float hue, const float density)
{
  const float neutral = fminf(filter[0], fminf(filter[1], filter[2]));
  // the fully saturated color of the hue, as in HSV at full saturation and value
  const float h = fmodf(hue, 360.0f) / 60.0f;
  const float x = 1.0f - fabsf(fmodf(h, 2.0f) - 1.0f);
  const int sector = (int)h;
  const float rgb[6][3] = { { 1.0f, x, 0.0f }, { x, 1.0f, 0.0f }, { 0.0f, 1.0f, x },
                            { 0.0f, x, 1.0f }, { x, 0.0f, 1.0f }, { 1.0f, 0.0f, x } };
  for(int c = 0; c < 3; c++) filter[c] = neutral + density * (1.0f - rgb[CLAMP(sector, 0, 5)][c]);
}


/* ------------------------------------------------------------------------------------------------------------
 * The GUI
 * ------------------------------------------------------------------------------------------------------------ */

static gboolean _armed(const dt_negadoctor_dodge_gui_t *const g)
{
  // a shape button is pressed exactly while a creation session of this module runs
  for(int i = 0; i < DEVELOP_MASKS_NB_SHAPES; i++)
    if(!IS_NULL_PTR(g->shape_buttons[i]) && gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g->shape_buttons[i])))
      return TRUE;
  return FALSE;
}

static gboolean _page_shown(const dt_negadoctor_dodge_gui_t *const g)
{
  GtkNotebook *notebook = GTK_NOTEBOOK(gtk_widget_get_parent(g->page));
  return gtk_notebook_get_nth_page(notebook, gtk_notebook_get_current_page(notebook)) == g->page;
}

static guint _shapes_count(dt_iop_module_t *self)
{
  return dt_masks_group_copy_members(dt_masks_get_from_id(self->dev, self->blend_params->mask_id), NULL, 0);
}

// The tool's setting of a shape committed: now while a creation session is armed, which an edit made off the
// canvas would end, otherwise as any edit
static void _commit(dt_iop_module_t *self)
{
  if(_armed(dt_negadoctor_dodge_gui(self)))
    dt_dev_history_commit_item_from_gui(self->dev, self, TRUE);
  else
    dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

// The shapes of the module's group, in its order, each with what it does: a shape the params do not know takes
// the tool. A shape beyond the slots is not kept: it shows and does what the tool does.
static void _resync(dt_iop_module_t *self)
{
  dt_iop_negadoctor_dodge_params_t *const dodge = dt_negadoctor_dodge_params(self);
  dt_masks_member_t members[NEGADOCTOR_DODGE_SHAPES];
  const guint count = MIN(dt_masks_group_copy_members(dt_masks_get_from_id(self->dev, self->blend_params->mask_id),
                                                      members, NEGADOCTOR_DODGE_SHAPES),
                          NEGADOCTOR_DODGE_SHAPES);

  dt_iop_negadoctor_dodge_shape_t shapes[NEGADOCTOR_DODGE_SHAPES];
  memset(shapes, 0, sizeof(shapes));
  for(guint i = 0; i < count; i++) shapes[i] = _shape_settings(dodge, members[i].formid);
  memcpy(dodge->shapes, shapes, sizeof(shapes));
}

static gchar *_shape_value(const dt_iop_negadoctor_dodge_shape_t *const shape)
{
  return g_strdup_printf(_("%+.2f EV"), shape->tool == DT_NEGADOCTOR_BURN ? shape->ev : -shape->ev);
}

static void _list_select_row(dt_negadoctor_dodge_gui_t *g, const int form_id)
{
  GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(g->list));
  GtkTreeModel *model = GTK_TREE_MODEL(g->store);
  GtkTreeIter iter;
  for(gboolean valid = gtk_tree_model_get_iter_first(model, &iter); valid; valid = gtk_tree_model_iter_next(model, &iter))
  {
    int row_id = 0;
    gtk_tree_model_get(model, &iter, DODGE_COL_FORM_ID, &row_id, -1);
    if(row_id == form_id)
    {
      gtk_tree_selection_select_iter(selection, &iter);
      return;
    }
  }
  gtk_tree_selection_unselect_all(selection);
}

// The eye of the parametric mask's channels, crossed out for a hidden shape, in the list's text color
static GdkPixbuf *_eye_icon(dt_negadoctor_dodge_gui_t *g, const gboolean hidden)
{
  if(IS_NULL_PTR(g->eye_icons[hidden]))
    g->eye_icons[hidden]
        = dt_draw_paint_to_pixbuf(g->list, 14, hidden ? CPF_ACTIVE : 0, dtgtk_cairo_paint_eye_toggle);
  return g->eye_icons[hidden];
}

static void _eye_icons_drop(dt_negadoctor_dodge_gui_t *g)
{
  for(int k = 0; k < 2; k++)
    if(!IS_NULL_PTR(g->eye_icons[k]))
    {
      g_object_unref(g->eye_icons[k]);
      g->eye_icons[k] = NULL;
    }
}

static void _list_refresh(dt_iop_module_t *self)
{
  dt_negadoctor_dodge_gui_t *g = dt_negadoctor_dodge_gui(self);
  const dt_iop_negadoctor_dodge_params_t *const dodge = dt_negadoctor_dodge_params(self);
  const int group_id = self->blend_params->mask_id;

  dt_gui_freeze_begin();
  gtk_list_store_clear(g->store);
  for(int i = 0; i < NEGADOCTOR_DODGE_SHAPES; i++)
  {
    dt_masks_form_info_t info;
    dt_masks_member_t member = { 0 };
    if(dodge->shapes[i].form_id <= 0
       || !dt_masks_form_get_info(dt_masks_get_from_id(self->dev, dodge->shapes[i].form_id), &info)
       || dt_masks_group_get_member(self->dev, group_id, dodge->shapes[i].form_id, &member) != DT_MASKS_OK)
      continue;

    gchar *value = _shape_value(&dodge->shapes[i]);
    gtk_list_store_insert_with_values(g->store, NULL, -1, DODGE_COL_FORM_ID, dodge->shapes[i].form_id,
                                      DODGE_COL_EYE, _eye_icon(g, (member.state & DT_MASKS_STATE_HIDDEN) != 0),
                                      DODGE_COL_NAME, info.name, DODGE_COL_VALUE, value, -1);
    dt_free(value);
  }
  _list_select_row(g, g->selected);
  dt_gui_freeze_end();
}

// The widgets of the tool from the params, in the filter's mode
static void _tool_show(dt_iop_module_t *self)
{
  dt_negadoctor_dodge_gui_t *g = dt_negadoctor_dodge_gui(self);
  const dt_iop_negadoctor_dodge_params_t *const dodge = dt_negadoctor_dodge_params(self);

  dt_gui_freeze_begin();
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->dodge), dodge->tool == DT_NEGADOCTOR_DODGE);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->burn), dodge->tool == DT_NEGADOCTOR_BURN);
  dt_bauhaus_slider_set(g->ev, dodge->ev);
  for(int c = 0; c < 3; c++) dt_bauhaus_slider_set(g->filter[c], dodge->filter[c]);
  float hue = dt_bauhaus_slider_get(g->hue);
  float density = 0.0f;
  _filter_to_hue(dodge->filter, &hue, &density);
  dt_bauhaus_slider_set(g->hue, hue);
  dt_bauhaus_slider_set(g->density, density);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->own_grade), dodge->own_grade);
  dt_bauhaus_slider_set(g->grade, dodge->grade);
  gtk_widget_set_sensitive(g->grade, dodge->own_grade);

  const gboolean by_hue = (dt_bauhaus_combobox_get(g->filter_mode) == DODGE_FILTER_HUE);
  for(int c = 0; c < 3; c++) gtk_widget_set_visible(g->filter[c], !by_hue);
  gtk_widget_set_visible(g->hue, by_hue);
  gtk_widget_set_visible(g->density, by_hue);
  dt_gui_freeze_end();

  g->shown = _shape_settings(dodge, 0);
}

// The tool shows the selected shape, and the list selects it
static void _select(dt_iop_module_t *self, const int form_id)
{
  dt_negadoctor_dodge_gui_t *g = dt_negadoctor_dodge_gui(self);
  dt_iop_negadoctor_dodge_params_t *const dodge = dt_negadoctor_dodge_params(self);
  const int index = (form_id > 0) ? _shape_index(dodge, form_id) : -1;
  g->selected = (index >= 0) ? form_id : 0;
  if(index >= 0)
  {
    dodge->tool = dodge->shapes[index].tool;
    dodge->ev = dodge->shapes[index].ev;
    for(int c = 0; c < 3; c++) dodge->filter[c] = dodge->shapes[index].filter[c];
    dodge->own_grade = dodge->shapes[index].own_grade;
    dodge->grade = dodge->shapes[index].grade;
  }
  _tool_show(self);

  dt_gui_freeze_begin();
  _list_select_row(g, g->selected);
  dt_gui_freeze_end();
}

// Show the module's shapes on the image to edit them, or hide them. Without a shape, there is nothing to show.
static void _shapes_show(dt_iop_module_t *self, const gboolean show)
{
  dt_negadoctor_dodge_gui_t *g = dt_negadoctor_dodge_gui(self);
  const gboolean shown = show && _shapes_count(self) > 0;
  // clearing the shapes shown deselects, through masks_selection_changed(): the shape selected stays so
  const int selected = g->selected;
  dt_masks_set_edit_mode(self, shown ? DT_MASKS_EDIT_FULL : DT_MASKS_EDIT_OFF);
  if(g->selected != selected) _select(self, selected);
  if(shown && g->selected > 0) dt_masks_gui_select_member(self->dev, g->selected);

  dt_gui_freeze_begin();
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->edit), shown);
  dt_gui_freeze_end();
}

void dt_negadoctor_dodge_gui_changed(dt_iop_module_t *self)
{
  const dt_negadoctor_dodge_gui_t *const g = dt_negadoctor_dodge_gui(self);
  dt_iop_negadoctor_dodge_params_t *const dodge = dt_negadoctor_dodge_params(self);
  const dt_iop_negadoctor_dodge_shape_t tool = _shape_settings(dodge, 0);
  const int index = (g->selected > 0) ? _shape_index(dodge, g->selected) : -1;

  // the selected shape takes the setting that changed, and keeps the others
  if(index >= 0)
  {
    dt_iop_negadoctor_dodge_shape_t *const shape = &dodge->shapes[index];
    if(tool.tool != g->shown.tool) shape->tool = tool.tool;
    if(tool.ev != g->shown.ev) shape->ev = tool.ev;
    for(int c = 0; c < 3; c++)
      if(tool.filter[c] != g->shown.filter[c]) shape->filter[c] = tool.filter[c];
    if(tool.own_grade != g->shown.own_grade) shape->own_grade = tool.own_grade;
    if(tool.grade != g->shown.grade) shape->grade = tool.grade;
  }

  _tool_show(self);
  _list_refresh(self);
}

static gboolean _tool_callback(GtkWidget *button, GdkEventButton *event __attribute__((unused)),
                               dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return FALSE;
  const dt_negadoctor_dodge_gui_t *const g = dt_negadoctor_dodge_gui(self);
  dt_negadoctor_dodge_params(self)->tool = (button == g->burn) ? DT_NEGADOCTOR_BURN : DT_NEGADOCTOR_DODGE;
  dt_negadoctor_dodge_gui_changed(self);
  _commit(self);
  return TRUE;
}

static void _hue_callback(GtkWidget *slider __attribute__((unused)), dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_negadoctor_dodge_gui_t *g = dt_negadoctor_dodge_gui(self);
  _filter_from_hue(dt_negadoctor_dodge_params(self)->filter, dt_bauhaus_slider_get(g->hue),
                   dt_bauhaus_slider_get(g->density));
  dt_negadoctor_dodge_gui_changed(self);
  _commit(self);
}

static void _filter_mode_callback(GtkWidget *combobox, dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  dt_conf_set_int(DODGE_FILTER_MODE_CONF, dt_bauhaus_combobox_get(combobox));
  _tool_show(self);
}

static gboolean _shape_can_start(GtkWidget *button __attribute__((unused)), dt_iop_module_t *self,
                                 dt_masks_type_t type __attribute__((unused)),
                                 gpointer user_data __attribute__((unused)))
{
  if(_shapes_count(self) >= NEGADOCTOR_DODGE_SHAPES)
  {
    dt_control_log(_("Dodge and burn holds %d shapes at most"), NEGADOCTOR_DODGE_SHAPES);
    return FALSE;
  }
  // the module on, else no shape is drawn, and with the focus
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->gui->off), TRUE);
  dt_iop_request_focus(self);
  // the tool sets the shapes about to be drawn, no longer the one selected
  _select(self, 0);
  return TRUE;
}

static dt_masks_type_t _shape_form_type(dt_iop_module_t *self __attribute__((unused)), dt_masks_type_t type,
                                        gpointer user_data __attribute__((unused)))
{
  // the module's own shapes: private, no other module's mask shows them, but created with the
  // drawn masks' settings rather than retouch's
  return type | DT_MASKS_MODULE_OWNED;
}

static gboolean _edit_callback(GtkWidget *widget __attribute__((unused)),
                               GdkEventButton *event __attribute__((unused)), dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return FALSE;
  // without the focus, take it: gui_focus() shows the shapes
  if(self->dev->gui_module != self)
  {
    dt_iop_request_focus(self);
    return TRUE;
  }
  _shapes_show(self, self->dev->form_gui->edit_mode == DT_MASKS_EDIT_OFF);
  return TRUE;
}

static void _shape_delete(dt_iop_module_t *self, const int form_id)
{
  dt_masks_form_t *form = dt_masks_get_from_id(self->dev, form_id);
  if(IS_NULL_PTR(form)) return;
  dt_negadoctor_dodge_gui_t *g = dt_negadoctor_dodge_gui(self);
  const int group_id = self->blend_params->mask_id;
  const gboolean shown = (self->dev->form_gui->edit_mode != DT_MASKS_EDIT_OFF);

  // the shapes shown are a copy of the group, which the delete changes
  dt_masks_change_form_gui(self->dev, NULL);
  dt_masks_form_delete(self->dev, self, NULL, form);
  if(g->selected == form_id) g->selected = 0;

  // post_history_commit() takes the shape out of the params
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
  DT_DEBUG_CONTROL_SIGNAL_RAISE(dt_control_signal_get_global(), DT_SIGNAL_MASK_CHANGED, form_id, group_id,
                                DT_MASKS_EVENT_REMOVE);
  _shapes_show(self, shown);
}

// Hide a shape and what it does, or show it again: it leaves the shapes shown on the image, and the map
static void _shape_toggle_hidden(dt_iop_module_t *self, const int form_id)
{
  if(dt_masks_group_set_member_operation(self->dev, self->blend_params->mask_id, form_id, DT_MASKS_STATE_HIDDEN,
                                         NULL)
     != DT_MASKS_OK)
    return;
  const gboolean shown = (self->dev->gui_module == self && !IS_NULL_PTR(self->dev->form_gui)
                          && self->dev->form_gui->edit_mode != DT_MASKS_EDIT_OFF);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
  _list_refresh(self);
  // the shapes shown are a copy of the group, made again without the hidden ones
  _shapes_show(self, shown);
}

static void _shape_duplicate(dt_iop_module_t *self, const int form_id)
{
  if(_shapes_count(self) >= NEGADOCTOR_DODGE_SHAPES)
  {
    dt_control_log(_("Dodge and burn holds %d shapes at most"), NEGADOCTOR_DODGE_SHAPES);
    return;
  }
  const int group_id = self->blend_params->mask_id;
  const int copy = dt_masks_form_duplicate_in_group(self->dev, group_id, form_id);
  if(copy <= 0) return;

  // the copy does what the shape does, not what the tool does
  dt_iop_negadoctor_dodge_params_t *const dodge = dt_negadoctor_dodge_params(self);
  _resync(self);
  const int from = _shape_index(dodge, form_id);
  const int to = _shape_index(dodge, copy);
  if(from >= 0 && to >= 0)
  {
    dodge->shapes[to] = dodge->shapes[from];
    dodge->shapes[to].form_id = copy;
  }
  dt_negadoctor_dodge_gui(self)->selected = copy;

  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
  DT_DEBUG_CONTROL_SIGNAL_RAISE(dt_control_signal_get_global(), DT_SIGNAL_MASK_CHANGED, copy, group_id,
                                DT_MASKS_EVENT_ADD);
  _shapes_show(self, self->dev->gui_module == self && _page_shown(dt_negadoctor_dodge_gui(self)));
}

static void _menu_duplicate_callback(GtkWidget *item, gpointer user_data)
{
  _shape_duplicate((dt_iop_module_t *)user_data, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "form-id")));
}

static void _menu_delete_callback(GtkWidget *item, gpointer user_data)
{
  _shape_delete((dt_iop_module_t *)user_data, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(item), "form-id")));
}

// A row clicked: its shape is selected, in the tool and on the image
static void _list_activate(dt_iop_module_t *self, const int form_id)
{
  _select(self, form_id);

  // the shape is edited on the image too: with the focus, gui_focus() shows the shapes
  if(self->dev->gui_module != self)
    dt_iop_request_focus(self);
  else
    _shapes_show(self, TRUE);
}

static void _list_selection_changed(GtkTreeSelection *selection, dt_iop_module_t *self)
{
  if(dt_gui_widgets_suppressed()) return;
  GtkTreeModel *model = NULL;
  GtkTreeIter iter;
  if(!gtk_tree_selection_get_selected(selection, &model, &iter)) return;

  int form_id = 0;
  gtk_tree_model_get(model, &iter, DODGE_COL_FORM_ID, &form_id, -1);
  _list_activate(self, form_id);
}

static gboolean _list_button_pressed(GtkWidget *view, GdkEventButton *event, dt_iop_module_t *self)
{
  if(event->type != GDK_BUTTON_PRESS) return FALSE;
  dt_negadoctor_dodge_gui_t *g = dt_negadoctor_dodge_gui(self);

  GtkTreePath *path = NULL;
  GtkTreeViewColumn *column = NULL;
  if(!gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(view), (gint)event->x, (gint)event->y, &path, &column, NULL, NULL))
    return FALSE;
  GtkTreeIter iter;
  int form_id = 0;
  if(gtk_tree_model_get_iter(GTK_TREE_MODEL(g->store), &iter, path))
    gtk_tree_model_get(GTK_TREE_MODEL(g->store), &iter, DODGE_COL_FORM_ID, &form_id, -1);
  gtk_tree_path_free(path);
  if(form_id <= 0) return FALSE;

  if(event->button == GDK_BUTTON_PRIMARY && column == g->delete_column)
  {
    _shape_delete(self, form_id);
    return TRUE;
  }
  if(event->button == GDK_BUTTON_PRIMARY && column == g->eye_column)
  {
    _shape_toggle_hidden(self, form_id);
    return TRUE;
  }
  // the row already selected changes no selection, so says nothing: the shape is selected again here
  if(event->button == GDK_BUTTON_PRIMARY
     && gtk_tree_selection_iter_is_selected(gtk_tree_view_get_selection(GTK_TREE_VIEW(view)), &iter))
  {
    _list_activate(self, form_id);
    return FALSE;
  }
  if(event->button != GDK_BUTTON_SECONDARY) return FALSE;

  // the row right-clicked is the shape the menu acts on, and the one selected
  gtk_tree_selection_select_iter(gtk_tree_view_get_selection(GTK_TREE_VIEW(view)), &iter);
  GtkWidget *menu = gtk_menu_new();
  GtkWidget *item = ctx_gtk_menu_item_new_with_markup(_("Duplicate shape"), menu, _menu_duplicate_callback, self);
  g_object_set_data(G_OBJECT(item), "form-id", GINT_TO_POINTER(form_id));
  item = ctx_gtk_menu_item_new_with_markup(_("Delete shape"), menu, _menu_delete_callback, self);
  g_object_set_data(G_OBJECT(item), "form-id", GINT_TO_POINTER(form_id));
  g_signal_connect(G_OBJECT(menu), "selection-done", G_CALLBACK(gtk_widget_destroy), NULL);
  gtk_widget_show_all(menu);
  gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
  return TRUE;
}

static gboolean _list_query_tooltip(GtkWidget *view, gint x, gint y, gboolean keyboard_tip, GtkTooltip *tooltip,
                                    dt_iop_module_t *self)
{
  if(keyboard_tip) return FALSE;
  gint bx = 0;
  gint by = 0;
  gtk_tree_view_convert_widget_to_bin_window_coords(GTK_TREE_VIEW(view), x, y, &bx, &by);
  GtkTreePath *path = NULL;
  GtkTreeViewColumn *column = NULL;
  if(!gtk_tree_view_get_path_at_pos(GTK_TREE_VIEW(view), bx, by, &path, &column, NULL, NULL)) return FALSE;
  gtk_tree_path_free(path);
  const dt_negadoctor_dodge_gui_t *const g = dt_negadoctor_dodge_gui(self);
  if(column == g->delete_column)
    gtk_tooltip_set_text(tooltip, _("Delete this shape"));
  else if(column == g->eye_column)
    gtk_tooltip_set_text(tooltip, _("Show or hide this shape and its effect"));
  else
    gtk_tooltip_set_text(tooltip, _("Click a shape to select it and edit what it does.\n"
                                    "Right-click to duplicate or delete it."));
  return TRUE;
}

static void _list_style_updated(GtkWidget *widget __attribute__((unused)), dt_iop_module_t *self)
{
  // the icons take the text color of the new style
  dt_negadoctor_dodge_gui_t *g = dt_negadoctor_dodge_gui(self);
  if(IS_NULL_PTR(g) || IS_NULL_PTR(self->dev) || IS_NULL_PTR(self->blend_params)) return;
  _eye_icons_drop(g);
  _list_refresh(self);
}

static void _page_switched(GtkNotebook *notebook __attribute__((unused)), GtkWidget *page,
                           guint page_num __attribute__((unused)), dt_iop_module_t *self)
{
  // the shapes show on the image while this tab does; the instance that registers the shortcuts
  // at startup has no develop
  if(IS_NULL_PTR(self->dev) || self->dev->gui_module != self || IS_NULL_PTR(self->dev->form_gui)) return;
  _shapes_show(self, page == dt_negadoctor_dodge_gui(self)->page);
}

// The icons of the tools: a dodger, a disc on a wire, and a card with a hole, to burn through it
static void _paint_dodge(cairo_t *cr, gint x, gint y, gint w, gint h, gint flags __attribute__((unused)),
                         void *data __attribute__((unused)))
{
  const double s = MIN(w, h);
  cairo_save(cr);
  cairo_translate(cr, x + (w - s) / 2.0, y + (h - s) / 2.0);
  cairo_scale(cr, s, s);
  cairo_set_line_width(cr, 0.1);
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  cairo_arc(cr, 0.38, 0.38, 0.3, 0.0, 2.0 * M_PI);
  cairo_fill(cr);
  cairo_move_to(cr, 0.6, 0.6);
  cairo_line_to(cr, 0.95, 0.95);
  cairo_stroke(cr);
  cairo_restore(cr);
}

static void _paint_burn(cairo_t *cr, gint x, gint y, gint w, gint h, gint flags __attribute__((unused)),
                        void *data __attribute__((unused)))
{
  const double s = MIN(w, h);
  cairo_save(cr);
  cairo_translate(cr, x + (w - s) / 2.0, y + (h - s) / 2.0);
  cairo_scale(cr, s, s);
  cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
  cairo_rectangle(cr, 0.05, 0.1, 0.9, 0.8);
  cairo_new_sub_path(cr);
  cairo_arc(cr, 0.5, 0.5, 0.2, 0.0, 2.0 * M_PI);
  cairo_fill(cr);
  cairo_restore(cr);
}

static GtkWidget *_filter_slider(dt_iop_module_t *self, const int c, const char *label)
{
  gchar *param = g_strdup_printf("dodge.filter[%d]", c);
  GtkWidget *slider = dt_bauhaus_slider_from_params(self, param);
  dt_free(param);
  dt_bauhaus_widget_set_label(slider, label);
  dt_bauhaus_slider_set_soft_max(slider, 0.5f);
  dt_bauhaus_slider_set_factor(slider, 100.0f);
  dt_bauhaus_slider_set_digits(slider, 0);
  dt_bauhaus_slider_set_format(slider, _(" CC"));
  g_object_set_data(G_OBJECT(slider), "dt-masks-tool-setting", GINT_TO_POINTER(TRUE));
  gtk_widget_set_tooltip_text(slider, _("A color filter held over the shape's area, as on an enlarger's\n"
                                        "color head: its density in CC on the layer it holds back.\n"
                                        "10 CC is a density of 0.10."));
  return slider;
}

dt_negadoctor_dodge_gui_t *dt_negadoctor_dodge_gui_init(dt_iop_module_t *self)
{
  dt_negadoctor_dodge_gui_t *g = (dt_negadoctor_dodge_gui_t *)g_malloc0(sizeof(dt_negadoctor_dodge_gui_t));
  g->page = self->gui->widget;
  g_signal_connect(G_OBJECT(gtk_widget_get_parent(g->page)), "switch-page", G_CALLBACK(_page_switched), self);

  // the shapes, and the button that shows them on the image
  GtkWidget *shapes_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING);
  gtk_box_pack_start(GTK_BOX(shapes_row), dt_ui_label_new(_("shapes:")), TRUE, TRUE, 0);
  g->edit = dt_iop_togglebutton_new(self, N_("dodge and burn"), N_("Show and edit the shapes"), NULL,
                                    G_CALLBACK(_edit_callback), TRUE, 0, 0, dtgtk_cairo_paint_masks_edit,
                                    shapes_row);
  const dt_masks_shape_buttons_config_t shape_buttons_config = {
    .dev = self->dev,
    .owner_module = self,
    .creation_module = self,
    .buttons = g->shape_buttons,
    .types = NULL,
    .action_section = N_("dodge and burn"),
    .flags = DT_MASKS_SHAPE_BUTTONS_ALL,
    .register_flags = DT_MASKS_SHAPE_BUTTONS_ALL,
    .local = TRUE,
    .user_data = NULL,
    .can_start = _shape_can_start,
    .form_type = _shape_form_type,
    .started = NULL,
    .exited = NULL,
  };
  gtk_box_pack_start(GTK_BOX(shapes_row), dt_masks_shape_buttons_create(&shape_buttons_config), FALSE, FALSE, 0);
  gtk_widget_set_tooltip_text(shapes_row, _("Choose dodge or burn, then a shape, and draw it on the image.\n"
                                            "The shapes drawn take the tool's settings."));
  gtk_box_pack_start(GTK_BOX(g->page), shapes_row, FALSE, FALSE, 0);

  // the tool
  GtkWidget *tool_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING);
  gtk_box_pack_start(GTK_BOX(tool_row), dt_ui_label_new(_("tool:")), TRUE, TRUE, 0);
  g->dodge = dt_iop_togglebutton_new(self, N_("dodge and burn"), N_("Dodge"), NULL, G_CALLBACK(_tool_callback),
                                     TRUE, 0, 0, _paint_dodge, tool_row);
  gtk_widget_set_tooltip_text(g->dodge, _("Dodge: the shape holds back light from its area, as a hand or a\n"
                                          "dodging tool under the enlarger. Clicked with a shape selected,\n"
                                          "it makes that shape a dodge."));
  g->burn = dt_iop_togglebutton_new(self, N_("dodge and burn"), N_("Burn"), NULL, G_CALLBACK(_tool_callback),
                                    TRUE, 0, 0, _paint_burn, tool_row);
  gtk_widget_set_tooltip_text(g->burn, _("Burn: the shape gives its area more light, as an exposure made\n"
                                         "through a hole in a card. A negative's print darkens there;\n"
                                         "a slide printed on Cibachrome, a positive paper, lightens.\n"
                                         "Clicked with a shape selected, it makes that shape a burn."));
  gtk_box_pack_start(GTK_BOX(g->page), tool_row, FALSE, FALSE, 0);

  g->ev = dt_bauhaus_slider_from_params(self, "dodge.ev");
  dt_bauhaus_slider_set_soft_max(g->ev, 2.0f);
  dt_bauhaus_slider_set_format(g->ev, _(" EV"));
  g_object_set_data(G_OBJECT(g->ev), "dt-masks-tool-setting", GINT_TO_POINTER(TRUE));
  gtk_widget_set_tooltip_text(g->ev, _("How much light the shape takes away or adds, in EV:\n"
                                       "1 EV halves or doubles the light of its area, as halving or\n"
                                       "doubling its exposure time under the enlarger.\n"
                                       "The light adds up where shapes overlap, and mixes along their\n"
                                       "feathered edges as it does under a hand held above the paper."));

  // the filter, as an enlarger's color head sets it or as a color and its density
  g->filter_mode = dt_bauhaus_combobox_new(dt_bauhaus_get_global(), DT_GUI_MODULE(self));
  dt_bauhaus_widget_set_label(g->filter_mode, N_("filter"));
  dt_bauhaus_combobox_add(g->filter_mode, _("yellow, magenta, cyan"));
  dt_bauhaus_combobox_add(g->filter_mode, _("hue and density"));
  dt_bauhaus_combobox_set(g->filter_mode, CLAMP(dt_conf_get_int(DODGE_FILTER_MODE_CONF), 0, 1));
  gtk_widget_set_tooltip_text(g->filter_mode, _("How the filter is set: its density on each layer, as an\n"
                                                "enlarger's color head does, or the color it shows and its\n"
                                                "density. Both set the same filter."));
  g_signal_connect(G_OBJECT(g->filter_mode), "value-changed", G_CALLBACK(_filter_mode_callback), self);
  gtk_box_pack_start(GTK_BOX(g->page), g->filter_mode, FALSE, FALSE, 0);

  g->filter[2] = _filter_slider(self, 2, N_("yellow"));
  g->filter[1] = _filter_slider(self, 1, N_("magenta"));
  g->filter[0] = _filter_slider(self, 0, N_("cyan"));

  g->hue = dt_bauhaus_slider_new_with_range(dt_bauhaus_get_global(), DT_GUI_MODULE(self), 0.0f, 360.0f, 1.0f,
                                            0.0f, 0);
  dt_bauhaus_widget_set_label(g->hue, N_("filter hue"));
  dt_bauhaus_slider_set_format(g->hue, "°");
  for(int k = 0; k <= 6; k++)
  {
    float rgb[3] = { 0.0f, 0.0f, 0.0f };
    _filter_from_hue(rgb, 60.0f * k, 1.0f);
    dt_bauhaus_slider_set_stop(g->hue, k / 6.0f, 1.0f - rgb[0], 1.0f - rgb[1], 1.0f - rgb[2]);
  }
  gtk_widget_set_tooltip_text(g->hue, _("The color the filter shows"));
  g_signal_connect(G_OBJECT(g->hue), "value-changed", G_CALLBACK(_hue_callback), self);
  gtk_box_pack_start(GTK_BOX(g->page), g->hue, FALSE, FALSE, 0);

  g->density = dt_bauhaus_slider_new_with_range(dt_bauhaus_get_global(), DT_GUI_MODULE(self), 0.0f, 1.5f, 0.0f,
                                                0.0f, 2);
  dt_bauhaus_widget_set_label(g->density, N_("filter density"));
  dt_bauhaus_slider_set_soft_max(g->density, 0.5f);
  dt_bauhaus_slider_set_factor(g->density, 100.0f);
  dt_bauhaus_slider_set_digits(g->density, 0);
  dt_bauhaus_slider_set_format(g->density, _(" CC"));
  gtk_widget_set_tooltip_text(g->density, _("The filter's density, in CC, on the layers its color holds back.\n"
                                            "A neutral density the yellow, magenta and cyan share is kept."));
  g_signal_connect(G_OBJECT(g->density), "value-changed", G_CALLBACK(_hue_callback), self);
  gtk_box_pack_start(GTK_BOX(g->page), g->density, FALSE, FALSE, 0);

  // the grade, as a multigrade filter under the enlarger gives it
  g->own_grade = dt_bauhaus_toggle_from_params(self, "dodge.own_grade");
  g_object_set_data(G_OBJECT(g->own_grade), "dt-masks-tool-setting", GINT_TO_POINTER(TRUE));
  gtk_widget_set_tooltip_text(g->own_grade, _("Burn or dodge this shape through a grade of its own, as split-grade\n"
                                              "printing does under a multigrade filter: the paper then takes the\n"
                                              "light on a soft and a hard emulsion. Unchecked, the shape's light\n"
                                              "goes through the print's grade."));
  g->grade = dt_bauhaus_slider_from_params(self, "dodge.grade");
  dt_bauhaus_slider_set_soft_range(g->grade, 1.0f, 10.0f);
  g_object_set_data(G_OBJECT(g->grade), "dt-masks-tool-setting", GINT_TO_POINTER(TRUE));

  // the shapes: an eye to hide them, their name, what they do, and a trash to delete them
  gtk_box_pack_start(GTK_BOX(g->page), dt_ui_section_label_new(_("shapes")), FALSE, FALSE, 0);
  g->store = gtk_list_store_new(DODGE_COL_COUNT, G_TYPE_INT, GDK_TYPE_PIXBUF, G_TYPE_STRING, G_TYPE_STRING);
  g->list = gtk_tree_view_new_with_model(GTK_TREE_MODEL(g->store));
  g_object_unref(g->store);
  gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(g->list), FALSE);
  g_signal_connect(G_OBJECT(g->list), "style-updated", G_CALLBACK(_list_style_updated), self);

  g->eye_column = gtk_tree_view_column_new_with_attributes(NULL, gtk_cell_renderer_pixbuf_new(), "pixbuf",
                                                           DODGE_COL_EYE, NULL);
  gtk_tree_view_column_set_sizing(g->eye_column, GTK_TREE_VIEW_COLUMN_FIXED);
  gtk_tree_view_column_set_fixed_width(g->eye_column, DT_PIXEL_APPLY_DPI(24));
  gtk_tree_view_append_column(GTK_TREE_VIEW(g->list), g->eye_column);

  GtkTreeViewColumn *name_column
      = gtk_tree_view_column_new_with_attributes(NULL, gtk_cell_renderer_text_new(), "text", DODGE_COL_NAME, NULL);
  gtk_tree_view_column_set_expand(name_column, TRUE);
  gtk_tree_view_append_column(GTK_TREE_VIEW(g->list), name_column);

  GtkCellRenderer *value_renderer = gtk_cell_renderer_text_new();
  g_object_set(value_renderer, "xalign", 1.0f, NULL);
  gtk_tree_view_append_column(GTK_TREE_VIEW(g->list), gtk_tree_view_column_new_with_attributes(
                                                          NULL, value_renderer, "text", DODGE_COL_VALUE, NULL));

  GtkCellRenderer *delete_renderer = gtk_cell_renderer_pixbuf_new();
  g_object_set(delete_renderer, "icon-name", "user-trash-symbolic", "stock-size", GTK_ICON_SIZE_MENU, NULL);
  g->delete_column = gtk_tree_view_column_new();
  gtk_tree_view_column_pack_start(g->delete_column, delete_renderer, FALSE);
  gtk_tree_view_column_set_sizing(g->delete_column, GTK_TREE_VIEW_COLUMN_FIXED);
  gtk_tree_view_column_set_fixed_width(g->delete_column, DT_PIXEL_APPLY_DPI(24));
  gtk_tree_view_append_column(GTK_TREE_VIEW(g->list), g->delete_column);

  GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(g->list));
  gtk_tree_selection_set_mode(selection, GTK_SELECTION_SINGLE);
  g_signal_connect(G_OBJECT(selection), "changed", G_CALLBACK(_list_selection_changed), self);
  g_signal_connect(G_OBJECT(g->list), "button-press-event", G_CALLBACK(_list_button_pressed), self);
  gtk_widget_set_has_tooltip(g->list, TRUE);
  g_signal_connect(G_OBJECT(g->list), "query-tooltip", G_CALLBACK(_list_query_tooltip), self);
  gtk_box_pack_start(GTK_BOX(g->page),
                     dt_ui_scroll_wrap(g->list, 120, "plugins/darkroom/negadoctor/dodge/list_height",
                                       DT_UI_RESIZE_DYNAMIC),
                     TRUE, TRUE, 0);
  return g;
}

void dt_negadoctor_dodge_gui_cleanup(dt_negadoctor_dodge_gui_t *g)
{
  // the widgets go with the module's
  if(IS_NULL_PTR(g)) return;
  _eye_icons_drop(g);
  dt_free(g);
}

void dt_negadoctor_dodge_gui_update(dt_iop_module_t *self)
{
  dt_negadoctor_dodge_gui_t *g = dt_negadoctor_dodge_gui(self);
  _resync(self);
  _select(self, g->selected);
  _list_refresh(self);

  dt_gui_freeze_begin();
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->edit), self->dev->gui_module == self
                                                               && !IS_NULL_PTR(self->dev->form_gui)
                                                               && self->dev->form_gui->edit_mode != DT_MASKS_EDIT_OFF);
  dt_gui_freeze_end();
}

void dt_negadoctor_dodge_gui_set_slide(const dt_iop_module_t *self, const gboolean slide, const float factor)
{
  dt_negadoctor_dodge_gui_t *g = dt_negadoctor_dodge_gui(self);
  if(IS_NULL_PTR(g)) return;
  dt_bauhaus_widget_set_label(g->grade, slide ? N_("contrast") : N_("grade"));
  dt_bauhaus_slider_set_factor(g->grade, factor);
  gtk_widget_set_tooltip_text(g->grade,
                              _("The grade the shape's light goes through, as the print's is set.\n"
                                "The paper is then two emulsions, a soft and a hard one, which each\n"
                                "grade lights in its own proportions: a burn through a hard grade\n"
                                "darkens the midtones and shadows more than the highlights, a soft\n"
                                "one the highlights more, as they do under the enlarger."));
  gtk_widget_queue_draw(g->grade);
}

void dt_negadoctor_dodge_gui_set_multigrade(const dt_iop_module_t *self, const gboolean multigrade)
{
  dt_negadoctor_dodge_gui_t *g = dt_negadoctor_dodge_gui(self);
  if(IS_NULL_PTR(g)) return;
  dt_bauhaus_slider_set_offset(g->grade, multigrade ? DT_NEGADOCTOR_MULTIGRADE_SHOWN : 0.0f);
  dt_bauhaus_slider_set_text_func(g->grade, multigrade ? dt_negadoctor_multigrade_filter_text : NULL);
  dt_bauhaus_slider_set_hard_min(g->grade, multigrade ? DT_NEGADOCTOR_MULTIGRADE_GRADE_000 : 1.0f);
  dt_bauhaus_slider_set_hard_max(g->grade, multigrade ? DT_NEGADOCTOR_MULTIGRADE_GRADE_5 : 20.0f);
  dt_bauhaus_slider_set_soft_range(g->grade, multigrade ? DT_NEGADOCTOR_MULTIGRADE_GRADE_000 : 1.0f,
                                   multigrade ? DT_NEGADOCTOR_MULTIGRADE_GRADE_5 : 10.0f);
  gtk_widget_queue_draw(g->grade);
}

void dt_negadoctor_dodge_gui_focus(dt_iop_module_t *self, const gboolean in)
{
  dt_negadoctor_dodge_gui_t *g = dt_negadoctor_dodge_gui(self);
  if(IS_NULL_PTR(g) || IS_NULL_PTR(self->dev->form_gui)) return;
  if(in && _page_shown(g))
    _shapes_show(self, TRUE);
  else if(!in)
  {
    dt_masks_shape_buttons_deactivate_all(NULL);
    _shapes_show(self, FALSE);
  }
}


/* ------------------------------------------------------------------------------------------------------------
 * The module's entry points the shapes call
 * ------------------------------------------------------------------------------------------------------------ */

void masks_selection_changed(struct dt_iop_module_t *self, const int form_selected_id)
{
  if(IS_NULL_PTR(dt_negadoctor_dodge_gui(self))) return;
  _select(self, form_selected_id);
}

void post_history_commit(dt_iop_module_t *self)
{
  // a shape drawn, deleted or duplicated is committed with the forms: the params take it in or out here
  _resync(self);
  if(IS_NULL_PTR(dt_negadoctor_dodge_gui(self))) return;
  _select(self, dt_negadoctor_dodge_gui(self)->selected);
  _list_refresh(self);
}

int populate_masks_context_menu(struct dt_iop_module_t *self, GtkWidget *menu, const int formid,
                                const float pzx __attribute__((unused)), const float pzy __attribute__((unused)))
{
  if(_shape_index(dt_negadoctor_dodge_params(self), formid) < 0) return FALSE;
  GtkWidget *item = ctx_gtk_menu_item_new_with_markup(_("Duplicate shape"), menu, _menu_duplicate_callback, self);
  g_object_set_data(G_OBJECT(item), "form-id", GINT_TO_POINTER(formid));
  return TRUE;
}

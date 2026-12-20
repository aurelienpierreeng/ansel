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
 * @file flatfield_gui.c
 * @brief The panel of the flat field module: the two file rows, the sliders, and the question asked
 * when a reference is not where it was chosen but files of its name are near the image. The pixel
 * work is in flatfield.c.
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif
#include "common/file_reference.h"
#include "common/hash.h"
#include "common/image.h"
#include "develop/dev_history.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/imageop_gui.h"
#include "gui/alert.h"
#include "gui/application.h"
#include "system/macros.h"
#include "system/mem_alloc.h"
#include "widgets/bauhaus.h"
#include "widgets/button.h"
#include "widgets/dialog.h"
#include "widgets/label.h"
#include "widgets/paint.h"
#include "widgets/widget_settings.h"
#include "widgets/widget_style.h"

#include "iop/iop_api.h"
#include "iop/flatfield.h"

#include <gtk/gtk.h>
#include <string.h>

/** The question asked in the darkroom about a file not found where it was chosen, when files of its
 * name were found near the image instead. */
typedef struct dt_iop_flatfield_question_t
{
  struct dt_iop_module_t *self;
  dt_gui_alert_t *alert;
  GtkTreeSelection *selection; // the file chosen among those of its name
  int32_t imgid;               // the image it is asked for
  int32_t dark;                // whether it is about the dark frame rather than the flat
} dt_iop_flatfield_question_t;

typedef struct dt_iop_flatfield_gui_data_t
{
  GtkWidget *flat, *dark; // labels naming the chosen files
  GtkWidget *radius, *color, *strength;
  dt_iop_flatfield_question_t *question; // the question open, NULL when none
  uint64_t asked[2]; // the image and the file, flat then dark, the question was last asked for
} dt_iop_flatfield_gui_data_t;

/** @brief Name the chosen @p file by its basename, and where it is now in the tooltip. */
static void _show_file(GtkWidget *label, const dt_iop_flatfield_file_t *const file, const char *const folder,
                       const char *const none)
{
  char where[DT_IOP_FLATFIELD_MAX_PATH] = { 0 };
  const gboolean found
      = file->path[0] && dt_iop_flatfield_locate(file, folder, where, NULL) == DT_FILE_REFERENCE_FOUND;
  gchar *text = !file->path[0] ? g_strdup(none)
                : found        ? g_path_get_basename(where)
                               : g_strdup_printf(_("%s (not found)"), dt_file_reference_name(file->path));
  gtk_label_set_text(GTK_LABEL(label), text);
  gtk_widget_set_tooltip_text(label, where[0] ? where : NULL);
  dt_free(text);
}

static void _show_files(dt_iop_module_t *self)
{
  dt_iop_flatfield_gui_data_t *g = (dt_iop_flatfield_gui_data_t *)dt_iop_gui_data(self);
  const dt_iop_flatfield_params_t *const p = (dt_iop_flatfield_params_t *)self->params;
  gchar *folder = g_path_get_dirname(self->dev->image_storage.fullpath);
  _show_file(g->flat, &p->flat, folder, _("No reference chosen"));
  _show_file(g->dark, &p->dark, folder, _("No dark frame"));
  dt_free(folder);
}

/**
 * @brief Set @p file, one of the two files of the params, to none or to the file at @p path: where it
 * is, seen from the image's folder too, and what it is, for it to be found again once its tree moved.
 */
static void _set_file(dt_iop_module_t *self, dt_iop_flatfield_file_t *const file, const char *const path)
{
  G_STATIC_ASSERT(sizeof(file->sha256) == DT_FILE_REFERENCE_SHA256_SIZE);
  const char *const image = self->dev->image_storage.fullpath;
  gchar *folder = g_path_get_dirname(image);
  // what the file it replaces failed with on this image is no longer so: its lines are taken back
  if(file->path[0])
  {
    char where[DT_IOP_FLATFIELD_MAX_PATH];
    dt_iop_flatfield_locate(file, folder, where, NULL);
    dt_iop_flatfield_withdraw_failures(where, image);
  }

  // zeroed first: params are compared and hashed as bytes, and a shorter path must not keep the
  // tail of the longer one it replaces
  memset(file, 0, sizeof(*file));
  if(path[0])
  {
    g_strlcpy(file->path, path, sizeof(file->path));
    gchar *relative = dt_file_reference_relative(folder, path);
    if(!IS_NULL_PTR(relative)) g_strlcpy(file->relative, relative, sizeof(file->relative));
    dt_free(relative);
    // a file that cannot be read keeps no identity, and fails to decode with its own message
    dt_file_reference_identify(path, &file->size, file->sha256);
  }
  dt_free(folder);
  _show_files(self);
  dt_dev_add_history_item(self->dev, self, TRUE, TRUE);
}

static void _choose_file(dt_iop_module_t *self, dt_iop_flatfield_file_t *const file, const char *const title)
{
  GtkFileChooserNative *chooser = gtk_file_chooser_native_new(title, GTK_WINDOW(dt_gui_main_window()),
                                                              GTK_FILE_CHOOSER_ACTION_OPEN, _("_Select"),
                                                              _("_Cancel"));
  // open where the current file is now, else beside the image being edited
  gchar *image_folder = g_path_get_dirname(self->dev->image_storage.fullpath);
  char where[DT_IOP_FLATFIELD_MAX_PATH] = { 0 };
  const gboolean found
      = file->path[0] && dt_iop_flatfield_locate(file, image_folder, where, NULL) == DT_FILE_REFERENCE_FOUND;
  gchar *folder = found ? g_path_get_dirname(where) : g_strdup(image_folder);
  gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(chooser), folder);
  dt_free(folder);
  dt_free(image_folder);

  if(gtk_native_dialog_run(GTK_NATIVE_DIALOG(chooser)) == GTK_RESPONSE_ACCEPT)
  {
    gchar *path = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(chooser));
    _set_file(self, file, path);
    dt_free(path);
  }
  g_object_unref(chooser);
}

static void _ask(dt_iop_module_t *self);

/* Close the question and give the main window the focus back. What the answer does comes after. */
static void _question_close(dt_iop_flatfield_question_t *question)
{
  dt_iop_flatfield_gui_data_t *g = (dt_iop_flatfield_gui_data_t *)dt_iop_gui_data(question->self);
  g->question = NULL;
  dt_gui_alert_destroy(question->alert);
  dt_free(question);
  dt_gui_refocus_parent(GTK_WINDOW(dt_gui_main_window()));
}

static void _question_use(dt_gui_alert_t *alert __attribute__((unused)), void *data)
{
  dt_iop_flatfield_question_t *question = (dt_iop_flatfield_question_t *)data;
  dt_iop_module_t *self = question->self;
  dt_iop_flatfield_params_t *p = (dt_iop_flatfield_params_t *)self->params;
  dt_iop_flatfield_file_t *const file = question->dark ? &p->dark : &p->flat;
  // the window keeps the user from changing the image, not the application
  const gboolean same_image = question->imgid == self->dev->image_storage.id;
  GtkTreeModel *model = NULL;
  GtkTreeIter row;
  gchar *path = NULL;
  if(gtk_tree_selection_get_selected(question->selection, &model, &row)) gtk_tree_model_get(model, &row, 0, &path, -1);
  _question_close(question);

  if(same_image && !IS_NULL_PTR(path)) _set_file(self, file, path);
  dt_free(path);
  _ask(self);
}

static void _question_browse(dt_gui_alert_t *alert __attribute__((unused)), void *data)
{
  dt_iop_flatfield_question_t *question = (dt_iop_flatfield_question_t *)data;
  dt_iop_module_t *self = question->self;
  dt_iop_flatfield_params_t *p = (dt_iop_flatfield_params_t *)self->params;
  const int32_t dark = question->dark;
  const gboolean same_image = question->imgid == self->dev->image_storage.id;
  _question_close(question);

  if(same_image)
    _choose_file(self, dark ? &p->dark : &p->flat,
                 dark ? _("Select the dark frame") : _("Select the flat field reference"));
  _ask(self);
}

static void _question_later(dt_gui_alert_t *alert __attribute__((unused)), void *data)
{
  dt_iop_flatfield_question_t *question = (dt_iop_flatfield_question_t *)data;
  dt_iop_module_t *self = question->self;
  _question_close(question);
  _ask(self);
}

static void _question_row_activated(GtkTreeView *view __attribute__((unused)),
                                    GtkTreePath *path __attribute__((unused)),
                                    GtkTreeViewColumn *column __attribute__((unused)), gpointer data)
{
  _question_use(NULL, data);
}

/** @brief Ask which of @p others, the files of its name, to use for the flat, or the dark frame when
 * @p dark, of the image in the darkroom. */
static void _question_open(dt_iop_module_t *self, const int32_t dark, GList *others)
{
  dt_iop_flatfield_gui_data_t *g = (dt_iop_flatfield_gui_data_t *)dt_iop_gui_data(self);
  const dt_iop_flatfield_params_t *const p = (dt_iop_flatfield_params_t *)self->params;
  dt_iop_flatfield_question_t *question = g_new0(dt_iop_flatfield_question_t, 1);
  question->self = self;
  question->imgid = self->dev->image_storage.id;
  question->dark = dark;
  question->alert = dt_gui_alert_new(DT_GUI_ALERT_QUESTION,
                                     dark ? _("Dark frame not found") : _("Flat field reference not found"),
                                     dark ? _("The dark frame of the flat field module is not where it was chosen")
                                          : _("The reference of the flat field module is not where it was chosen"));
  dt_gui_alert_set_cancel(question->alert, _question_later, question);
  dt_gui_alert_add_text(question->alert, dark ? p->dark.path : p->flat.path);
  dt_gui_alert_add_text(question->alert, _("Files of its name were found near the image, but none of them is the "
                                           "file that was chosen. Choose the one to use: until then, the module "
                                           "is not applied."));

  GtkListStore *store = gtk_list_store_new(1, G_TYPE_STRING);
  for(GList *other = others; !IS_NULL_PTR(other); other = g_list_next(other))
    gtk_list_store_insert_with_values(store, NULL, -1, 0, (const char *)other->data, -1);
  GtkWidget *view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(store));
  gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(view), FALSE);
  gtk_tree_view_append_column(GTK_TREE_VIEW(view), gtk_tree_view_column_new_with_attributes(
                                                       NULL, gtk_cell_renderer_text_new(), "text", 0, NULL));
  question->selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(view));
  gtk_tree_selection_set_mode(question->selection, GTK_SELECTION_BROWSE);
  // the nearest is chosen to begin with
  GtkTreeIter nearest;
  if(gtk_tree_model_get_iter_first(GTK_TREE_MODEL(store), &nearest))
    gtk_tree_selection_select_iter(question->selection, &nearest);
  g_object_unref(store);
  g_signal_connect(G_OBJECT(view), "row-activated", G_CALLBACK(_question_row_activated), question);

  // as tall as its rows up to a point, then it scrolls, on the recessed ground of our other lists
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  dt_gui_add_class(scroll, "dt_recessed_scroll");
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scroll), DT_PIXEL_APPLY_DPI(480));
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), DT_PIXEL_APPLY_DPI(300));
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
  gtk_container_add(GTK_CONTAINER(scroll), view);
  dt_gui_alert_add_widget(question->alert, scroll);

  // using the file chosen in the list is what Enter does
  dt_gui_alert_add_button(question->alert, _("Use this file"), _question_use, question);
  dt_gui_alert_add_button(question->alert, _("Choose another file..."), _question_browse, question);
  dt_gui_alert_add_button(question->alert, _("Not now"), _question_later, question);
  g->question = question;
  dt_gui_alert_show(question->alert);
}

/**
 * @brief Ask which file to use for a file of the module not found where it was chosen, when files of
 * its name were found near the image: once per image and file, the flat first, one question at a time.
 */
static void _ask(dt_iop_module_t *self)
{
  dt_iop_flatfield_gui_data_t *g = (dt_iop_flatfield_gui_data_t *)dt_iop_gui_data(self);
  const dt_iop_flatfield_params_t *const p = (dt_iop_flatfield_params_t *)self->params;
  // a module that is off uses no file, and an open question is answered first
  if(!self->enabled || !IS_NULL_PTR(g->question)) return;

  const int32_t imgid = self->dev->image_storage.id;
  gchar *folder = g_path_get_dirname(self->dev->image_storage.fullpath);
  for(int32_t dark = 0; dark < 2 && IS_NULL_PTR(g->question); dark++)
  {
    const dt_iop_flatfield_file_t *const file = dark ? &p->dark : &p->flat;
    const uint64_t asked = dt_hash(dt_hash(5381, (const char *)&imgid, sizeof(imgid)), (const char *)file,
                                   sizeof(*file));
    char where[DT_IOP_FLATFIELD_MAX_PATH];
    GList *others = NULL;
    if(file->path[0] && g->asked[dark] != asked
       && dt_iop_flatfield_locate(file, folder, where, &others) == DT_FILE_REFERENCE_OTHERS)
    {
      g->asked[dark] = asked;
      _question_open(self, dark, others);
    }
    g_list_free_full(others, g_free);
  }
  dt_free(folder);
}

static void _flat_clicked(GtkWidget *widget, dt_iop_module_t *self)
{
  dt_iop_flatfield_params_t *p = (dt_iop_flatfield_params_t *)self->params;
  _choose_file(self, &p->flat, _("Select the flat field reference"));
}

static void _dark_clicked(GtkWidget *widget, dt_iop_module_t *self)
{
  dt_iop_flatfield_params_t *p = (dt_iop_flatfield_params_t *)self->params;
  _choose_file(self, &p->dark, _("Select the dark frame"));
}

static void _dark_removed(GtkWidget *widget, dt_iop_module_t *self)
{
  dt_iop_flatfield_params_t *p = (dt_iop_flatfield_params_t *)self->params;
  _set_file(self, &p->dark, "");
}

void gui_update(dt_iop_module_t *self)
{
  dt_iop_flatfield_gui_data_t *g = (dt_iop_flatfield_gui_data_t *)dt_iop_gui_data(self);
  const dt_iop_flatfield_params_t *const p = (dt_iop_flatfield_params_t *)self->params;
  _show_files(self);
  // bauhaus sliders read their field when drawn; a check button has to be told
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g->color), p->color);
  self->hide_enable_button = !dt_iop_flatfield_supported(&self->dev->image_storage);
  gtk_stack_set_visible_child_name(GTK_STACK(self->gui->widget), self->hide_enable_button ? "non_raw" : "raw");
  _ask(self);
}

/** @brief One row: a button that opens the file chooser, then the label naming the file. */
static GtkWidget *_file_row(GtkWidget **label, const char *const tooltip, GCallback clicked, dt_iop_module_t *self)
{
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING);
  GtkWidget *button = dtgtk_button_new(dtgtk_cairo_paint_directory, CPF_NONE, NULL);
  gtk_widget_set_tooltip_text(button, tooltip);
  g_signal_connect(G_OBJECT(button), "clicked", clicked, self);
  gtk_box_pack_start(GTK_BOX(row), button, FALSE, FALSE, 0);

  *label = gtk_label_new(NULL);
  gtk_label_set_ellipsize(GTK_LABEL(*label), PANGO_ELLIPSIZE_MIDDLE);
  gtk_label_set_xalign(GTK_LABEL(*label), 0.0f);
  gtk_box_pack_start(GTK_BOX(row), *label, TRUE, TRUE, 0);
  return row;
}

void gui_init(dt_iop_module_t *self)
{
  dt_iop_flatfield_gui_data_t *g = IOP_GUI_ALLOC(flatfield);

  GtkWidget *box_raw = self->gui->widget = gtk_box_new(GTK_ORIENTATION_VERTICAL, DT_GUI_BOX_SPACING);

  GtkWidget *row = _file_row(&g->flat, _("Choose the reference: a raw of an evenly lit, featureless field, "
                                         "shot with the same camera, lens and aperture as the image"),
                             G_CALLBACK(_flat_clicked), self);
  gtk_box_pack_start(GTK_BOX(box_raw), row, FALSE, FALSE, 0);

  row = _file_row(&g->dark, _("Choose a dark frame: a raw shot without light, at the same settings as the "
                              "reference and the image. It is subtracted from both before dividing"),
                  G_CALLBACK(_dark_clicked), self);
  GtkWidget *remove = dtgtk_button_new(dtgtk_cairo_paint_remove, CPF_NONE, NULL);
  gtk_widget_set_tooltip_text(remove, _("Stop using a dark frame"));
  g_signal_connect(G_OBJECT(remove), "clicked", G_CALLBACK(_dark_removed), self);
  gtk_box_pack_end(GTK_BOX(row), remove, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box_raw), row, FALSE, FALSE, 0);

  g->radius = dt_bauhaus_slider_from_params(self, "radius");
  dt_bauhaus_slider_set_format(g->radius, " px");
  gtk_widget_set_tooltip_text(g->radius, _("Blur the reference before dividing by it, so its noise, its grain and "
                                           "the dust on its surface stay out of the image. "
                                           "At 0, every sensel is corrected by its own value"));

  g->color = dt_bauhaus_toggle_from_params(self, "color");
  gtk_widget_set_tooltip_text(g->color, _("Correct each color channel by its own shape, which also removes a "
                                          "color drift of the light across the field. "
                                          "Off, only the falloff common to all channels is corrected"));

  g->strength = dt_bauhaus_slider_from_params(self, "strength");
  dt_bauhaus_slider_set_factor(g->strength, 100.0f);
  dt_bauhaus_slider_set_format(g->strength, "%");
  gtk_widget_set_tooltip_text(g->strength, _("How much of the correction is applied"));

  self->gui->widget = gtk_stack_new();
  gtk_stack_set_homogeneous(GTK_STACK(self->gui->widget), FALSE);
  GtkWidget *label_non_raw = dt_ui_label_new(_("Flat field correction\nonly works for raw images."));
  gtk_stack_add_named(GTK_STACK(self->gui->widget), label_non_raw, "non_raw");
  gtk_stack_add_named(GTK_STACK(self->gui->widget), box_raw, "raw");
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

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

#include "gui/trichrome.h"
#include "caches/image_cache.h"
#include "common/act_on.h"
#include "common/conf.h"
#include "common/image.h"
#include "common/paths.h"
#include "common/selection.h"
#include "control/jobs/control_jobs.h"
#include "control/signal.h"
#include "gui/alert.h"
#include "gui/application.h"
#include "gui/import.h"
#include "metadata/exif.h"
#include "system/macros.h"
#include "system/mem_alloc.h"
#include "widgets/widget_settings.h"

#include <glib/gi18n.h>
#include <gtk/gtk.h>

#ifdef GDK_WINDOWING_QUARTZ
#include "osx/osx.h" // conditional-ok: only dt_osx_disallow_fullscreen(), called under the same #ifdef
#endif

// whether the last merge removed its shots from the library: the box opens as it was left
#define DT_TRICHROME_MERGE_REMOVE_CONF "ui_last/trichrome_merge_remove_sources"
// where the calibration images were last taken from: the same three serve many films
#define DT_TRICHROME_LED_DIRECTORY_CONF "ui_last/trichrome_led_calibration_directory"

/* --- merge trichrome shots ------------------------------------------------------------------ */

typedef struct dt_trichrome_merge_dialog_t
{
  dt_gui_alert_t *alert;
  GtkWidget *count;  // how many images are selected, and how many raws the merge would write
  GtkWidget *remove; // remove the shots of each frame written from the library
  GtkWidget *launch;
} dt_trichrome_merge_dialog_t;

// The window while it is up, so that the menu brings it to the front instead of opening another.
static dt_trichrome_merge_dialog_t *_merge_dialog = NULL;

static void _merge_dialog_update(dt_trichrome_merge_dialog_t *dialog)
{
  const int selected = dt_selection_get_length(dt_selection_get_global());
  gchar *text = NULL;
  if(selected == 0)
    text = g_strdup(_("No image is selected."));
  else if(selected % 3)
    text = g_strdup_printf(ngettext("%d image selected: select three shots per frame.",
                                    "%d images selected: select three shots per frame.", selected),
                           selected);
  else
    text = g_strdup_printf(ngettext("%d images selected: %d merged raw will be created.",
                                    "%d images selected: %d merged raws will be created.", selected / 3),
                           selected, selected / 3);
  gtk_label_set_text(GTK_LABEL(dialog->count), text);
  dt_free(text);

  gtk_widget_set_sensitive(dialog->launch, selected > 0 && selected % 3 == 0);
}

static void _merge_dialog_selection_changed(gpointer instance __attribute__((unused)), gpointer user_data)
{
  _merge_dialog_update((dt_trichrome_merge_dialog_t *)user_data);
}

// The merge acts on the lighttable's selection: leaving the lighttable leaves the window behind.
static void _merge_dialog_view_changed(gpointer instance __attribute__((unused)),
                                       gpointer old_view __attribute__((unused)),
                                       gpointer new_view __attribute__((unused)), gpointer user_data)
{
  dt_trichrome_merge_dialog_t *dialog = (dt_trichrome_merge_dialog_t *)user_data;
  dt_gui_alert_destroy(dialog->alert);
}

// The window goes, by a button, Escape or its title bar: its widgets go with it, and so does this.
static void _merge_dialog_destroyed(GtkWidget *widget __attribute__((unused)), gpointer user_data)
{
  dt_trichrome_merge_dialog_t *dialog = (dt_trichrome_merge_dialog_t *)user_data;
  DT_DEBUG_CONTROL_SIGNAL_DISCONNECT_ALL(dt_control_signal_get_global(), dialog);
  if(_merge_dialog == dialog) _merge_dialog = NULL;
  dt_free(dialog);
}

static void _merge_dialog_launch(dt_gui_alert_t *alert, void *data)
{
  const dt_trichrome_merge_dialog_t *dialog = (const dt_trichrome_merge_dialog_t *)data;
  const gboolean remove_sources = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(dialog->remove));
  dt_conf_set_bool(DT_TRICHROME_MERGE_REMOVE_CONF, remove_sources);

  // the selection of the moment the button is clicked, whatever the pointer hovers then
  GList *imgs = dt_selection_get_list(dt_selection_get_global());
  dt_gui_alert_destroy(alert); // frees the dialog: nothing of it is read after
  dt_control_merge_rgb(imgs, remove_sources);
}

static void _merge_dialog_cancel(dt_gui_alert_t *alert, void *data __attribute__((unused)))
{
  dt_gui_alert_destroy(alert);
}

void dt_gui_trichrome_merge_dialog(void)
{
  if(!IS_NULL_PTR(_merge_dialog))
  {
    dt_gui_alert_show(_merge_dialog->alert);
    return;
  }

  dt_trichrome_merge_dialog_t *dialog = g_new0(dt_trichrome_merge_dialog_t, 1);
  dialog->alert = dt_gui_alert_new(DT_GUI_ALERT_TOOL, _("Merge trichrome shots"), _("Merge trichrome shots"));

  dt_gui_alert_add_text(dialog->alert,
                        _("Select in the lighttable the shots to merge, three per frame: one lit by the red light "
                          "alone, one by the green, one by the blue. They are taken three by three in the order "
                          "they were shot, and each three become one raw whose every photosite comes from the shot "
                          "of its own color."));
  dialog->count = dt_gui_alert_add_text(dialog->alert, NULL);

  dialog->remove = gtk_check_button_new_with_label(_("Remove source files from collection"));
  gtk_widget_set_tooltip_text(dialog->remove, _("the three shots of each frame written are removed from the "
                                                "library; their files stay on disk"));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(dialog->remove), dt_conf_get_bool(DT_TRICHROME_MERGE_REMOVE_CONF));
  dt_gui_alert_add_widget(dialog->alert, dialog->remove);

  dialog->launch = dt_gui_alert_add_button(dialog->alert, _("Launch"), _merge_dialog_launch, dialog);
  dt_gui_alert_add_button(dialog->alert, _("Cancel"), _merge_dialog_cancel, dialog);

  g_signal_connect(G_OBJECT(dialog->count), "destroy", G_CALLBACK(_merge_dialog_destroyed), dialog);
  DT_DEBUG_CONTROL_SIGNAL_CONNECT(dt_control_signal_get_global(), DT_SIGNAL_SELECTION_CHANGED,
                                  G_CALLBACK(_merge_dialog_selection_changed), dialog);
  DT_DEBUG_CONTROL_SIGNAL_CONNECT(dt_control_signal_get_global(), DT_SIGNAL_VIEWMANAGER_VIEW_CHANGED,
                                  G_CALLBACK(_merge_dialog_view_changed), dialog);

  _merge_dialog_update(dialog);
  _merge_dialog = dialog;
  dt_gui_alert_show(dialog->alert);
}

/* --- RGB LED correction ---------------------------------------------------------------------- */

typedef struct dt_trichrome_led_dialog_t
{
  GtkWidget *chooser;
  GtkWidget *preview;
  GtkWidget *count; // how many images will be corrected, and how many calibration files are chosen
  int images;
} dt_trichrome_led_dialog_t;

static gboolean _led_dialog_raw_filter(const GtkFileFilterInfo *info, gpointer data __attribute__((unused)))
{
  return info->filename && dt_import_passes_filter(DT_IMPORT_FILTER_RAW, info->filename);
}

static void _led_dialog_update(GtkFileChooser *chooser, gpointer user_data)
{
  dt_trichrome_led_dialog_t *dialog = (dt_trichrome_led_dialog_t *)user_data;
  GSList *files = gtk_file_chooser_get_filenames(chooser);
  const int chosen = (int)g_slist_length(files);
  g_slist_free_full(files, g_free);

  gchar *text = g_strdup_printf(ngettext("%d image selected in the lighttable will be corrected. "
                                         "Calibration images chosen: %d of 3.",
                                         "%d images selected in the lighttable will be corrected. "
                                         "Calibration images chosen: %d of 3.",
                                         dialog->images),
                                dialog->images, chosen);
  gtk_label_set_text(GTK_LABEL(dialog->count), text);
  dt_free(text);

  gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog->chooser), GTK_RESPONSE_ACCEPT, chosen == 3);
}

// the preview the Import dialog shows of the file under the cursor
static void _led_dialog_update_preview(GtkFileChooser *chooser, gpointer user_data)
{
  dt_trichrome_led_dialog_t *dialog = (dt_trichrome_led_dialog_t *)user_data;
  gchar *filename = gtk_file_chooser_get_preview_filename(chooser);
  if(IS_NULL_PTR(filename) || !g_file_test(filename, G_FILE_TEST_IS_REGULAR))
  {
    gtk_file_chooser_set_preview_widget_active(chooser, FALSE);
    dt_free(filename);
    return;
  }

  dt_image_t *img = dt_alloc_align(sizeof(dt_image_t)); // dt_image_t is 64-aligned
  GdkPixbuf *pixbuf = NULL;
  if(!IS_NULL_PTR(img))
  {
    dt_image_init(img);
    dt_exif_read(img, filename);
    pixbuf = dt_import_get_thumbnail(filename, (int)DT_PIXEL_APPLY_DPI(240), (int)DT_PIXEL_APPLY_DPI(240), img);
    g_list_free_full(img->dng_gain_maps, dt_free_gpointer);
    dt_free_align(img);
  }
  gtk_image_set_from_pixbuf(GTK_IMAGE(dialog->preview), pixbuf);
  gtk_file_chooser_set_preview_widget_active(chooser, !IS_NULL_PTR(pixbuf));
  if(pixbuf) g_object_unref(pixbuf);
  dt_free(filename);
}

// where the chooser opens: where the last calibration images were taken from, else the folder of
// the first image to correct
static void _led_dialog_set_folder(GtkFileChooser *chooser, GList *imgs)
{
  if(dt_conf_get_folder_to_file_chooser(DT_TRICHROME_LED_DIRECTORY_CONF, chooser)) return;

  const dt_image_t *img = dt_image_cache_get(GPOINTER_TO_INT(imgs->data), 'r');
  if(IS_NULL_PTR(img)) return;
  char folder[DT_PATH_MAX] = { 0 };
  dt_image_film_roll_directory(img, folder, sizeof(folder));
  dt_image_cache_read_release((dt_image_t *)img);
  if(folder[0]) gtk_file_chooser_set_current_folder(chooser, folder);
}

void dt_gui_trichrome_led_dialog(void)
{
  // the images of the moment the window opens: the chooser is modal, nothing changes them meanwhile
  GList *imgs = dt_act_on_get_images();
  if(IS_NULL_PTR(imgs)) return;

  dt_trichrome_led_dialog_t dialog = { .images = (int)g_list_length(imgs) };
  dialog.chooser = gtk_file_chooser_dialog_new(_("Apply RGB LED correction"), GTK_WINDOW(dt_gui_main_window()),
                                               GTK_FILE_CHOOSER_ACTION_OPEN, _("_Cancel"), GTK_RESPONSE_CANCEL,
                                               _("_Apply"), GTK_RESPONSE_ACCEPT, (char *)NULL);
#ifdef GDK_WINDOWING_QUARTZ
  dt_osx_disallow_fullscreen(dialog.chooser);
#endif
  GtkFileChooser *chooser = GTK_FILE_CHOOSER(dialog.chooser);
  gtk_file_chooser_set_select_multiple(chooser, TRUE);
  gtk_file_chooser_set_local_only(chooser, TRUE);

  GtkFileFilter *filter = gtk_file_filter_new();
  gtk_file_filter_set_name(filter, _("Raw images"));
  gtk_file_filter_add_custom(filter, GTK_FILE_FILTER_FILENAME, _led_dialog_raw_filter, NULL, NULL);
  gtk_file_chooser_add_filter(chooser, filter);

  dialog.preview = gtk_image_new();
  gtk_file_chooser_set_preview_widget(chooser, dialog.preview);
  gtk_file_chooser_set_use_preview_label(chooser, FALSE);

  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  GtkWidget *help = gtk_label_new(_("Choose the three raws of the bare lights, shot without film by the camera "
                                    "of the images: one lit by the red light alone, one by the green, one by "
                                    "the blue, none of them overexposed. The leak of each light into the two "
                                    "other colors of the sensor is measured on them, and undone on each image "
                                    "by a color calibration instance named \"LED\", right after input color "
                                    "profile."));
  gtk_label_set_line_wrap(GTK_LABEL(help), TRUE);
  gtk_label_set_xalign(GTK_LABEL(help), 0.f);
  gtk_label_set_max_width_chars(GTK_LABEL(help), 90);
  dialog.count = gtk_label_new(NULL);
  gtk_label_set_xalign(GTK_LABEL(dialog.count), 0.f);
  gtk_box_pack_start(GTK_BOX(box), help, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box), dialog.count, FALSE, FALSE, 0);
  gtk_widget_show_all(box);
  gtk_file_chooser_set_extra_widget(chooser, box);

  g_signal_connect(G_OBJECT(chooser), "selection-changed", G_CALLBACK(_led_dialog_update), &dialog);
  g_signal_connect(G_OBJECT(chooser), "update-preview", G_CALLBACK(_led_dialog_update_preview), &dialog);
  _led_dialog_set_folder(chooser, imgs);
  _led_dialog_update(chooser, &dialog);

  gchar **paths = NULL;
  if(gtk_dialog_run(GTK_DIALOG(dialog.chooser)) == GTK_RESPONSE_ACCEPT)
  {
    GSList *files = gtk_file_chooser_get_filenames(chooser);
    if(g_slist_length(files) == 3)
    {
      paths = g_new0(gchar *, 4);
      int k = 0;
      for(GSList *f = files; f; f = g_slist_next(f)) paths[k++] = g_strdup((const gchar *)f->data);
      dt_conf_set_folder_from_file_chooser(DT_TRICHROME_LED_DIRECTORY_CONF, chooser);
    }
    g_slist_free_full(files, g_free);
  }
  gtk_widget_destroy(dialog.chooser);

  if(paths)
    dt_control_led_correction(imgs, paths);
  else
    g_list_free(imgs);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

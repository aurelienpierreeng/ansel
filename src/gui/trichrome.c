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
#include "control/jobs/control_jobs.h"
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

// where the calibration images were last taken from: the same three serve many films
#define DT_TRICHROME_LED_DIRECTORY_CONF "ui_last/trichrome_led_calibration_directory"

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
  dt_image_cache_read_release(img);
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

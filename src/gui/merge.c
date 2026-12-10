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

#include "gui/merge.h"
#include "common/conf.h"
#include "common/selection.h"
#include "control/jobs/control_jobs.h"
#include "control/signal.h"
#include "gui/application.h"
#include "system/macros.h"
#include "system/mem_alloc.h"
#include "widgets/widget_settings.h"

#include <glib/gi18n.h>
#include <gtk/gtk.h>

#ifdef GDK_WINDOWING_QUARTZ
#include "osx/osx.h" // conditional-ok: only dt_osx_disallow_fullscreen(), called under the same #ifdef
#endif

// the window opens as it was left
#define DT_MERGE_RGB_CONF "ui_last/merge_trichrome"
#define DT_MERGE_REMOVE_CONF "ui_last/merge_remove_sources"

typedef struct dt_merge_dialog_t
{
  GtkWidget *window;
  GtkWidget *rgb;    // the RGB trichrome choice: HDR is the one chosen when it is not
  GtkWidget *remove; // remove from the library the images a raw was written from
  GtkWidget *help;   // what the chosen merge does, and what it would write from the selection
} dt_merge_dialog_t;

// The window while it is up, so that the menu brings it to the front instead of opening another.
static dt_merge_dialog_t *_merge_dialog = NULL;

static void _merge_dialog_update(const dt_merge_dialog_t *dialog)
{
  const gboolean rgb = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(dialog->rgb));
  const int images = dt_selection_get_length(dt_selection_get_global());

  const char *explanation
      = rgb ? _("For a film shot three times per frame, lit by the red light alone, by the green and by the "
                "blue. The images are taken three by three in the order they were shot, and each three become "
                "one raw whose every photosite comes from the shot of its own color.")
            : _("Merges several exposures of the same scene into one raw of a wider dynamic range. The images "
                "must be raws of the same size, orientation and sensor.");

  gchar *count = NULL;
  if(images == 0)
    count = g_strdup(_("No image is selected."));
  else if(!rgb)
    count = g_strdup_printf(ngettext("%d image selected: 1 merged raw will be created.",
                                     "%d images selected: 1 merged raw will be created.", images),
                            images);
  else if(images % 3)
    count = g_strdup_printf(ngettext("%d image selected: select three shots per frame.",
                                     "%d images selected: select three shots per frame.", images),
                            images);
  else
    count = g_strdup_printf(ngettext("%d images selected: %d merged raw will be created.",
                                     "%d images selected: %d merged raws will be created.", images / 3),
                            images, images / 3);

  gchar *text = g_strdup_printf("%s\n\n%s", explanation, count);
  gtk_label_set_text(GTK_LABEL(dialog->help), text);
  dt_free(text);
  dt_free(count);

  gtk_dialog_set_response_sensitive(GTK_DIALOG(dialog->window), GTK_RESPONSE_ACCEPT,
                                    images > 0 && (!rgb || images % 3 == 0));
}

static void _merge_dialog_toggled(GtkToggleButton *button __attribute__((unused)), gpointer user_data)
{
  _merge_dialog_update((const dt_merge_dialog_t *)user_data);
}

static void _merge_dialog_selection_changed(gpointer instance __attribute__((unused)), gpointer user_data)
{
  _merge_dialog_update((const dt_merge_dialog_t *)user_data);
}

// The merge acts on the lighttable's selection: leaving the lighttable closes the window.
static void _merge_dialog_view_changed(gpointer instance __attribute__((unused)),
                                       gpointer old_view __attribute__((unused)),
                                       gpointer new_view __attribute__((unused)), gpointer user_data)
{
  const dt_merge_dialog_t *dialog = (const dt_merge_dialog_t *)user_data;
  gtk_widget_destroy(dialog->window);
}

static void _merge_dialog_response(GtkDialog *window, gint response, gpointer user_data)
{
  const dt_merge_dialog_t *dialog = (const dt_merge_dialog_t *)user_data;
  const gboolean run = response == GTK_RESPONSE_ACCEPT;
  const gboolean rgb = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(dialog->rgb));
  const gboolean remove_sources = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(dialog->remove));

  // the selection of the moment the button is clicked, whatever the pointer hovers then
  GList *imgs = run ? dt_selection_get_list(dt_selection_get_global()) : NULL;
  gtk_widget_destroy(GTK_WIDGET(window)); // frees the dialog: nothing of it is read after
  if(!run) return;

  dt_conf_set_bool(DT_MERGE_RGB_CONF, rgb);
  dt_conf_set_bool(DT_MERGE_REMOVE_CONF, remove_sources);
  if(rgb)
    dt_control_merge_rgb(imgs, remove_sources);
  else
    dt_control_merge_hdr(imgs, remove_sources);
}

// The window goes, by a button, Escape or its title bar: its widgets go with it, and so does this.
static void _merge_dialog_destroyed(GtkWidget *widget __attribute__((unused)), gpointer user_data)
{
  dt_merge_dialog_t *dialog = (dt_merge_dialog_t *)user_data;
  DT_DEBUG_CONTROL_SIGNAL_DISCONNECT_ALL(dt_control_signal_get_global(), dialog);
  if(_merge_dialog == dialog) _merge_dialog = NULL;
  dt_free(dialog);
}

void dt_gui_merge_dialog(void)
{
  if(!IS_NULL_PTR(_merge_dialog))
  {
    gtk_window_present(GTK_WINDOW(_merge_dialog->window));
    return;
  }

  dt_merge_dialog_t *dialog = g_new0(dt_merge_dialog_t, 1);
  dialog->window = gtk_dialog_new_with_buttons(_("Blend or merge images"), GTK_WINDOW(dt_gui_main_window()),
                                               GTK_DIALOG_DESTROY_WITH_PARENT, _("_Cancel"), GTK_RESPONSE_CANCEL,
                                               _("_Run"), GTK_RESPONSE_ACCEPT, (char *)NULL);
#ifdef GDK_WINDOWING_QUARTZ
  dt_osx_disallow_fullscreen(dialog->window);
#endif
  gtk_window_set_resizable(GTK_WINDOW(dialog->window), FALSE);
  gtk_dialog_set_default_response(GTK_DIALOG(dialog->window), GTK_RESPONSE_ACCEPT);

  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, DT_PIXEL_APPLY_DPI(6));
  gtk_container_set_border_width(GTK_CONTAINER(box), DT_PIXEL_APPLY_DPI(12));
  gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog->window))), box);

  GtkWidget *hdr = gtk_radio_button_new_with_label(NULL, _("HDR"));
  dialog->rgb = gtk_radio_button_new_with_label_from_widget(GTK_RADIO_BUTTON(hdr), _("RGB trichrome"));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(dialog->rgb), dt_conf_get_bool(DT_MERGE_RGB_CONF));

  dialog->remove = gtk_check_button_new_with_label(_("Remove originals from the library"));
  gtk_widget_set_tooltip_text(dialog->remove, _("the images a raw was written from are removed from the library; "
                                                "their files stay on disk"));
  gtk_widget_set_margin_top(dialog->remove, DT_PIXEL_APPLY_DPI(6));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(dialog->remove), dt_conf_get_bool(DT_MERGE_REMOVE_CONF));

  dialog->help = gtk_label_new(NULL);
  gtk_label_set_line_wrap(GTK_LABEL(dialog->help), TRUE);
  gtk_label_set_xalign(GTK_LABEL(dialog->help), 0.f);
  gtk_label_set_width_chars(GTK_LABEL(dialog->help), 60);
  gtk_label_set_max_width_chars(GTK_LABEL(dialog->help), 60);

  gtk_box_pack_start(GTK_BOX(box), hdr, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box), dialog->rgb, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box), dialog->remove, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE,
                     DT_PIXEL_APPLY_DPI(6));
  gtk_box_pack_start(GTK_BOX(box), dialog->help, FALSE, FALSE, 0);

  g_signal_connect(G_OBJECT(dialog->rgb), "toggled", G_CALLBACK(_merge_dialog_toggled), dialog);
  g_signal_connect(G_OBJECT(dialog->window), "response", G_CALLBACK(_merge_dialog_response), dialog);
  g_signal_connect(G_OBJECT(dialog->window), "destroy", G_CALLBACK(_merge_dialog_destroyed), dialog);
  DT_DEBUG_CONTROL_SIGNAL_CONNECT(dt_control_signal_get_global(), DT_SIGNAL_SELECTION_CHANGED,
                                  G_CALLBACK(_merge_dialog_selection_changed), dialog);
  DT_DEBUG_CONTROL_SIGNAL_CONNECT(dt_control_signal_get_global(), DT_SIGNAL_VIEWMANAGER_VIEW_CHANGED,
                                  G_CALLBACK(_merge_dialog_view_changed), dialog);

  _merge_dialog_update(dialog);
  _merge_dialog = dialog;
  gtk_widget_show_all(dialog->window);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

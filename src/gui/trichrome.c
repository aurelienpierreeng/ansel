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
#include "common/conf.h"
#include "common/selection.h"
#include "control/jobs/control_jobs.h"
#include "control/signal.h"
#include "gui/alert.h"
#include "system/macros.h"
#include "system/mem_alloc.h"

#include <glib/gi18n.h>
#include <gtk/gtk.h>

// whether the last merge removed its shots from the library: the box opens as it was left
#define DT_TRICHROME_MERGE_REMOVE_CONF "ui_last/trichrome_merge_remove_sources"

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

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

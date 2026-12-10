/*
    This file is part of the Ansel project.
    Copyright (C) 2026 Guillaume Stutin.

    Ansel is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    Ansel is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
    GNU General Public License for more details.
*/

/** Studio Capture: the camera on USB, in the right panel, where what is used while shooting sits.
    It shows the camera's exposure settings, fires it, and copies every file the camera adds, from
    this button, the camera's own or the scanning light's jack, into the folder the Import module
    watches: the import and its styles then take them like any other file arriving there.

    The camera itself is common/gphoto.c, whose own thread does all the talking. This module asks it
    things and reads, every 200 ms, what it last stored; nothing is queued for the GUI thread to run
    later, so nothing can outlive the module. doc/camera-control.md has the design. */

#include "common/gphoto.h"
#include "common/conf.h"
#include "common/folder_survey.h"
#include "common/module_versioning.h"
#include "control/user_message.h"
#include "gui/window_manager.h"
#include "libs/lib.h"
#include "libs/lib_api.h"
#include "system/macros.h"
#include "system/mem_alloc.h"
#include "widgets/bauhaus.h"
#include "widgets/widget_settings.h"

#include <string.h>

DT_MODULE(1)

#define CAMERA_POLL_MS 200

typedef struct dt_lib_studio_camera_t
{
  GtkWidget *connect;
  GtkWidget *status;
  GtkWidget *warning;
  GtkWidget *controls;  // everything that needs a camera
  GtkWidget *setting[DT_GPHOTO_SETTINGS];
  GtkWidget *delete_after;
  GtkWidget *capture;
  GtkWidget *progress;

  dt_gphoto_t *camera;
  dt_gphoto_state_t state;  // as last polled
  guint poll;
  guint settings_shown;     // the settings_serial the comboboxes were filled from
  char *problem;            // why there is no camera, shown until the next attempt
  gboolean filling;         // the comboboxes are being filled: their changes are not the user's
} dt_lib_studio_camera_t;

const char *name(__attribute__((unused)) dt_lib_module_t *self)
{
  return _("Camera");
}

const char **views(__attribute__((unused)) dt_lib_module_t *self)
{
  static const char *v[] = { "studio_capture", NULL };
  return v;
}

uint32_t container(__attribute__((unused)) dt_lib_module_t *self)
{
  return DT_UI_CONTAINER_PANEL_RIGHT_CENTER;
}

int position()
{
  // Above the Light module: the camera is set once, the light for every frame.
  return 1000;
}

static void _set_problem(dt_lib_studio_camera_t *d, char *problem)
{
  dt_free(d->problem);
  d->problem = problem;
}

static char *_describe_failure(const dt_gphoto_state_t *state)
{
  switch(state->error)
  {
    case DT_GPHOTO_ERROR_NO_CAMERA:
      return g_strdup(_("No camera found on USB: is it plugged in and switched on?"));
    case DT_GPHOTO_ERROR_BUSY:
      return g_strdup_printf(_("%s is held by another program: the file manager may have opened it. "
                               "Unmount the camera there, or close that program."),
                             state->model);
    default:
      return g_strdup_printf(_("%s could not be opened: %s"), state->model, state->message);
  }
}

static void _disconnect(dt_lib_studio_camera_t *d)
{
  if(IS_NULL_PTR(d->camera)) return;
  dt_gphoto_close(d->camera);
  d->camera = NULL;
  d->settings_shown = 0;
  memset(&d->state, 0, sizeof(d->state));
}

/** What did not reach the import folder stays true until the user acts: an alert, not the status. */
static void _raise_failures(dt_lib_studio_camera_t *d)
{
  dt_gphoto_failure_t kind = DT_GPHOTO_FAILURE_DOWNLOAD;
  char *item = NULL;
  while((item = dt_gphoto_pop_failure(d->camera, &kind)))
  {
    if(kind == DT_GPHOTO_FAILURE_DOWNLOAD)
      dt_control_alert(_("Camera download failed"),
                       _("A shot could not be copied from the camera into the folder the Import module "
                         "watches: it is still on the camera."),
                       item);
    else
      dt_control_alert(_("Capture failed"), _("The camera did not take the picture."), item);
    dt_free(item);
  }
}

/** Add @p name, the driver's, to @p combo, under the label the setting shows it with. */
static void _add_choice(GtkWidget *combo, const dt_gphoto_setting_t setting, const char *name)
{
  char *label = setting == DT_GPHOTO_SHUTTER ? dt_gphoto_shutter_label(name) : g_strdup(name);
  dt_bauhaus_combobox_add_full(combo, label, DT_BAUHAUS_COMBOBOX_ALIGN_RIGHT, g_strdup(name), g_free, TRUE);
  dt_free(label);
}

/** Fill the comboboxes with the camera's choices: a setting the camera lacks is hidden. */
static void _show_settings(dt_lib_studio_camera_t *d)
{
  d->filling = TRUE;
  for(int s = 0; s < DT_GPHOTO_SETTINGS; s++)
  {
    char *value = NULL;
    char **choices = NULL;
    gboolean readonly = FALSE;
    GtkWidget *combo = d->setting[s];
    if(dt_gphoto_get_setting(d->camera, s, &value, &choices, &readonly) && choices && choices[0])
    {
      dt_bauhaus_combobox_clear(combo);
      // Each entry shows a label and keeps the driver's own name, which is what is sent back.
      int current = -1;
      for(int k = 0; choices[k]; k++)
      {
        _add_choice(combo, s, choices[k]);
        if(value && !strcmp(choices[k], value)) current = k;
      }
      // A value the driver does not list, a code it cannot name, is shown as it is.
      if(value && current < 0)
      {
        _add_choice(combo, s, value);
        current = dt_bauhaus_combobox_length(combo) - 1;
      }
      if(current >= 0) dt_bauhaus_combobox_set(combo, current);
      gtk_widget_set_sensitive(combo, !readonly);
      gtk_widget_set_tooltip_text(combo, readonly ? _("Set on the camera: a dial or its mode decides it") : NULL);
      gtk_widget_show(combo);
    }
    else
      gtk_widget_hide(combo);
    g_strfreev(choices);
    dt_free(value);
  }
  d->filling = FALSE;
  d->settings_shown = d->state.settings_serial;
}

static const char *_folder(void)
{
  return dt_conf_get_string_const("studio_capture/folder");
}

static void _update_labels(dt_lib_studio_camera_t *d)
{
  const dt_gphoto_state_t *s = &d->state;
  if(IS_NULL_PTR(d->camera))
    gtk_label_set_text(GTK_LABEL(d->status), _("Not connected"));
  else if(s->status == DT_GPHOTO_CONNECTING)
    gtk_label_set_text(GTK_LABEL(d->status), _("Looking for a camera…"));
  else if(s->battery[0])
  {
    gchar *text = g_strdup_printf(_("%s, battery %s"), s->model, s->battery);
    gtk_label_set_text(GTK_LABEL(d->status), text);
    dt_free(text);
  }
  else
    gtk_label_set_text(GTK_LABEL(d->status), s->model);

  const char *folder = _folder();
  gchar *warning = NULL;
  if(d->problem)
    warning = g_strdup(d->problem);
  else if(d->camera && s->status == DT_GPHOTO_READY && (IS_NULL_PTR(folder) || !folder[0]))
    warning = g_strdup(_("Choose the folder to watch in the Import module: the shots are copied into it."));
  else if(d->camera && s->status == DT_GPHOTO_READY && !dt_folder_survey_is_active())
    warning = g_strdup(_("The import is stopped: the shots are copied into its folder, and imported once it "
                         "starts."));
  gtk_label_set_text(GTK_LABEL(d->warning), warning ? warning : "");
  gtk_widget_set_visible(d->warning, warning != NULL);
  dt_free(warning);

  gchar *progress = NULL;
  if(d->camera && s->capturing)
    progress = g_strdup(_("Taking the picture…"));
  else if(d->camera && s->downloaded > 0)
    progress = g_strdup_printf(ngettext("%d shot copied, the last as %s", "%d shots copied, the last as %s",
                                        s->downloaded),
                               s->downloaded, s->last_file);
  gtk_label_set_text(GTK_LABEL(d->progress), progress ? progress : "");
  gtk_widget_set_visible(d->progress, progress != NULL);
  dt_free(progress);
}

static void _update_sensitivity(dt_lib_studio_camera_t *d)
{
  const gboolean ready = d->camera && d->state.status == DT_GPHOTO_READY;
  const char *folder = _folder();
  gtk_widget_set_sensitive(d->controls, ready);
  gtk_widget_set_sensitive(d->capture, ready && d->state.can_capture && !d->state.capturing && folder && folder[0]);
  gtk_widget_set_visible(d->capture, !ready || d->state.can_capture);
}

/** The camera could not be opened, or stopped answering: say why, and let the button go back. */
static void _end_connection(dt_lib_studio_camera_t *d)
{
  if(d->state.status == DT_GPHOTO_FAILED)
    _set_problem(d, _describe_failure(&d->state));
  else
    _set_problem(d, g_strdup_printf(_("%s stopped answering: it was unplugged or switched off."), d->state.model));
  _disconnect(d);
  // Its handler finds no camera left to close.
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(d->connect), FALSE);
}

static gboolean _poll(gpointer user_data)
{
  dt_lib_studio_camera_t *d = (dt_lib_studio_camera_t *)user_data;

  if(d->camera)
  {
    // Read here, and not once: the Import module's folder may change while the camera is open.
    dt_gphoto_set_destination(d->camera, _folder(), dt_conf_get_bool("studio_capture/camera/delete"));
    dt_gphoto_get_state(d->camera, &d->state);
    _raise_failures(d);
    if(d->state.status == DT_GPHOTO_FAILED || d->state.status == DT_GPHOTO_LOST)
      _end_connection(d);
    else if(d->state.status == DT_GPHOTO_READY && d->state.settings_serial != d->settings_shown)
    {
      dt_conf_set_string("studio_capture/camera/model", d->state.model);
      _show_settings(d);
    }
  }

  _update_labels(d);
  _update_sensitivity(d);

  if(d->camera) return G_SOURCE_CONTINUE;
  d->poll = 0;
  return G_SOURCE_REMOVE;
}

static void _connect_toggled(GtkToggleButton *button, dt_lib_studio_camera_t *d)
{
  if(gtk_toggle_button_get_active(button))
  {
    if(d->camera) return;
    _set_problem(d, NULL);
    d->camera = dt_gphoto_open(dt_conf_get_string_const("studio_capture/camera/model"));
    dt_gphoto_get_state(d->camera, &d->state);
    if(!d->poll) d->poll = g_timeout_add(CAMERA_POLL_MS, _poll, d);
  }
  else
    _disconnect(d);
  _update_labels(d);
  _update_sensitivity(d);
}

static void _setting_changed(GtkWidget *combo, dt_lib_studio_camera_t *d)
{
  if(d->filling || IS_NULL_PTR(d->camera)) return;
  const int s = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(combo), "camera-setting"));
  const char *value = (const char *)dt_bauhaus_combobox_get_data(combo);
  if(value) dt_gphoto_set_setting(d->camera, s, value);
}

static void _delete_toggled(GtkToggleButton *button, __attribute__((unused)) dt_lib_studio_camera_t *d)
{
  dt_conf_set_bool("studio_capture/camera/delete", gtk_toggle_button_get_active(button));
}

static void _capture_clicked(__attribute__((unused)) GtkButton *button, dt_lib_studio_camera_t *d)
{
  if(IS_NULL_PTR(d->camera)) return;
  dt_gphoto_capture(d->camera);
  // Insensitive at once, not at the next poll: a second click would queue a second shot.
  dt_gphoto_get_state(d->camera, &d->state);
  _update_labels(d);
  _update_sensitivity(d);
}

static GtkWidget *_wrapping_label(void)
{
  GtkWidget *label = gtk_label_new("");
  gtk_widget_set_halign(label, GTK_ALIGN_START);
  gtk_label_set_xalign(GTK_LABEL(label), 0.f);
  gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
  gtk_widget_set_no_show_all(label, TRUE);
  return label;
}

void gui_init(dt_lib_module_t *self)
{
  dt_lib_studio_camera_t *d = (dt_lib_studio_camera_t *)g_malloc0(sizeof(dt_lib_studio_camera_t));
  self->data = d;

  self->widget = gtk_box_new(GTK_ORIENTATION_VERTICAL, DT_GUI_BOX_SPACING);

  /* The connection: which camera, its battery, and the button. */
  GtkWidget *connection = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING);
  d->status = gtk_label_new(_("Not connected"));
  gtk_widget_set_halign(d->status, GTK_ALIGN_START);
  gtk_label_set_xalign(GTK_LABEL(d->status), 0.f);
  gtk_label_set_line_wrap(GTK_LABEL(d->status), TRUE);
  gtk_box_pack_start(GTK_BOX(connection), d->status, TRUE, TRUE, 0);
  d->connect = gtk_toggle_button_new_with_label(_("Connect"));
  gtk_widget_set_valign(d->connect, GTK_ALIGN_START);
  gtk_widget_set_tooltip_text(d->connect, _("Find the camera on USB and take hold of it. One program at a time: "
                                            "the file manager must not have opened it."));
  g_signal_connect(G_OBJECT(d->connect), "toggled", G_CALLBACK(_connect_toggled), d);
  gtk_box_pack_end(GTK_BOX(connection), d->connect, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(self->widget), connection, FALSE, FALSE, 0);

  d->warning = _wrapping_label();
  gtk_box_pack_start(GTK_BOX(self->widget), d->warning, FALSE, FALSE, 0);

  d->controls = gtk_box_new(GTK_ORIENTATION_VERTICAL, DT_GUI_BOX_SPACING);
  gtk_box_pack_start(GTK_BOX(self->widget), d->controls, FALSE, FALSE, 0);

  /* The settings, with the camera's own choices: each one hidden until the camera shows it has it. */
  const char *const labels[DT_GPHOTO_SETTINGS] = {
    [DT_GPHOTO_ISO] = _("ISO"),
    [DT_GPHOTO_SHUTTER] = _("Shutter speed"),
    [DT_GPHOTO_APERTURE] = _("Aperture"),
    [DT_GPHOTO_QUALITY] = _("Image quality"),
    [DT_GPHOTO_TARGET] = _("Kept on"),
  };
  for(int s = 0; s < DT_GPHOTO_SETTINGS; s++)
  {
    // No module, as in the other utility modules: a module would make it a processing module's control.
    d->setting[s] = dt_bauhaus_combobox_new(dt_bauhaus_get_global(), DT_GUI_MODULE(NULL));
    dt_bauhaus_widget_set_label(d->setting[s], labels[s]);
    g_object_set_data(G_OBJECT(d->setting[s]), "camera-setting", GINT_TO_POINTER(s));
    g_signal_connect(G_OBJECT(d->setting[s]), "value-changed", G_CALLBACK(_setting_changed), d);
    gtk_widget_set_no_show_all(d->setting[s], TRUE);
    gtk_box_pack_start(GTK_BOX(d->controls), d->setting[s], FALSE, FALSE, 0);
  }

  d->delete_after = gtk_check_button_new_with_label(_("Delete from the camera once copied"));
  gtk_widget_set_tooltip_text(d->delete_after, _("Leave nothing on the camera's card or memory once a shot is in "
                                                 "the import folder. Unchecked, the card keeps a copy."));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(d->delete_after), dt_conf_get_bool("studio_capture/camera/delete"));
  g_signal_connect(G_OBJECT(d->delete_after), "toggled", G_CALLBACK(_delete_toggled), d);
  gtk_box_pack_start(GTK_BOX(d->controls), d->delete_after, FALSE, FALSE, 0);

  d->capture = gtk_button_new_with_label(_("Take a picture"));
  gtk_widget_set_tooltip_text(d->capture, _("Fire the camera over USB. Shots fired from the camera itself, or "
                                            "through the scanning light, are copied the same way."));
  g_signal_connect(G_OBJECT(d->capture), "clicked", G_CALLBACK(_capture_clicked), d);
  gtk_box_pack_start(GTK_BOX(d->controls), d->capture, FALSE, FALSE, 0);

  d->progress = _wrapping_label();
  gtk_box_pack_start(GTK_BOX(d->controls), d->progress, FALSE, FALSE, 0);

  _update_labels(d);
  _update_sensitivity(d);
}

void view_enter(struct dt_lib_module_t *self, __attribute__((unused)) struct dt_view_t *old_view,
                __attribute__((unused)) struct dt_view_t *new_view)
{
  dt_lib_studio_camera_t *d = (dt_lib_studio_camera_t *)self->data;
  _update_labels(d);
  _update_sensitivity(d);
}

void gui_cleanup(dt_lib_module_t *self)
{
  // Leaving the view at quit cleans up first, then dt_lib_cleanup() calls again.
  if(IS_NULL_PTR(self->data)) return;
  dt_lib_studio_camera_t *d = (dt_lib_studio_camera_t *)self->data;
  if(d->poll) g_source_remove(d->poll);
  _disconnect(d);
  dt_free(d->problem);
  g_free(self->data);
  self->data = NULL;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

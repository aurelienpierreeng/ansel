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

#include "colorprofiles/colorspaces.h"
#include "common/gphoto.h"
#include "common/conf.h"
#include "common/folder_survey.h"
#include "common/module_versioning.h"
#include "control/user_message.h"
#include "gui/application.h"
#include "gui/guides.h"
#include "gui/window_manager.h"
#include "libs/lib.h"
#include "libs/lib_api.h"
#include "system/macros.h"
#include "system/mem_alloc.h"
#include "views/dev_toolbox.h"
#include "widgets/bauhaus.h"
#include "widgets/button.h"
#include "widgets/draw.h"
#include "widgets/label.h"
#include "widgets/notebook.h"
#include "widgets/paint.h"
#include "widgets/togglebutton.h"
#include "widgets/widget_settings.h"
#ifdef GDK_WINDOWING_QUARTZ
#include "osx/osx.h"  // conditional-ok: dt_osx_disallow_fullscreen(), called only under the same test
#endif

#include <math.h>
#include <string.h>

DT_MODULE(1)

#define CAMERA_POLL_MS 200
// How often the live view window looks for a new frame: above the 25 a second the camera's thread
// asks for, so none waits long.
#define LIVEVIEW_POLL_MS 20

typedef struct dt_lib_studio_camera_t
{
  GtkWidget *connect;
  GtkWidget *status;
  GtkWidget *warning;
  GtkWidget *controls;  // everything that needs a camera
  GtkWidget *setting[DT_GPHOTO_SETTINGS];
  GtkWidget *delete_after;
  GtkWidget *autofocus;
  GtkWidget *focus_drive;   // the row of buttons that move the focus by steps
  GtkWidget *capture;
  GtkWidget *liveview;  // the toggle: its state is the window's, shown or hidden
  GtkWidget *progress;

  // The live view window, made the first time it is asked for and hidden, not destroyed, when
  // closed: it opens again where the user left it.
  GtkWidget *liveview_window;
  GtkWidget *liveview_area;
  GtkWidget *grid;          // in the window's toolbar: guide lines over the frame, options on right click
  GtkWidget *zoom_out;
  GtkWidget *zoom_in;
  double frame_left;  // where the last frame was drawn, 0 wide if none
  double frame_top;
  double frame_width;
  double frame_height;
  cairo_surface_t *frame;   // the last frame decoded, in the display's profile
  guint frame_serial;       // its preview_serial
  guint liveview_poll;

  dt_gphoto_t *camera;
  dt_gphoto_state_t state;  // as last polled
  guint poll;
  guint settings_shown;     // the settings_serial the comboboxes were filled from
  char *problem;            // why there is no camera, shown until the next attempt
  gboolean filling;         // the comboboxes are being filled: their changes are not the user's
  guint focus_refused;      // the state's count last told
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
  // Its handler hides the window; the camera's thread turns the camera's live view off as it closes.
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(d->liveview), FALSE);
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
  char *label = dt_gphoto_choice_label(setting, name);
  dt_bauhaus_combobox_add_full(combo, label, DT_BAUHAUS_COMBOBOX_ALIGN_RIGHT, g_strdup(name), g_free, TRUE);
  dt_free(label);
}

/** The zoom buttons, shown when the camera has a zoom whose steps are known, each sensitive while
 * there is a step its way. */
static void _update_zoom(dt_lib_studio_camera_t *d)
{
  if(IS_NULL_PTR(d->zoom_in)) return;
  char *value = NULL;
  char **choices = NULL;
  gboolean readonly = FALSE;
  const gboolean present
      = d->camera && dt_gphoto_get_setting(d->camera, DT_GPHOTO_LIVEVIEW_ZOOM, &value, &choices, &readonly);
  char *in = present ? dt_gphoto_zoom_next((const char *const *)choices, value, 1) : NULL;
  char *out = present ? dt_gphoto_zoom_next((const char *const *)choices, value, -1) : NULL;
  const gboolean usable = present && (in || out);
  gtk_widget_set_visible(d->zoom_in, usable);
  gtk_widget_set_visible(d->zoom_out, usable);
  gtk_widget_set_sensitive(d->zoom_in, in && !readonly);
  gtk_widget_set_sensitive(d->zoom_out, out && !readonly);
  dt_free(in);
  dt_free(out);
  g_strfreev(choices);
  dt_free(value);
}

/** Whether @p setting applies to the files the image quality gives: the raw's settings without a
 * raw, the JPEG's without a JPEG, do not. */
static gboolean _applies(const dt_gphoto_setting_t setting, const gboolean raw, const gboolean processed)
{
  switch(setting)
  {
    case DT_GPHOTO_RAW_COMPRESSION:
    case DT_GPHOTO_RAW_BITS:
    case DT_GPHOTO_RAW_SIZE:
      return raw;
    case DT_GPHOTO_JPEG_SIZE:
    case DT_GPHOTO_COLOR_SPACE:
      return processed;
    default:
      return TRUE;
  }
}

/** Fill the comboboxes with the camera's choices: a setting the camera lacks, or that does not apply
 * to the files the image quality gives, is hidden. */
static void _show_settings(dt_lib_studio_camera_t *d)
{
  char *quality = NULL;
  dt_gphoto_get_setting(d->camera, DT_GPHOTO_QUALITY, &quality, NULL, NULL);
  gboolean raw = TRUE;
  gboolean processed = TRUE;
  dt_gphoto_quality_files(quality, &raw, &processed);
  dt_free(quality);

  d->filling = TRUE;
  for(int s = 0; s < DT_GPHOTO_SETTINGS; s++)
  {
    char *value = NULL;
    char **choices = NULL;
    gboolean readonly = FALSE;
    GtkWidget *combo = d->setting[s];
    // The zoom has buttons, not a combobox.
    if(IS_NULL_PTR(combo)) continue;
    if(_applies(s, raw, processed) && dt_gphoto_get_setting(d->camera, s, &value, &choices, &readonly)
       && choices && choices[0])
    {
      if(s == DT_GPHOTO_SILENT)
      {
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(combo), !g_strcmp0(value, "1"));
        gtk_widget_set_sensitive(combo, !readonly);
        gtk_widget_show(combo);
        g_strfreev(choices);
        dt_free(value);
        continue;
      }
      dt_bauhaus_combobox_clear(combo);
      // Each entry shows a label and keeps the driver's own name, which is what is sent back.
      int current = -1;
      for(int k = 0; choices[k]; k++)
      {
        _add_choice(combo, s, choices[k]);
        if(value && !g_strcmp0(choices[k], value)) current = k;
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
  _update_zoom(d);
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

  const char *folder = dt_conf_get_string_const("studio_capture/folder");
  gchar *warning = NULL;
  if(d->problem)
    warning = g_strdup(d->problem);
  else if(d->camera && s->status == DT_GPHOTO_READY && (IS_NULL_PTR(folder) || !folder[0]))
    warning = g_strdup(_("Choose the folder to watch in the Import module: the shots are copied into it."));
  else if(d->camera && s->status == DT_GPHOTO_READY && !dt_folder_survey_is_active())
    warning = g_strdup(_("The import is stopped: the shots are copied into its folder, and imported once it "
                         "starts."));
  gtk_label_set_text(GTK_LABEL(d->warning), warning ? warning : "");
  gtk_widget_set_visible(d->warning, !IS_NULL_PTR(warning));
  dt_free(warning);

  gchar *progress = NULL;
  if(d->camera && s->capturing)
    progress = g_strdup(_("Taking the picture…"));
  else if(d->camera && s->downloaded > 0)
    progress = g_strdup_printf(ngettext("%d shot copied, the last as %s", "%d shots copied, the last as %s",
                                        s->downloaded),
                               s->downloaded, s->last_file);
  gtk_label_set_text(GTK_LABEL(d->progress), progress ? progress : "");
  gtk_widget_set_visible(d->progress, !IS_NULL_PTR(progress));
  dt_free(progress);
}

static void _update_sensitivity(dt_lib_studio_camera_t *d)
{
  const gboolean ready = d->camera && d->state.status == DT_GPHOTO_READY;
  const char *folder = dt_conf_get_string_const("studio_capture/folder");
  gtk_widget_set_sensitive(d->controls, ready);
  gtk_widget_set_sensitive(d->capture, ready && d->state.can_capture && !d->state.capturing && folder && folder[0]);
  gtk_widget_set_visible(d->capture, !ready || d->state.can_capture);
  gtk_widget_set_sensitive(d->liveview, ready && d->state.can_preview);
  gtk_widget_set_visible(d->autofocus, ready && d->state.can_autofocus);
  gtk_widget_set_visible(d->focus_drive, ready && d->state.can_drive_focus);
  gtk_widget_set_visible(d->liveview, !ready || d->state.can_preview);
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
    dt_gphoto_set_destination(d->camera, dt_conf_get_string_const("studio_capture/folder"),
                              dt_conf_get_bool("studio_capture/camera/delete"));
    dt_gphoto_get_state(d->camera, &d->state);
    _raise_failures(d);
    if(d->state.focus_refused != d->focus_refused)
    {
      d->focus_refused = d->state.focus_refused;
      dt_control_log(_("The camera did not move the focus: it needs a lens it can drive, set to AF."));
    }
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
    d->focus_refused = 0;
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

static void _silent_toggled(GtkToggleButton *button, dt_lib_studio_camera_t *d)
{
  if(d->filling || IS_NULL_PTR(d->camera)) return;
  dt_gphoto_set_setting(d->camera, DT_GPHOTO_SILENT, gtk_toggle_button_get_active(button) ? "1" : "0");
}

static void _autofocus_clicked(__attribute__((unused)) GtkButton *button, dt_lib_studio_camera_t *d)
{
  if(d->camera) dt_gphoto_autofocus(d->camera);
}

static void _focus_drive_clicked(GtkButton *button, dt_lib_studio_camera_t *d)
{
  if(d->camera) dt_gphoto_drive_focus(d->camera, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "focus-step")));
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

/** Draw the last frame, as large as the window allows without cropping, or say why there is none. */
static gboolean _liveview_draw(GtkWidget *widget, cairo_t *cr, dt_lib_studio_camera_t *d)
{
  const int width = gtk_widget_get_allocated_width(widget);
  const int height = gtk_widget_get_allocated_height(widget);
  cairo_set_source_rgb(cr, 0., 0., 0.);
  cairo_paint(cr);

  if(d->frame && d->state.liveview)
  {
    const int frame_width = cairo_image_surface_get_width(d->frame);
    const int frame_height = cairo_image_surface_get_height(d->frame);
    const double scale = fmin((double)width / frame_width, (double)height / frame_height);
    const double left = 0.5 * (width - scale * frame_width);
    const double top = 0.5 * (height - scale * frame_height);
    cairo_save(cr);
    cairo_translate(cr, left, top);
    cairo_scale(cr, scale, scale);
    cairo_set_source_surface(cr, d->frame, 0., 0.);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint(cr);
    cairo_restore(cr);

    // The guides the toolbar button's options choose, over the frame only.
    d->frame_left = left;
    d->frame_top = top;
    d->frame_width = scale * frame_width;
    d->frame_height = scale * frame_height;
    if(dt_conf_get_bool("studio_capture/camera/liveview_guides"))
      dt_guides_draw_lines(cr, left, top, d->frame_width, d->frame_height, 1.f);

    // The focus point set from here, on the whole frame: zoomed in, the camera centres the frame on it
    // as far as the sensor's edges let it, so where it falls is not known exactly.
    if(d->state.focus_known && d->state.zoom_width == 1.)
    {
      const double side = DT_PIXEL_APPLY_DPI(24.);
      const double x = left + d->state.focus_x * d->frame_width - 0.5 * side;
      const double y = top + d->state.focus_y * d->frame_height - 0.5 * side;
      cairo_rectangle(cr, x, y, side, side);
      cairo_set_line_width(cr, DT_PIXEL_APPLY_DPI(3.));
      dt_draw_set_color_overlay(cr, FALSE, 0.6);
      cairo_stroke_preserve(cr);
      cairo_set_line_width(cr, DT_PIXEL_APPLY_DPI(1.));
      dt_draw_set_color_overlay(cr, TRUE, 0.9);
      cairo_stroke(cr);
    }
    return TRUE;
  }
  d->frame_width = 0.;
  d->frame_height = 0.;

  gchar *text = NULL;
  if(d->state.liveview_error[0])
    text = g_strdup_printf(_("No live view: %s"), d->state.liveview_error);
  else
    text = g_strdup(d->state.capturing ? _("Taking the picture…") : _("Waiting for the camera…"));
  PangoLayout *layout = gtk_widget_create_pango_layout(widget, text);
  pango_layout_set_width(layout, MAX(width - 40, 1) * PANGO_SCALE);
  pango_layout_set_wrap(layout, PANGO_WRAP_WORD);
  pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
  int text_width = 0;
  int text_height = 0;
  pango_layout_get_pixel_size(layout, &text_width, &text_height);
  cairo_set_source_rgb(cr, 0.8, 0.8, 0.8);
  cairo_move_to(cr, 20., 0.5 * (height - text_height));
  pango_cairo_show_layout(cr, layout);
  g_object_unref(layout);
  dt_free(text);
  return TRUE;
}

/** @return @p pixbuf, taken as sRGB, converted to the display's profile as an image surface, or NULL. */
static cairo_surface_t *_frame_for_display(const GdkPixbuf *pixbuf)
{
  const int width = gdk_pixbuf_get_width(pixbuf);
  const int height = gdk_pixbuf_get_height(pixbuf);
  const int channels = gdk_pixbuf_get_n_channels(pixbuf);
  const int rowstride = gdk_pixbuf_get_rowstride(pixbuf);
  if(gdk_pixbuf_get_bits_per_sample(pixbuf) != 8 || channels < 3) return NULL;

  cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_RGB24, width, height);
  if(cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS || cairo_image_surface_get_stride(surface) != 4 * width)
  {
    cairo_surface_destroy(surface);
    return NULL;
  }
  // Packed RGBA, as the conversion takes it.
  uint8_t *rgba = g_malloc((size_t)width * height * 4);
  const guchar *pixels = gdk_pixbuf_read_pixels(pixbuf);
#ifdef _OPENMP
#pragma omp parallel for default(firstprivate) schedule(static)
#endif
  for(int y = 0; y < height; y++)
    for(int x = 0; x < width; x++)
    {
      const guchar *in = pixels + (size_t)y * rowstride + (size_t)x * channels;
      uint8_t *out = rgba + ((size_t)y * width + x) * 4;
      out[0] = in[0];
      out[1] = in[1];
      out[2] = in[2];
      out[3] = 255;
    }
  cairo_surface_flush(surface);
  // A live view frame carries no profile: the cameras measured send sRGB JPEGs.
  dt_colorprofiles_rgba8_to_display_bgra8(rgba, cairo_image_surface_get_data(surface), width, height,
                                          DT_COLORSPACE_SRGB);
  cairo_surface_mark_dirty(surface);
  dt_free(rgba);
  return surface;
}

/** Decode the camera's newest frame, if there is one the window has not shown. */
static gboolean _liveview_poll(gpointer user_data)
{
  dt_lib_studio_camera_t *d = (dt_lib_studio_camera_t *)user_data;
  if(IS_NULL_PTR(d->camera))
  {
    d->liveview_poll = 0;
    return G_SOURCE_REMOVE;
  }
  dt_gphoto_get_state(d->camera, &d->state);
  if(d->state.preview_serial != d->frame_serial)
  {
    guint serial = 0;
    GBytes *bytes = dt_gphoto_get_preview(d->camera, &serial);
    if(bytes)
    {
      GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
      gsize size = 0;
      const guchar *data = g_bytes_get_data(bytes, &size);
      GError *error = NULL;
      if(gdk_pixbuf_loader_write(loader, data, size, &error) && gdk_pixbuf_loader_close(loader, &error))
      {
        GdkPixbuf *pixbuf = gdk_pixbuf_loader_get_pixbuf(loader);
        cairo_surface_t *frame = pixbuf ? _frame_for_display(pixbuf) : NULL;
        if(frame)
        {
          if(d->frame) cairo_surface_destroy(d->frame);
          d->frame = frame;
        }
        d->frame_serial = serial;
      }
      else
      {
        // A frame cut short, or in a format the loaders do not know: the next one may do.
        dt_print(DT_DEBUG_CAMCTL, "[studio camera] live view frame %u not decoded: %s\n", serial,
                 error ? error->message : "no image");
        gdk_pixbuf_loader_close(loader, NULL);
        d->frame_serial = serial;
      }
      if(error) g_error_free(error);
      g_object_unref(loader);
      g_bytes_unref(bytes);
    }
  }
  gtk_widget_queue_draw(d->liveview_area);
  return G_SOURCE_CONTINUE;
}

/** Closing the window un-presses the button, whose handler hides it (doc/gtk-patterns.md, "A window a
 * toggle button opens"). */
static gboolean _liveview_delete(__attribute__((unused)) GtkWidget *window,
                                 __attribute__((unused)) GdkEvent *event, dt_lib_studio_camera_t *d)
{
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(d->liveview), FALSE);
  return TRUE;
}

static void _grid_toggled(GtkToggleButton *button, dt_lib_studio_camera_t *d)
{
  dt_conf_set_bool("studio_capture/camera/liveview_guides", gtk_toggle_button_get_active(button));
  gtk_widget_queue_draw(d->liveview_area);
}

static void _guides_preshow(gpointer popover)
{
  dt_guides_update_popover_values(GTK_WIDGET(popover));
}

/** A click sets the focus point. On the whole frame, where it falls; zoomed in, as far from the point
 * set before as from the frame's centre, which the camera keeps on it. */
static gboolean _liveview_pressed(__attribute__((unused)) GtkWidget *widget, GdkEventButton *event,
                                  dt_lib_studio_camera_t *d)
{
  if(event->button != 1 || IS_NULL_PTR(d->camera) || !d->state.can_focus_point || d->frame_width <= 0.)
    return FALSE;
  const double fx = (event->x - d->frame_left) / d->frame_width;
  const double fy = (event->y - d->frame_top) / d->frame_height;
  const double share = d->state.zoom_width;
  if(fx < 0. || fx > 1. || fy < 0. || fy > 1. || share <= 0.) return FALSE;
  double x = fx;
  double y = fy;
  if(share < 1.)
  {
    // Before any point is set here, the zoom was asked on the centre (_zoom_clicked).
    const double cx = d->state.focus_known ? d->state.focus_x : 0.5;
    const double cy = d->state.focus_known ? d->state.focus_y : 0.5;
    // The zoomed frame has the sensor's proportions: one share for both sides.
    x = cx + (fx - 0.5) * share;
    y = cy + (fy - 0.5) * share;
  }
  dt_gphoto_set_focus_point(d->camera, CLAMP(x, 0., 1.), CLAMP(y, 0., 1.));
  return TRUE;
}

static void _zoom_clicked(GtkWidget *button, dt_lib_studio_camera_t *d)
{
  if(IS_NULL_PTR(d->camera)) return;
  const int direction = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "zoom-direction"));
  char *value = NULL;
  char **choices = NULL;
  if(dt_gphoto_get_setting(d->camera, DT_GPHOTO_LIVEVIEW_ZOOM, &value, &choices, NULL))
  {
    char *next = dt_gphoto_zoom_next((const char *const *)choices, value, direction);
    if(next)
    {
      // The camera zooms on its focus point, which is not known until set from here: the centre then,
      // so that a click in the zoomed frame lands where it is meant to.
      if(direction > 0 && d->state.can_focus_point && !d->state.focus_known && d->state.zoom_width == 1.)
        dt_gphoto_set_focus_point(d->camera, 0.5, 0.5);
      dt_gphoto_set_setting(d->camera, DT_GPHOTO_LIVEVIEW_ZOOM, next);
    }
    dt_free(next);
  }
  g_strfreev(choices);
  dt_free(value);
}

static GtkWidget *_zoom_button(dt_lib_studio_camera_t *d, DTGTKCairoPaintIconFunc paint, const int direction,
                               const char *tooltip)
{
  GtkWidget *button = dtgtk_button_new(paint, 0, NULL);
  gtk_widget_set_tooltip_text(button, tooltip);
  g_object_set_data(G_OBJECT(button), "zoom-direction", GINT_TO_POINTER(direction));
  g_signal_connect(G_OBJECT(button), "clicked", G_CALLBACK(_zoom_clicked), d);
  gtk_widget_set_no_show_all(button, TRUE);
  return button;
}

static void _liveview_window_new(dt_lib_studio_camera_t *d)
{
  GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_title(GTK_WINDOW(window), _("Live view"));
  gtk_window_set_type_hint(GTK_WINDOW(window), GDK_WINDOW_TYPE_HINT_UTILITY);
  gtk_window_set_modal(GTK_WINDOW(window), FALSE);
  // Being transient for Ansel's window keeps it above that one only: other applications can cover it,
  // which gtk_window_set_keep_above() would not let them.
  gtk_window_set_transient_for(GTK_WINDOW(window), GTK_WINDOW(dt_gui_main_window()));
  // A UTILITY window lands at the root origin unless it asks (doc/gtk-patterns.md).
  gtk_window_set_position(GTK_WINDOW(window), GTK_WIN_POS_CENTER_ON_PARENT);
  // The Z6's frames are 3:2.
  gtk_window_set_default_size(GTK_WINDOW(window), DT_PIXEL_APPLY_DPI(640), DT_PIXEL_APPLY_DPI(427));
#ifdef GDK_WINDOWING_QUARTZ
  dt_osx_disallow_fullscreen(window);
#endif

  d->liveview_area = gtk_drawing_area_new();
  gtk_widget_set_size_request(d->liveview_area, DT_PIXEL_APPLY_DPI(160), DT_PIXEL_APPLY_DPI(107));
  g_signal_connect(G_OBJECT(d->liveview_area), "draw", G_CALLBACK(_liveview_draw), d);
  gtk_widget_add_events(d->liveview_area, GDK_BUTTON_PRESS_MASK);
  g_signal_connect(G_OBJECT(d->liveview_area), "button-press-event", G_CALLBACK(_liveview_pressed), d);

  // The toolbar, under the frame, styled as the toolbox at the bottom of the left panel.
  GtkWidget *toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING);
  gtk_style_context_add_class(gtk_widget_get_style_context(toolbar), "dt-module-toolbox");
  d->zoom_out = _zoom_button(d, dtgtk_cairo_paint_minus_simple, -1, _("Show more of the frame"));
  d->zoom_in = _zoom_button(d, dtgtk_cairo_paint_plus_simple, 1, _("Zoom in on the focus point"));
  gtk_box_pack_start(GTK_BOX(toolbar), d->zoom_out, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(toolbar), d->zoom_in, FALSE, FALSE, 0);
  d->grid = dtgtk_togglebutton_new(dtgtk_cairo_paint_grid, 0, NULL);
  gtk_widget_set_tooltip_text(d->grid, _("Toggle guide lines\nright click for guides options"));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(d->grid), dt_conf_get_bool("studio_capture/camera/liveview_guides"));
  g_signal_connect(G_OBJECT(d->grid), "toggled", G_CALLBACK(_grid_toggled), d);
  // The same options as the toolbox's guides button, and the same settings: only the toggle is
  // this window's own. The popover goes with the button.
  GtkWidget *guides = dt_guides_popover(d->grid);
  dt_dev_toolbox_connect_popover(d->grid, guides);
  dt_dev_toolbox_popover_set_preshow(guides, _guides_preshow, guides);
  g_signal_connect_swapped(G_OBJECT(guides), "closed", G_CALLBACK(gtk_widget_queue_draw), d->liveview_area);
  gtk_box_pack_end(GTK_BOX(toolbar), d->grid, FALSE, FALSE, 0);

  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_pack_start(GTK_BOX(box), d->liveview_area, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(box), toolbar, FALSE, FALSE, 0);
  gtk_container_add(GTK_CONTAINER(window), box);
  g_signal_connect(G_OBJECT(window), "delete-event", G_CALLBACK(_liveview_delete), d);
  d->liveview_window = window;
  // Fill the zoom at the next poll.
  d->settings_shown = 0;
}

static void _liveview_toggled(GtkToggleButton *button, dt_lib_studio_camera_t *d)
{
  const gboolean on = gtk_toggle_button_get_active(button) && d->camera;
  if(on == (d->liveview_window && gtk_widget_get_visible(d->liveview_window))) return;
  if(d->camera) dt_gphoto_set_liveview(d->camera, on);

  if(on)
  {
    if(IS_NULL_PTR(d->liveview_window)) _liveview_window_new(d);
    g_clear_pointer(&d->frame, cairo_surface_destroy);
    d->frame_serial = d->state.preview_serial;
    gchar *title = g_strdup_printf(_("Live view: %s"), d->state.model);
    gtk_window_set_title(GTK_WINDOW(d->liveview_window), title);
    dt_free(title);
    gtk_widget_show_all(d->liveview_window);
    gtk_widget_set_tooltip_text(d->liveview_area,
                                d->state.can_focus_point ? _("Click to set the camera's focus point there") : NULL);
    if(!d->liveview_poll) d->liveview_poll = g_timeout_add(LIVEVIEW_POLL_MS, _liveview_poll, d);
  }
  else
  {
    if(d->liveview_poll) g_source_remove(d->liveview_poll);
    d->liveview_poll = 0;
    if(d->liveview_window) gtk_widget_hide(d->liveview_window);
    g_clear_pointer(&d->frame, cairo_surface_destroy);
  }
}

void gui_init(dt_lib_module_t *self)
{
  dt_lib_studio_camera_t *d = (dt_lib_studio_camera_t *)g_malloc0(sizeof(dt_lib_studio_camera_t));
  self->data = d;

  self->widget = gtk_box_new(GTK_ORIENTATION_VERTICAL, DT_GUI_BOX_SPACING);

  /* The connection: which camera, its battery, and the button. */
  GtkWidget *connection = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING);
  d->status = dt_ui_wrapping_label_new(_("Not connected"));
  gtk_box_pack_start(GTK_BOX(connection), d->status, TRUE, TRUE, 0);
  d->connect = gtk_toggle_button_new_with_label(_("Connect"));
  gtk_widget_set_valign(d->connect, GTK_ALIGN_START);
  gtk_widget_set_tooltip_text(d->connect, _("Find the camera on USB and take hold of it. One program at a time: "
                                            "the file manager must not have opened it."));
  g_signal_connect(G_OBJECT(d->connect), "toggled", G_CALLBACK(_connect_toggled), d);
  gtk_box_pack_end(GTK_BOX(connection), d->connect, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(self->widget), connection, FALSE, FALSE, 0);

  d->warning = dt_ui_wrapping_label_new(NULL);
  gtk_widget_set_no_show_all(d->warning, TRUE);
  gtk_box_pack_start(GTK_BOX(self->widget), d->warning, FALSE, FALSE, 0);

  d->controls = gtk_box_new(GTK_ORIENTATION_VERTICAL, DT_GUI_BOX_SPACING);
  gtk_box_pack_start(GTK_BOX(self->widget), d->controls, FALSE, FALSE, 0);

  /* The settings, with the camera's own choices: each one hidden until the camera shows it has it.
   * The exposure's on one tab, the file a shot gives and what depends on it on another. */
  GtkNotebook *notebook = dt_ui_notebook_new();
  gtk_box_pack_start(GTK_BOX(d->controls), GTK_WIDGET(notebook), FALSE, FALSE, 0);
  GtkWidget *exposure = dt_ui_notebook_page(notebook, _("Exposure"), _("How each shot is exposed, and where "
                                                                        "the camera keeps it"));
  GtkWidget *file = dt_ui_notebook_page(notebook, _("File options"), _("The file each shot gives, and the "
                                                                       "settings that depend on it"));
  GtkWidget *focusing = gtk_box_new(GTK_ORIENTATION_VERTICAL, DT_GUI_BOX_SPACING);
  const char *const labels[DT_GPHOTO_MODULE_SETTINGS] = {
    [DT_GPHOTO_ISO] = _("ISO"),
    [DT_GPHOTO_SHUTTER] = _("Shutter speed"),
    [DT_GPHOTO_APERTURE] = _("Aperture"),
    [DT_GPHOTO_TARGET] = _("Kept on"),
    [DT_GPHOTO_FOCUS_AREA] = _("AF-area mode"),
    [DT_GPHOTO_QUALITY] = _("Image quality"),
    [DT_GPHOTO_RAW_COMPRESSION] = _("Raw compression"),
    [DT_GPHOTO_RAW_BITS] = _("Raw bit depth"),
    [DT_GPHOTO_RAW_SIZE] = _("Raw size"),
    [DT_GPHOTO_JPEG_SIZE] = _("JPEG size"),
    [DT_GPHOTO_COLOR_SPACE] = _("JPEG color space"),
  };
  for(int s = 0; s < DT_GPHOTO_MODULE_SETTINGS; s++)
  {
    // On or off: a box rather than a list of two.
    if(s == DT_GPHOTO_SILENT)
    {
      d->setting[s] = gtk_check_button_new_with_label(_("Silent photography"));
      gtk_widget_set_tooltip_text(d->setting[s],
                                  _("Expose with an electronic shutter: nothing moves in the camera, so no "
                                    "vibration and no shutter wear. The camera may give no flash and fewer ISO, "
                                    "and a flickering light may show as bands."));
      g_signal_connect(G_OBJECT(d->setting[s]), "toggled", G_CALLBACK(_silent_toggled), d);
      gtk_widget_set_no_show_all(d->setting[s], TRUE);
      gtk_box_pack_start(GTK_BOX(exposure), d->setting[s], FALSE, FALSE, 0);
      continue;
    }
    // No module, as in the other utility modules: a module would make it a processing module's control.
    d->setting[s] = dt_bauhaus_combobox_new(dt_bauhaus_get_global(), DT_GUI_MODULE(NULL));
    dt_bauhaus_widget_set_label(d->setting[s], labels[s]);
    g_object_set_data(G_OBJECT(d->setting[s]), "camera-setting", GINT_TO_POINTER(s));
    g_signal_connect(G_OBJECT(d->setting[s]), "value-changed", G_CALLBACK(_setting_changed), d);
    gtk_widget_set_no_show_all(d->setting[s], TRUE);
    // The enum lists the file's settings from the image quality on.
    GtkWidget *page = s >= DT_GPHOTO_QUALITY ? file : s == DT_GPHOTO_FOCUS_AREA ? focusing : exposure;
    gtk_box_pack_start(GTK_BOX(page), d->setting[s], FALSE, FALSE, 0);
  }

  d->delete_after = gtk_check_button_new_with_label(_("Delete from the camera once copied"));
  gtk_widget_set_tooltip_text(d->delete_after, _("Leave nothing on the camera's card or memory once a shot is in "
                                                 "the import folder. Unchecked, the card keeps a copy."));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(d->delete_after), dt_conf_get_bool("studio_capture/camera/delete"));
  g_signal_connect(G_OBJECT(d->delete_after), "toggled", G_CALLBACK(_delete_toggled), d);
  gtk_box_pack_start(GTK_BOX(exposure), d->delete_after, FALSE, FALSE, 0);

  /* Focusing, under the exposure: the AF-area mode, then the lens driven from here. */
  gtk_box_pack_start(GTK_BOX(exposure), dt_ui_section_label_new(_("Focusing")), FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(exposure), focusing, FALSE, FALSE, 0);
  d->autofocus = gtk_button_new_with_label(_("Autofocus"));
  gtk_widget_set_tooltip_text(d->autofocus, _("Let the camera focus by itself, as a half-press of the shutter "
                                              "button would"));
  g_signal_connect(G_OBJECT(d->autofocus), "clicked", G_CALLBACK(_autofocus_clicked), d);
  gtk_widget_set_no_show_all(d->autofocus, TRUE);
  gtk_box_pack_start(GTK_BOX(focusing), d->autofocus, FALSE, FALSE, 0);
  d->focus_drive = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING);
  gtk_box_set_homogeneous(GTK_BOX(d->focus_drive), TRUE);
  gtk_widget_set_no_show_all(d->focus_drive, TRUE);
  const struct
  {
    const char *label;
    int step;  // see dt_gphoto_drive_focus()
    const char *tooltip;
  } drives[] = {
    { "«", -2, N_("Move the focus closer, by a large step") },
    { "‹", -1, N_("Move the focus closer, by a small step") },
    { "›", 1, N_("Move the focus towards infinity, by a small step") },
    { "»", 2, N_("Move the focus towards infinity, by a large step") },
  };
  for(size_t k = 0; k < G_N_ELEMENTS(drives); k++)
  {
    GtkWidget *button = gtk_button_new_with_label(drives[k].label);
    gtk_widget_set_tooltip_text(button, _(drives[k].tooltip));
    g_object_set_data(G_OBJECT(button), "focus-step", GINT_TO_POINTER(drives[k].step));
    g_signal_connect(G_OBJECT(button), "clicked", G_CALLBACK(_focus_drive_clicked), d);
    gtk_box_pack_start(GTK_BOX(d->focus_drive), button, TRUE, TRUE, 0);
    gtk_widget_show(button);
  }
  gtk_box_pack_start(GTK_BOX(focusing), d->focus_drive, FALSE, FALSE, 0);

  d->capture = gtk_button_new_with_label(_("Take a picture"));
  gtk_widget_set_tooltip_text(d->capture, _("Fire the camera over USB. Shots fired from the camera itself, or "
                                            "through the scanning light, are copied the same way."));
  g_signal_connect(G_OBJECT(d->capture), "clicked", G_CALLBACK(_capture_clicked), d);
  gtk_box_pack_start(GTK_BOX(d->controls), d->capture, FALSE, FALSE, 0);

  d->liveview = gtk_toggle_button_new_with_label(_("Live view"));
  gtk_widget_set_tooltip_text(d->liveview, _("Show what the camera sees in a window kept above Ansel's. "
                                             "Shots can be taken while it is open."));
  g_signal_connect(G_OBJECT(d->liveview), "toggled", G_CALLBACK(_liveview_toggled), d);
  gtk_box_pack_start(GTK_BOX(d->controls), d->liveview, FALSE, FALSE, 0);

  d->progress = dt_ui_wrapping_label_new(NULL);
  gtk_widget_set_no_show_all(d->progress, TRUE);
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
  if(d->liveview_poll) g_source_remove(d->liveview_poll);
  if(d->liveview_window) gtk_widget_destroy(d->liveview_window);
  g_clear_pointer(&d->frame, cairo_surface_destroy);
  dt_free(d->problem);
  dt_free(self->data);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

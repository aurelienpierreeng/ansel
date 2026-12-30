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

/** The Light module's page for the scanlight, the RGB film-scanning light of jackw01. It does what
    the light's own web app does: connect, light the LEDs by hand, keep the light's default and trim,
    and take the shots of a frame, one per colour, firing the camera through the light's jack. With the
    Camera module, it also normalizes red, green and blue, or the white light, on a spot of the frame.
    The light itself is common/scanlight.c and the normalization libs/scanlight_normalize.c; this page
    only shows them, and studio_light.c holds the page.

    Nothing here waits on the light from the GUI thread. Opening a port waits up to 1.5 s for an
    answer, so connecting runs on a thread of its own, as the normalization does; a 200 ms timer then
    picks up their results and progress and, while connected, the light's state. Nothing is ever queued
    for the GUI thread to run later, so nothing can outlive the page. doc/scanlight.md has the light and
    the protocol. */

#include "common/scanlight.h"
#include "common/camera_trigger.h"
#include "common/capture_frame.h"
#include "common/conf.h"
#include "common/light_balance.h"
#include "common/utility.h"
#include "control/jobs/control_jobs.h"
#include "control/user_message.h"
#include "gui/alert.h"
#include "libs/scanlight_normalize.h"
#include "libs/studio_light_device.h"
#include "system/macros.h"
#include "system/mem_alloc.h"
#include "widgets/bauhaus.h"
#include "widgets/collapsible_section.h"
#include "widgets/label.h"
#include "widgets/notebook.h"
#include "widgets/widget_settings.h"

#include <glib/gi18n.h>
#include <math.h>
#include <string.h>

#define LIGHT_POLL_MS 200
// Above this the web app warns of the heat (config.js), a little under the firmware's cutoff.
#define LIGHT_HOT_MDEGC 77000
// Start and Cancel share a button: after a click it waits this long, so a double click starts no
// sequence it would at once cancel, nor cancels one to start the next.
#define LIGHT_START_COOLDOWN_MS 500

// What the web app's buttons light, in the order of a colour packet: R, G, B, W, IR.
typedef enum dt_lib_scanlight_mask_t
{
  LIGHT_OFF = 0,
  LIGHT_RGB,
  LIGHT_WHITE,
  LIGHT_RED,
  LIGHT_GREEN,
  LIGHT_BLUE,
  LIGHT_IR,
  LIGHT_MASKS
} dt_lib_scanlight_mask_t;

static const uint8_t _masks[LIGHT_MASKS][DT_SCANLIGHT_CHANNELS] = {
  [LIGHT_OFF] = { 0, 0, 0, 0, 0 },   [LIGHT_RGB] = { 1, 1, 1, 0, 0 },   [LIGHT_WHITE] = { 0, 0, 0, 1, 0 },
  [LIGHT_RED] = { 1, 0, 0, 0, 0 },   [LIGHT_GREEN] = { 0, 1, 0, 0, 0 }, [LIGHT_BLUE] = { 0, 0, 1, 0, 0 },
  [LIGHT_IR] = { 0, 0, 0, 0, 1 },
};

// The web app's four sequences (config.js): one shot per step.
typedef struct dt_lib_scanlight_sequence_t
{
  const char *label;
  dt_lib_scanlight_mask_t steps[4];
  int n_steps;
  dt_lib_scanlight_mask_t keep_on;  // what "keep the light on" leaves lit
  gboolean ir;                         // needs the infrared LEDs
  int merged;                          // the first shots, one a colour, merged into one raw
} dt_lib_scanlight_sequence_t;

static const dt_lib_scanlight_sequence_t _sequences[] = {
  { N_("R, G, B"), { LIGHT_RED, LIGHT_GREEN, LIGHT_BLUE }, 3, LIGHT_RGB, FALSE, 3 },
  { N_("R, G, B, IR"), { LIGHT_RED, LIGHT_GREEN, LIGHT_BLUE, LIGHT_IR }, 4, LIGHT_RGB, TRUE, 3 },
  { N_("RGB, IR"), { LIGHT_RGB, LIGHT_IR }, 2, LIGHT_RGB, TRUE, 0 },
  { N_("W, IR"), { LIGHT_WHITE, LIGHT_IR }, 2, LIGHT_WHITE, TRUE, 0 },
};
#define LIGHT_SEQUENCES ((int)G_N_ELEMENTS(_sequences))

static const char *const _level_keys[4] = { "studio_capture/light/scanlight/red", "studio_capture/light/scanlight/green",
                                            "studio_capture/light/scanlight/blue", "studio_capture/light/scanlight/white" };

/** A preset: the levels of R, G, B and W, a film's balance. The timings belong to the camera. */
typedef struct dt_lib_scanlight_params_t
{
  int32_t levels[4];
} dt_lib_scanlight_params_t;

typedef struct dt_lib_scanlight_t
{
  GtkWidget *connect;
  GtkWidget *status;
  GtkWidget *telemetry;
  GtkWidget *warning;
  GtkWidget *controls;       // everything that needs a light

  GtkWidget *level[4];       // R, G, B, W
  GtkWidget *mask_button[LIGHT_MASKS];
  GtkWidget *load_default;
  GtkWidget *save_default;

  dt_gui_collapsible_section_t trim_section;
  GtkWidget *trim[4];
  GtkWidget *trim_write;

  GtkWidget *capture;        // the shutter's settings and the sequences
  GtkWidget *pre_delay;
  GtkWidget *pulse;
  GtkWidget *post_delay;
  GtkWidget *keep_on;
  GtkWidget *focus;
  GtkWidget *merge;
  GtkWidget *merge_remove;
  GtkWidget *sequence_button[LIGHT_SEQUENCES];  // which sequence Start runs, one active at a time
  GtkWidget *test_shutter;
  GtkWidget *normalize;
  GtkWidget *normalize_white;
  GtkWidget *cancel_control;  // cancels as start does while a run is going, among the controls
  GtkWidget *start;           // starts the chosen sequence, and cancels what runs
  GtkWidget *progress;
  GtkWidget *fired_by;  // says, over Start, whether the jack or the Camera module fires the sequences

  // GUI thread only.
  dt_scanlight_t *light;
  dt_scanlight_state_t state;   // as last polled
  guint poll;
  char *path;                   // the light's port
  char *problem;                // why there is no light, shown until the next attempt
  dt_lib_scanlight_mask_t mask;  // what the buttons last lit; LIGHT_OFF before any
  int running;                  // the index of the running sequence in _sequences, or -1
  int chosen;                   // the index in _sequences of the sequence Start runs
  guint start_cooldown;         // the timer that gives the start button back after a click, or 0
  gboolean trim_shown;          // the light's trim was put in the sliders

  // The connection attempt: the thread reads hint, then writes the rest before it sets done.
  GThread *connector;
  char *hint;
  gint done;
  dt_scanlight_t *found;
  char *found_path;
  dt_scanlight_error_t error;
  gboolean dropped;             // another kind of light was chosen while searching: close what is found
  gboolean frame_open;          // the running sequence's shots are followed to be merged
  dt_scanlight_normalize_t *normalization;  // the normalization running, or NULL
} dt_lib_scanlight_t;

/**
 * @brief Find the light: the port that answered last time first, then every other one.
 *
 * The worst outcome is kept to explain a failure: a port held by another program says more than
 * one that did not answer, which says more than none that would open.
 */
static gpointer _connector(gpointer user_data)
{
  dt_lib_scanlight_t *d = (dt_lib_scanlight_t *)user_data;
  GList *ports = dt_scanlight_list_ports();
  if(d->hint && d->hint[0])
  {
    GList *same = g_list_find_custom(ports, d->hint, (GCompareFunc)g_strcmp0);
    if(same)
    {
      ports = g_list_remove_link(ports, same);
      ports = g_list_concat(same, ports);
    }
  }

  dt_scanlight_error_t worst = DT_SCANLIGHT_ERROR_OPEN;
  char *worst_path = NULL;
  for(GList *p = ports; p && !d->found; p = g_list_next(p))
  {
    const char *path = (const char *)p->data;
    dt_scanlight_t *light = NULL;
    const dt_scanlight_error_t error = dt_scanlight_open(path, &light);
    if(error == DT_SCANLIGHT_OK)
    {
      d->found = light;
      d->found_path = g_strdup(path);
    }
    else if(IS_NULL_PTR(worst_path) || error == DT_SCANLIGHT_ERROR_BUSY
            || (error == DT_SCANLIGHT_ERROR_NO_ANSWER && worst == DT_SCANLIGHT_ERROR_OPEN))
    {
      worst = error;
      dt_free(worst_path);
      worst_path = g_strdup(path);
    }
  }
  g_list_free_full(ports, g_free);

  if(IS_NULL_PTR(d->found))
  {
    d->error = worst;
    d->found_path = worst_path;  // NULL when there was no port at all
  }
  else
    dt_free(worst_path);
  g_atomic_int_set(&d->done, TRUE);
  return NULL;
}

static void _set_problem(dt_lib_scanlight_t *d, char *problem)
{
  dt_free(d->problem);
  d->problem = problem;
}

static char *_describe_failure(const dt_scanlight_error_t error, const char *path)
{
  if(IS_NULL_PTR(path)) return g_strdup(_("No serial port found: is the light plugged in by its control port?"));
  switch(error)
  {
    case DT_SCANLIGHT_ERROR_BUSY:
      return g_strdup_printf(_("%s is held by another program: disconnect the light in its web app, or close it."),
                             path);
    case DT_SCANLIGHT_ERROR_NO_ANSWER:
      return g_strdup_printf(_("Nothing on %s answered as a scanning light."), path);
    default:
#ifdef __linux__
      return g_strdup_printf(_("%s could not be opened. Your user must belong to the dialout group."), path);
#else
      return g_strdup_printf(_("%s could not be opened."), path);
#endif
  }
}

/* The sliders are in EV of the level below 255. The firmware turns a level into the duty cycle of a
 * 40 kHz PWM, linearly and without a curve (main.c, update_pwm_pin()), so one EV less is half the duty
 * cycle. The light itself falls by less, each LED behaving as the level plus an offset (doc/scanlight.md).
 * The levels kept, sent and in presets stay 0 to 255; level 1, the dimmest a lit channel can be, is
 * LIGHT_MIN_EV. */
#define LIGHT_MIN_EV -8.f

static float _ev_of_level(const int level)
{
  return level > 0 ? log2f(level / 255.f) : LIGHT_MIN_EV;
}

static uint8_t _level_of_ev(const float ev)
{
  return (uint8_t)CLAMP(roundf(255.f * exp2f(ev)), 1.f, 255.f);
}

/** The level of a channel as the sliders set it: infrared has none, the web app sends it full. */
static uint8_t _level(const dt_lib_scanlight_t *d, const int channel)
{
  if(channel == DT_SCANLIGHT_IR) return 255;
  return _level_of_ev(dt_bauhaus_slider_get(d->level[channel]));
}

static void _levels_of(const dt_lib_scanlight_t *d, const dt_lib_scanlight_mask_t mask,
                       uint8_t levels[DT_SCANLIGHT_CHANNELS])
{
  for(int c = 0; c < DT_SCANLIGHT_CHANNELS; c++) levels[c] = _masks[mask][c] ? _level(d, c) : 0;
}

/** Light what the buttons last chose, at the sliders' levels. A failed write marks the light lost,
 * which the next poll handles. */
static void _send_levels(dt_lib_scanlight_t *d)
{
  if(IS_NULL_PTR(d->light) || d->running >= 0 || d->normalization) return;
  uint8_t levels[DT_SCANLIGHT_CHANNELS];
  _levels_of(d, d->mask, levels);
  dt_scanlight_set_color(d->light, levels, FALSE);
}

/** No light: what dt_scanlight_open() starts from, so that nothing reads as a measure. */
static void _reset_state(dt_lib_scanlight_t *d)
{
  d->state = (dt_scanlight_state_t){ .fw_version = -1, .hw_version = -1,
                                     .vbus_mv = G_MININT32, .led_temp_mdegc = G_MININT32 };
}

static void _disconnect(dt_lib_scanlight_t *d)
{
  if(IS_NULL_PTR(d->light)) return;
  // The normalization's thread uses the light: it stops first, after the shot it takes and its measure,
  // and its outcome is dropped.
  if(d->normalization)
  {
    dt_scanlight_normalize_cancel(d->normalization);
    dt_scanlight_normalize_finish(d->normalization, NULL);
    d->normalization = NULL;
  }
  // Waits for a running sequence to stop, which sends its end levels, and for the reader thread:
  // a tenth of a second, or until the shot the camera is taking over USB is in.
  dt_scanlight_close(d->light);
  d->light = NULL;
  // Stopped before the poll saw it end: which shots it took is not known, so its frame is dropped.
  if(d->frame_open) dt_capture_frame_end(0);
  d->frame_open = FALSE;
  d->running = -1;
  _reset_state(d);
}

/** The running sequence stopped short, for the reason @p message gives: this says which shots are
 * missing. */
static void _interrupted(const dt_lib_scanlight_t *d, const char *message)
{
  const dt_lib_scanlight_sequence_t *s = &_sequences[d->running];
  gchar *item = g_strdup_printf(_("%s on %s: %d of %d shots taken"), _(s->label), d->path,
                                d->state.sequence_shots, s->n_steps);
  dt_control_alert(_("Capture interrupted"), message, item);
  dt_free(item);
}

/** The light stopped answering. During a sequence, the shots after it are missing: that needs the
 * user's attention, so it is an alert. Otherwise the module's status says it. */
static void _lost(dt_lib_scanlight_t *d)
{
  if(d->running >= 0)
    _interrupted(d, _("The scanning light stopped answering during a capture sequence: the shots after it "
                      "were not taken."));
  _set_problem(d, g_strdup_printf(_("The light on %s stopped answering: it was unplugged, or its port was closed."),
                                  d->path));
  _disconnect(d);
}

static void _update_sensitivity(dt_lib_scanlight_t *d)
{
  const gboolean connected = !IS_NULL_PTR(d->light);
  const gboolean powered = dt_scanlight_supply(&d->state) != DT_SCANLIGHT_SUPPLY_NONE;
  const gboolean idle = d->running < 0 && !d->normalization;
  // As the web app: nothing is offered while the light has no power, the shutter included.
  gtk_widget_set_sensitive(d->controls, connected && powered);
  for(int k = 0; k < LIGHT_MASKS; k++) gtk_widget_set_sensitive(d->mask_button[k], idle);
  gtk_widget_set_sensitive(d->load_default, idle && d->state.has_default_rgb);
  gtk_widget_set_sensitive(d->save_default, idle);
  gtk_widget_set_sensitive(d->trim_write, idle && d->state.has_trim);
  for(int k = 0; k < LIGHT_SEQUENCES; k++) gtk_widget_set_sensitive(d->sequence_button[k], idle);
  gtk_widget_set_sensitive(d->test_shutter, idle);
  gtk_widget_set_sensitive(d->normalize, idle && dt_camera_trigger_available());
  gtk_widget_set_sensitive(d->normalize_white, idle && dt_camera_trigger_available());
  gtk_widget_set_sensitive(d->cancel_control, !idle);
  // Idle, the button starts the chosen sequence; otherwise it cancels what runs, the normalization
  // included, as the one among the controls does.
  gtk_button_set_label(GTK_BUTTON(d->start), idle ? _("Start") : _("Cancel"));
  gtk_widget_set_tooltip_text(d->start, idle ? _("Run the chosen sequence")
                                             : _("Stop the sequence or the normalization before its next shot"));
  gtk_widget_set_sensitive(d->start, !d->start_cooldown);

  g_signal_handlers_block_matched(d->connect, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, d);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(d->connect), connected || d->connector);
  g_signal_handlers_unblock_matched(d->connect, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, d);
  gtk_button_set_label(GTK_BUTTON(d->connect), connected ? _("Disconnect") : _("Connect"));
  // An open in progress cannot be stopped: it ends within 1.5 s a port.
  gtk_widget_set_sensitive(d->connect, !d->connector);
}

static void _sequence_toggled(GtkToggleButton *button, dt_lib_scanlight_t *d);

/** One sequence button active, the chosen one: a click on it again leaves it active. */
static void _show_chosen(dt_lib_scanlight_t *d)
{
  for(int k = 0; k < LIGHT_SEQUENCES; k++)
  {
    g_signal_handlers_block_by_func(d->sequence_button[k], _sequence_toggled, d);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(d->sequence_button[k]), k == d->chosen);
    g_signal_handlers_unblock_by_func(d->sequence_button[k], _sequence_toggled, d);
  }
}

/** Show what the light can do, once it has said what it is. */
static void _show_features(dt_lib_scanlight_t *d)
{
  const uint32_t features = dt_scanlight_features(d->state.hw_version);
  gtk_widget_set_visible(d->level[DT_SCANLIGHT_WHITE], features & DT_SCANLIGHT_FEATURE_WHITE);
  gtk_widget_set_visible(d->mask_button[LIGHT_WHITE], features & DT_SCANLIGHT_FEATURE_WHITE);
  gtk_widget_set_visible(d->normalize_white, features & DT_SCANLIGHT_FEATURE_WHITE);
  gtk_widget_set_visible(d->mask_button[LIGHT_IR], features & DT_SCANLIGHT_FEATURE_IR);
  gtk_widget_set_visible(d->capture, features & DT_SCANLIGHT_FEATURE_SHUTTER);
  gtk_widget_set_visible(d->focus, features & DT_SCANLIGHT_FEATURE_FOCUS);
  for(int k = 0; k < LIGHT_SEQUENCES; k++)
    gtk_widget_set_visible(d->sequence_button[k], !_sequences[k].ir || (features & DT_SCANLIGHT_FEATURE_IR));
  gtk_widget_set_visible(d->trim_section.expander, features & DT_SCANLIGHT_FEATURE_TRIM);
  // A sequence chosen on a light with infrared needs it: on one without, Start runs R, G, B. What
  // is stored is left as it is, and chosen again on the next light that has it.
  d->chosen = CLAMP(dt_conf_get_int("studio_capture/light/scanlight/sequence"), 0, LIGHT_SEQUENCES - 1);
  if(!gtk_widget_get_visible(d->sequence_button[d->chosen])) d->chosen = 0;
  _show_chosen(d);
}

/** A widget that _show_features() hides on some boards: shown now, then out of reach of the
 * gtk_widget_show_all() the module's frame gets each time the view is entered. */
static void _feature_widget(GtkWidget *widget)
{
  gtk_widget_show_all(widget);
  gtk_widget_set_no_show_all(widget, TRUE);
}

static void _update_labels(dt_lib_scanlight_t *d)
{
  if(d->connector)
  {
    gtk_label_set_text(GTK_LABEL(d->status), _("Looking for the light..."));
  }
  else if(d->light)
  {
    const char *hw = dt_scanlight_hardware_name(d->state.hw_version);
    const char *fw = dt_scanlight_firmware_name(d->state.fw_version);
    gchar *hw_text = hw ? g_strdup(hw) : g_strdup_printf(_("unknown light %d"), d->state.hw_version);
    gchar *fw_text = fw ? g_strdup(fw) : g_strdup_printf("%d", d->state.fw_version);
    gchar *text = g_strdup_printf(_("%s, firmware %s\non %s"), hw_text, fw_text, d->path);
    gtk_label_set_text(GTK_LABEL(d->status), text);
    dt_free(text);
    dt_free(fw_text);
    dt_free(hw_text);
  }
  else
    gtk_label_set_text(GTK_LABEL(d->status), d->problem ? d->problem : _("Not connected"));

  // Telemetry: the web app shows the temperature only above 5 °C, as a board without a sensor
  // reads below.
  GString *telemetry = g_string_new(NULL);
  if(d->light && d->state.vbus_mv != G_MININT32)
    g_string_append_printf(telemetry, _("Supply %.2f V"), d->state.vbus_mv / 1000.f);
  if(d->light && d->state.led_temp_mdegc != G_MININT32 && d->state.led_temp_mdegc > 5000)
  {
    if(telemetry->len) g_string_append(telemetry, "   ");
    g_string_append_printf(telemetry, _("LEDs %.1f °C"), d->state.led_temp_mdegc / 1000.f);
  }
  gtk_label_set_text(GTK_LABEL(d->telemetry), telemetry->str);
  gtk_widget_set_visible(d->telemetry, telemetry->len > 0);
  g_string_free(telemetry, TRUE);

  const char *warning = NULL;
  if(d->light)
  {
    const dt_scanlight_supply_t supply = dt_scanlight_supply(&d->state);
    const int32_t cutoff = dt_scanlight_cutoff_mdegc(d->state.fw_version);
    if(supply == DT_SCANLIGHT_SUPPLY_NONE)
      warning = _("Connect a USB-C power supply to the light's power port: without it, the LEDs stay off.");
    else if(d->state.led_temp_mdegc != G_MININT32 && d->state.led_temp_mdegc > LIGHT_HOT_MDEGC)
      warning = cutoff ? _("The LEDs are hot: the light switches them off at 80 °C.")
                       : _("The LEDs are hot, and this firmware does not switch them off: let the light cool down.");
    else if(supply == DT_SCANLIGHT_SUPPLY_REDUCED)
      warning = _("Reduced brightness: a USB-C supply of 9 V and 18 W or more gives the full brightness.");
  }
  gtk_label_set_text(GTK_LABEL(d->warning), warning ? warning : "");
  gtk_widget_set_visible(d->warning, !IS_NULL_PTR(warning));

  if(d->running >= 0)
  {
    gchar *text = g_strdup_printf(_("%s: %d of %d shots taken"), _(_sequences[d->running].label),
                                  d->state.sequence_shots, _sequences[d->running].n_steps);
    gtk_label_set_text(GTK_LABEL(d->progress), text);
    dt_free(text);
  }
  else if(d->normalization)
  {
    const char *const colours[4] = { _("red"), _("green"), _("blue"), _("white") };
    int round = 1;
    int channel = 0;
    dt_scanlight_normalize_progress(d->normalization, &round, &channel);
    gchar *text = g_strdup_printf(_("Normalizing: round %d, %s shot"), round, colours[CLAMP(channel, 0, 3)]);
    gtk_label_set_text(GTK_LABEL(d->progress), text);
    dt_free(text);
  }
  gtk_widget_set_visible(d->progress, d->running >= 0 || d->normalization);

  const gboolean usb = dt_camera_trigger_available();
  gtk_label_set_text(GTK_LABEL(d->fired_by), usb ? _("Camera fired by: USB") : _("Camera fired by: Scanlight"));
  gtk_widget_set_tooltip_text(d->fired_by,
                              usb ? _("The light will not fire the camera: the Camera module holds it and fires it "
                                      "over USB, each colour waiting for its picture")
                                  : _("The light fires the camera through the cable from its shutter jack, with the "
                                      "timings above"));
  // The pulse and the half-press are the jack's: unused while the camera is fired over USB.
  gtk_widget_set_sensitive(d->pulse, !usb);
  gtk_widget_set_sensitive(d->focus, !usb);
  // Only the Camera module says which files a shot made: without it, nothing to merge.
  gtk_widget_set_sensitive(d->merge, usb);
  gtk_widget_set_sensitive(d->merge_remove, usb && dt_conf_get_bool("studio_capture/light/scanlight/merge"));
}

static void _show_trim(dt_lib_scanlight_t *d)
{
  for(int k = 0; k < 4; k++) dt_bauhaus_slider_set(d->trim[k], d->state.trim[k]);
  d->trim_shown = TRUE;
}

static void _adopt_connection(dt_lib_scanlight_t *d)
{
  g_thread_join(d->connector);
  d->connector = NULL;
  g_atomic_int_set(&d->done, FALSE);

  if(d->found && !d->dropped)
  {
    d->light = d->found;
    dt_free(d->path);
    d->path = d->found_path;
    _set_problem(d, NULL);
    d->mask = LIGHT_OFF;
    d->running = -1;
    d->trim_shown = FALSE;
    dt_conf_set_string("studio_capture/light/scanlight/port", d->path);
    dt_scanlight_get_state(d->light, &d->state);
    _show_features(d);
  }
  else
  {
    if(d->found)
      dt_scanlight_close(d->found);
    else if(!d->dropped)
      _set_problem(d, _describe_failure(d->error, d->found_path));
    dt_free(d->found_path);
  }
  d->dropped = FALSE;
  d->found = NULL;
  d->found_path = NULL;
}

/** The normalization is over: what it set goes into the sliders, and what went wrong into an alert. */
static void _normalization_ended(dt_lib_scanlight_t *d)
{
  dt_scanlight_normalize_result_t r;
  dt_scanlight_normalize_finish(d->normalization, &r);
  d->normalization = NULL;

  if(r.error)
    dt_control_alert(_("Normalization failed"), r.error, r.item);
  else if(!r.cancelled)
  {
    // The light was left off by the last shot: the sliders' callbacks store the levels and light nothing.
    d->mask = LIGHT_OFF;
    if(r.white)
      dt_bauhaus_slider_set(d->level[DT_SCANLIGHT_WHITE], _ev_of_level(r.settings.levels[0]));
    else
      for(int c = 0; c < 3; c++) dt_bauhaus_slider_set(d->level[c], _ev_of_level(r.settings.levels[c]));
    gchar *speed = dt_util_format_exposure(r.settings.seconds);
    if(r.outcome == DT_LIGHT_BALANCE_DONE)
      dt_control_log(r.white ? _("White normalized, at %s") : _("Red, green and blue normalized, at %s"), speed);
    else if(r.outcome == DT_LIGHT_BALANCE_TOO_DARK)
    {
      gchar *item = g_strdup_printf(_("%.1f EV under the target, at %s"), log2(fmax(r.expected, 1e-6)), speed);
      dt_control_alert(_("Normalization incomplete"),
                       _("Even with the LEDs at full power and the camera's longest shutter speed, the spot stays "
                         "darker than aimed at: those are set."),
                       item);
      dt_free(item);
    }
    else
      dt_control_alert(_("Normalization incomplete"),
                       _("The normalization did not settle within the rounds allowed: the last levels and "
                         "shutter speed tried are set."),
                       speed);
    dt_free(speed);
  }
  dt_free(r.item);
}

static gboolean _poll(gpointer user_data)
{
  dt_lib_scanlight_t *d = (dt_lib_scanlight_t *)user_data;

  if(d->connector && g_atomic_int_get(&d->done)) _adopt_connection(d);

  if(d->light)
  {
    dt_scanlight_get_state(d->light, &d->state);
    if(d->state.lost)
      _lost(d);
    else if(d->running >= 0 && !d->state.sequence_running)
    {
      // The Camera module says why the camera did not shoot.
      if(d->state.sequence_failed)
        _interrupted(d, _("The camera did not take or deliver a picture during a capture sequence: the shots "
                          "after it were not taken."));
      // Short of shots, cancelled or failed, the frame is dropped: its shots stay as they are.
      if(d->frame_open) dt_capture_frame_end(d->state.sequence_shots);
      d->frame_open = FALSE;
      // Ended or cancelled, the sequence left its end levels: the buttons now say so.
      d->mask = dt_conf_get_bool("studio_capture/light/scanlight/keep_on") ? _sequences[d->running].keep_on : LIGHT_OFF;
      d->running = -1;
    }
    else if(d->state.has_trim && !d->trim_shown)
      _show_trim(d);
    if(d->normalization && dt_scanlight_normalize_done(d->normalization)) _normalization_ended(d);
  }

  _update_labels(d);
  _update_sensitivity(d);

  if(d->light || d->connector) return G_SOURCE_CONTINUE;
  d->poll = 0;
  return G_SOURCE_REMOVE;
}

static void _start_polling(dt_lib_scanlight_t *d)
{
  if(!d->poll) d->poll = g_timeout_add(LIGHT_POLL_MS, _poll, d);
}

static void _connect_toggled(GtkToggleButton *button, dt_lib_scanlight_t *d)
{
  if(gtk_toggle_button_get_active(button))
  {
    if(d->light || d->connector) return;
    dt_free(d->hint);
    d->hint = g_strdup(dt_conf_get_string_const("studio_capture/light/scanlight/port"));
    _set_problem(d, NULL);
    d->connector = g_thread_new("scanlight connect", _connector, d);
    _start_polling(d);
  }
  else
    _disconnect(d);
  _update_labels(d);
  _update_sensitivity(d);
}

static void _level_changed(GtkWidget *slider, dt_lib_scanlight_t *d)
{
  for(int c = 0; c < 4; c++)
    if(slider == d->level[c]) dt_conf_set_int(_level_keys[c], _level(d, c));
  if(d->mask != LIGHT_OFF) _send_levels(d);
}

static void _mask_clicked(GtkButton *button, dt_lib_scanlight_t *d)
{
  d->mask = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "light-mask"));
  _send_levels(d);
}

static void _load_default_clicked(__attribute__((unused)) GtkButton *button, dt_lib_scanlight_t *d)
{
  // The sliders' own callbacks store the levels and relight what is lit.
  for(int c = 0; c < 3; c++) dt_bauhaus_slider_set(d->level[c], _ev_of_level(d->state.default_rgb[c]));
}

static void _save_default_answered(dt_gui_alert_t *alert, void *data)
{
  dt_lib_scanlight_t *d = (dt_lib_scanlight_t *)data;
  dt_gui_alert_destroy(alert);
  if(IS_NULL_PTR(d->light) || d->running >= 0 || d->normalization) return;

  // The firmware lights what it stores: the web app's "Set as default" does the same.
  uint8_t levels[DT_SCANLIGHT_CHANNELS];
  _levels_of(d, LIGHT_RGB, levels);
  if(dt_scanlight_set_color(d->light, levels, TRUE) == DT_SCANLIGHT_OK)
  {
    d->mask = LIGHT_RGB;
    dt_scanlight_request_settings(d->light);
  }
}

static void _save_default_cancelled(dt_gui_alert_t *alert, __attribute__((unused)) void *data)
{
  dt_gui_alert_destroy(alert);
}

static void _save_default_clicked(__attribute__((unused)) GtkButton *button, dt_lib_scanlight_t *d)
{
  dt_gui_alert_t *alert = dt_gui_alert_new(DT_GUI_ALERT_QUESTION, _("Scanlight"),
                                           _("Store these levels in the light?"));
  dt_gui_alert_add_text(alert, _("The red, green and blue levels will replace those kept in the light's memory, "
                                 "which its button lights when it is used without a computer."));
  dt_gui_alert_add_button(alert, _("Store"), _save_default_answered, d);
  dt_gui_alert_add_button(alert, _("Cancel"), _save_default_cancelled, d);
  dt_gui_alert_set_cancel(alert, _save_default_cancelled, d);
  dt_gui_alert_show(alert);
}

static void _trim_write_clicked(__attribute__((unused)) GtkButton *button, dt_lib_scanlight_t *d)
{
  if(IS_NULL_PTR(d->light)) return;
  int8_t trim[4];
  for(int k = 0; k < 4; k++) trim[k] = (int8_t)CLAMP(dt_bauhaus_slider_get(d->trim[k]), -127.f, 127.f);
  if(dt_scanlight_set_trim(d->light, trim) == DT_SCANLIGHT_OK) dt_scanlight_request_settings(d->light);
}

static void _timing_changed(GtkWidget *slider, const char *key)
{
  dt_conf_set_float(key, dt_bauhaus_slider_get(slider));
}

static void _check_toggled(GtkToggleButton *button, const char *key)
{
  dt_conf_set_bool(key, gtk_toggle_button_get_active(button));
}

/** What a frame whose shots are all in becomes: one raw, in the folder the survey watches, next to the
 * camera's file of its first shot and named after it, so that the survey imports it with the session's
 * styles and Studio Capture shows it. Called on the import's thread: it reads the configuration and
 * queues a job, nothing of the page. */
static void _merge_frame(GList *imgs, const char *first_source)
{
  gchar *folder = g_path_get_dirname(first_source);
  gchar *stem = g_path_get_basename(first_source);
  char *dot = strrchr(stem, '.');
  if(dot) *dot = '\0';
  gchar *name = g_strdup_printf("%s-rgb.dng", stem);
  // A frame shot again under the same name, the camera's counter having gone round, does not
  // replace the raw of the first.
  gchar *path = dt_util_unused_path(folder, name);
  const dt_control_merge_sources_t sources = dt_conf_get_bool("studio_capture/light/scanlight/merge_remove")
                                                 ? DT_MERGE_SOURCES_REMOVE
                                                 : DT_MERGE_SOURCES_KEEP;
  dt_control_merge_rgb_capture(imgs, sources, path);
  dt_free(path);
  dt_free(name);
  dt_free(stem);
  dt_free(folder);
}

static int _ms(GtkWidget *slider)
{
  return (int)(dt_bauhaus_slider_get(slider) * 1000.f + 0.5f);
}

static void _sequence_toggled(GtkToggleButton *button, dt_lib_scanlight_t *d)
{
  if(gtk_toggle_button_get_active(button))
  {
    d->chosen = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "light-sequence"));
    dt_conf_set_int("studio_capture/light/scanlight/sequence", d->chosen);
  }
  _show_chosen(d);
}

static void _run_sequence(dt_lib_scanlight_t *d, const int k)
{
  if(IS_NULL_PTR(d->light) || d->running >= 0 || d->normalization) return;
  const dt_lib_scanlight_sequence_t *s = &_sequences[k];

  uint8_t steps[4][DT_SCANLIGHT_CHANNELS];
  for(int i = 0; i < s->n_steps; i++) _levels_of(d, s->steps[i], steps[i]);
  dt_scanlight_sequence_t sequence = {
    .steps = (const uint8_t(*)[DT_SCANLIGHT_CHANNELS])steps,
    .n_steps = s->n_steps,
    .pre_ms = _ms(d->pre_delay),
    .pulse_ms = _ms(d->pulse),
    .post_ms = _ms(d->post_delay),
    .focus = (dt_scanlight_features(d->state.hw_version) & DT_SCANLIGHT_FEATURE_FOCUS)
             && dt_conf_get_bool("studio_capture/light/scanlight/focus"),
  };
  // A camera Ansel holds is fired over its USB, and each colour waits for its picture: the jack
  // and its half-press are left alone.
  if(dt_camera_trigger_available())
  {
    sequence.fire = dt_camera_trigger_fire;
    sequence.focus = FALSE;
  }
  _levels_of(d, dt_conf_get_bool("studio_capture/light/scanlight/keep_on") ? s->keep_on : LIGHT_OFF, sequence.end);

  // The files the camera writes from now on are this frame's, followed to the library and merged
  // there. The frame opens before the first shot can be fired.
  d->frame_open = sequence.fire && s->merged && dt_conf_get_bool("studio_capture/light/scanlight/merge");
  if(d->frame_open) dt_capture_frame_begin(s->n_steps, s->merged);

  if(dt_scanlight_run_sequence(d->light, &sequence) == DT_SCANLIGHT_OK)
  {
    d->running = k;
    d->state.sequence_shots = 0;
  }
  else if(d->frame_open)
  {
    dt_capture_frame_end(0);
    d->frame_open = FALSE;
  }
  _update_labels(d);
  _update_sensitivity(d);
}

static void _normalize_clicked(GtkButton *button, dt_lib_scanlight_t *d)
{
  if(IS_NULL_PTR(d->light) || d->running >= 0 || d->normalization || !dt_camera_trigger_available()) return;
  const gboolean white = GTK_WIDGET(button) == d->normalize_white;
  uint8_t levels[3];
  for(int c = 0; c < 3; c++) levels[c] = _level(d, white ? DT_SCANLIGHT_WHITE : c);
  d->normalization
      = dt_scanlight_normalize_start(d->light, white, levels, _ms(d->pre_delay), _ms(d->post_delay));
  _update_labels(d);
  _update_sensitivity(d);
}

static void _test_shutter_clicked(__attribute__((unused)) GtkButton *button, dt_lib_scanlight_t *d)
{
  if(d->light) dt_scanlight_shutter_pulse(d->light, _ms(d->pulse));
}

static void _cancel_clicked(__attribute__((unused)) GtkButton *button, dt_lib_scanlight_t *d)
{
  // The normalization stops its shot, sets the shutter speed back, and the poll picks it up.
  if(d->normalization) dt_scanlight_normalize_cancel(d->normalization);
  if(d->light) dt_scanlight_cancel_sequence(d->light);
}

static gboolean _start_cooldown_over(gpointer user_data)
{
  dt_lib_scanlight_t *d = (dt_lib_scanlight_t *)user_data;
  d->start_cooldown = 0;
  _update_sensitivity(d);
  return G_SOURCE_REMOVE;
}

static void _start_clicked(__attribute__((unused)) GtkButton *button, dt_lib_scanlight_t *d)
{
  if(d->running >= 0 || d->normalization)
    _cancel_clicked(NULL, d);
  else
    _run_sequence(d, d->chosen);
  d->start_cooldown = g_timeout_add(LIGHT_START_COOLDOWN_MS, _start_cooldown_over, d);
  _update_sensitivity(d);
}

static GtkWidget *_slider(const char *label, const float min, const float max, const float step,
                          const float value, const int digits)
{
  // No module, as in the other utility modules: a module would make it a processing module's control,
  // with accelerators among the darkroom's and a warning on every change for not committing to history.
  GtkWidget *slider = dt_bauhaus_slider_new_with_range(dt_bauhaus_get_global(), DT_GUI_MODULE(NULL), min, max,
                                                       step, value, digits);
  dt_bauhaus_widget_set_label(slider, label);
  return slider;
}

static GtkWidget *_button(const char *label, const char *tooltip, GCallback callback, dt_lib_scanlight_t *d)
{
  GtkWidget *button = gtk_button_new_with_label(label);
  if(tooltip) gtk_widget_set_tooltip_text(button, tooltip);
  g_signal_connect(G_OBJECT(button), "clicked", callback, d);
  return button;
}

static GtkWidget *_row(void)
{
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING);
  gtk_box_set_homogeneous(GTK_BOX(row), TRUE);
  return row;
}

/** A slider of seconds in @p box, kept in @p key. */
static GtkWidget *_timing(GtkWidget *box, const char *label, const float min, const float max, const float step,
                          const char *tooltip, const char *key)
{
  GtkWidget *slider = _slider(label, min, max, step, dt_conf_get_float(key), 2);
  dt_bauhaus_slider_set_format(slider, _(" s"));
  gtk_widget_set_tooltip_text(slider, tooltip);
  g_signal_connect(G_OBJECT(slider), "value-changed", G_CALLBACK(_timing_changed), (gpointer)key);
  gtk_box_pack_start(GTK_BOX(box), slider, FALSE, FALSE, 0);
  return slider;
}

/** A check box in @p box, kept in @p key. */
static GtkWidget *_check(GtkWidget *box, const char *label, const char *tooltip, const char *key)
{
  GtkWidget *check = gtk_check_button_new_with_label(label);
  gtk_widget_set_tooltip_text(check, tooltip);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(check), dt_conf_get_bool(key));
  g_signal_connect(G_OBJECT(check), "toggled", G_CALLBACK(_check_toggled), (gpointer)key);
  gtk_box_pack_start(GTK_BOX(box), check, FALSE, FALSE, 0);
  return check;
}

/** A label shown only while it has something to say. */
static GtkWidget *_message_label(void)
{
  GtkWidget *label = dt_ui_wrapping_label_new(NULL);
  gtk_widget_set_no_show_all(label, TRUE);
  return label;
}

static void *_gui_init(GtkWidget *page)
{
  dt_lib_scanlight_t *d = (dt_lib_scanlight_t *)g_malloc0(sizeof(dt_lib_scanlight_t));
  d->running = -1;
  _reset_state(d);
  dt_capture_frame_set_merge_handler(_merge_frame);

  /* The connection: what the light is, its supply, and the button. */
  GtkWidget *connection = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, DT_GUI_BOX_SPACING);
  d->status = dt_ui_wrapping_label_new(_("Not connected"));
  gtk_box_pack_start(GTK_BOX(connection), d->status, TRUE, TRUE, 0);
  d->connect = gtk_toggle_button_new_with_label(_("Connect"));
  gtk_widget_set_valign(d->connect, GTK_ALIGN_START);
  gtk_widget_set_tooltip_text(d->connect, _("Find the scanning light among the serial ports and take hold of it. "
                                            "Its web app must be disconnected first: one program at a time."));
  g_signal_connect(G_OBJECT(d->connect), "toggled", G_CALLBACK(_connect_toggled), d);
  gtk_box_pack_end(GTK_BOX(connection), d->connect, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(page), connection, FALSE, FALSE, 0);

  d->telemetry = _message_label();
  gtk_box_pack_start(GTK_BOX(page), d->telemetry, FALSE, FALSE, 0);
  d->warning = _message_label();
  gtk_box_pack_start(GTK_BOX(page), d->warning, FALSE, FALSE, 0);

  d->controls = gtk_box_new(GTK_ORIENTATION_VERTICAL, DT_GUI_BOX_SPACING);
  gtk_box_pack_start(GTK_BOX(page), d->controls, FALSE, FALSE, 0);

  GtkNotebook *notebook = dt_ui_notebook_new();
  gtk_box_pack_start(GTK_BOX(d->controls), GTK_WIDGET(notebook), FALSE, FALSE, 0);
  GtkWidget *control = dt_ui_notebook_page(notebook, _("Control"), _("The LEDs by hand, and their normalization"));
  d->capture = dt_ui_notebook_page(notebook, _("Capture"), _("The shots of a frame, one per colour"));

  /* By hand: the levels, then what to light. */
  const char *const level_labels[4] = { _("Red"), _("Green"), _("Blue"), _("White") };
  const float stops[4][3] = { { 1.f, 0.f, 0.f }, { 0.f, 1.f, 0.f }, { 0.f, 0.f, 1.f }, { 1.f, 1.f, 1.f } };
  for(int c = 0; c < 4; c++)
  {
    d->level[c] = _slider(level_labels[c], LIGHT_MIN_EV, 0.f, 0.01f,
                          _ev_of_level(CLAMP(dt_conf_get_int(_level_keys[c]), 0, 255)), 2);
    dt_bauhaus_slider_set_format(d->level[c], _(" EV"));
    dt_bauhaus_slider_set_stop(d->level[c], 0.f, 0.f, 0.f, 0.f);
    dt_bauhaus_slider_set_stop(d->level[c], 1.f, stops[c][0], stops[c][1], stops[c][2]);
    gtk_widget_set_tooltip_text(d->level[c], _("How far below full power the buttons below light this channel. "
                                               "Each EV halves the channel's level, its light by a little less; the "
                                               "lowest levels move by whole steps of the light's 255."));
    g_signal_connect(G_OBJECT(d->level[c]), "value-changed", G_CALLBACK(_level_changed), d);
    gtk_box_pack_start(GTK_BOX(control), d->level[c], FALSE, FALSE, 0);
  }

  const struct
  {
    dt_lib_scanlight_mask_t mask;
    const char *label;
    const char *tooltip;
  } mask_buttons[LIGHT_MASKS] = {
    { LIGHT_OFF, _("Off"), NULL },
    { LIGHT_RGB, _("RGB"), _("Red, green and blue together, at their levels") },
    { LIGHT_WHITE, _("White"), _("The white LEDs alone, at their level") },
    { LIGHT_RED, _("R"), NULL },
    { LIGHT_GREEN, _("G"), NULL },
    { LIGHT_BLUE, _("B"), NULL },
    { LIGHT_IR, _("IR"), _("The infrared LEDs, always at full power") },
  };
  gtk_box_pack_start(GTK_BOX(control), dt_ui_section_label_new(_("LEDs switches")), FALSE, FALSE, 0);
  GtkWidget *mask_rows[2] = { _row(), _row() };
  for(int k = 0; k < LIGHT_MASKS; k++)
  {
    d->mask_button[k] = _button(mask_buttons[k].label, mask_buttons[k].tooltip, G_CALLBACK(_mask_clicked), d);
    g_object_set_data(G_OBJECT(d->mask_button[k]), "light-mask", GINT_TO_POINTER(mask_buttons[k].mask));
    gtk_box_pack_start(GTK_BOX(mask_rows[k < LIGHT_RED ? 0 : 1]), d->mask_button[k], TRUE, TRUE, 0);
  }
  gtk_box_pack_start(GTK_BOX(control), mask_rows[0], FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(control), mask_rows[1], FALSE, FALSE, 0);

  GtkWidget *default_row = _row();
  d->load_default = _button(_("Load the light's default"),
                            _("Set red, green and blue to the levels kept in the light's memory"),
                            G_CALLBACK(_load_default_clicked), d);
  d->save_default = _button(_("Store as default"),
                            _("Keep red, green and blue in the light's memory, for its button to light them "
                              "when it is used without a computer"),
                            G_CALLBACK(_save_default_clicked), d);
  gtk_box_pack_start(GTK_BOX(default_row), d->load_default, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(default_row), d->save_default, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(control), default_row, FALSE, FALSE, 0);

  /* The trim of the two halves of the panel: written to the light's flash, so only on request. */
  dt_gui_new_collapsible_section(&d->trim_section, "plugins/studio_capture/light/scanlight/expand_trim",
                                 _("Brightness trimming"), GTK_BOX(control), GTK_PACK_START);
  gtk_widget_set_tooltip_text(d->trim_section.expander,
                              _("Balance the two halves of the panel, if a line shows down its middle. "
                                "Positive values brighten the second half."));
  for(int k = 0; k < 4; k++)
  {
    d->trim[k] = _slider(level_labels[k], -127.f, 127.f, 1.f, 0.f, 0);
    gtk_box_pack_start(d->trim_section.container, d->trim[k], FALSE, FALSE, 0);
  }
  d->trim_write = _button(_("Write to the light"), _("Store this trim in the light's memory"),
                          G_CALLBACK(_trim_write_clicked), d);
  gtk_box_pack_start(d->trim_section.container, d->trim_write, FALSE, FALSE, 0);

  /* The normalization, above the trim: its buttons and a cancel of their own. */
  GtkWidget *normalize_row = _row();
  d->normalize = _button(_("Normalize RGB"),
                         _("Make red, green and blue give the same signal on the camera's focus point, a third to two "
                           "thirds of a stop under white: one shot of each colour, measured and not imported, then "
                           "again until they match. The weakest colour stays at full power, the others are lowered, "
                           "and the camera's shutter speed is set. Needs the Camera module, the focus point set in "
                           "its live view, and the camera in manual exposure, shooting raw."),
                         G_CALLBACK(_normalize_clicked), d);
  d->normalize_white = _button(_("Normalize white"),
                               _("Set the camera's shutter speed for the white light on the camera's focus point, the "
                                 "brightest colour of the sensor a third to two thirds of a stop under white, with the "
                                 "white LEDs at full power. Needs what Normalize RGB needs."),
                               G_CALLBACK(_normalize_clicked), d);
  gtk_box_pack_start(GTK_BOX(control), dt_ui_section_label_new(_("Autotuning")), FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(normalize_row), d->normalize, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(normalize_row), d->normalize_white, TRUE, TRUE, 0);
  gtk_box_pack_start(GTK_BOX(control), normalize_row, FALSE, FALSE, 0);

  d->cancel_control = _button(_("Cancel"), _("Stop the normalization before its next shot"),
                              G_CALLBACK(_cancel_clicked), d);
  gtk_box_pack_start(GTK_BOX(control), d->cancel_control, FALSE, FALSE, 0);
  gtk_box_reorder_child(GTK_BOX(control), d->trim_section.expander, -1);

  /* The capture: the shutter's timing, then the sequences. */
  d->pre_delay = _timing(d->capture, _("Before the shot"), 0.01f, 1.f, 0.01f,
                         _("From lighting a colour to firing the camera, for the LEDs to settle"),
                         "studio_capture/light/scanlight/pre_delay");
  d->pulse = _timing(d->capture, _("Shutter pulse"), 0.01f, 0.5f, 0.01f, _("How long the shutter release is held"),
                     "studio_capture/light/scanlight/pulse");
  d->post_delay = _timing(d->capture, _("After the shot"), 0.1f, 12.75f, 0.05f,
                          _("From the end of the pulse to the next colour, for the camera to take the picture and "
                            "save it"),
                          "studio_capture/light/scanlight/post_delay");

  gtk_box_pack_start(GTK_BOX(d->capture), dt_ui_section_label_new(_("Sequences")), FALSE, FALSE, 0);

  d->keep_on = _check(d->capture, _("Keep the light on"),
                      _("Light RGB, or white after W, IR, once a sequence ends, instead of switching the LEDs off"),
                      "studio_capture/light/scanlight/keep_on");
  d->focus = _check(d->capture, _("Send the focus signal"),
                    _("Hold the shutter release half-pressed while the LEDs are on. Some cameras, Nikon above all, "
                      "need it to fire; a few others focus with it, even in manual focus."),
                    "studio_capture/light/scanlight/focus");
  d->merge = _check(d->capture, _("Merge the colours into one raw"),
                    _("Once the red, green and blue shots of a frame are imported, merge them into one raw, which is "
                      "imported in turn with the session's styles. Needs the Camera module, which says which files "
                      "each shot made."),
                    "studio_capture/light/scanlight/merge");
  // Connected after _check()'s handler, which stores the setting this reads.
  g_signal_connect_swapped(G_OBJECT(d->merge), "toggled", G_CALLBACK(_update_labels), d);
  d->merge_remove = _check(d->capture, _("Remove the shots once merged"),
                           _("Remove the red, green and blue shots of a merged frame from the library. Their files "
                             "stay on disk."),
                           "studio_capture/light/scanlight/merge_remove");

  // The sequence Start runs, one button a sequence, the chosen one kept active.
  d->chosen = CLAMP(dt_conf_get_int("studio_capture/light/scanlight/sequence"), 0, LIGHT_SEQUENCES - 1);
  GtkWidget *sequence_rows[2] = { _row(), _row() };
  for(int k = 0; k < LIGHT_SEQUENCES; k++)
  {
    d->sequence_button[k] = gtk_toggle_button_new_with_label(_(_sequences[k].label));
    gtk_widget_set_tooltip_text(d->sequence_button[k], _("The sequence Start runs: it lights each colour in turn and "
                                                         "fires the camera once for each"));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(d->sequence_button[k]), k == d->chosen);
    g_object_set_data(G_OBJECT(d->sequence_button[k]), "light-sequence", GINT_TO_POINTER(k));
    g_signal_connect(G_OBJECT(d->sequence_button[k]), "toggled", G_CALLBACK(_sequence_toggled), d);
    gtk_box_pack_start(GTK_BOX(sequence_rows[k / 2]), d->sequence_button[k], TRUE, TRUE, 0);
  }
  gtk_box_pack_start(GTK_BOX(d->capture), sequence_rows[0], FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(d->capture), sequence_rows[1], FALSE, FALSE, 0);

  d->test_shutter = _button(_("Test the light's shutter cable"),
                            _("Fire the camera once through the cable from the light's shutter jack, without "
                              "changing the light"),
                            G_CALLBACK(_test_shutter_clicked), d);
  gtk_box_pack_start(GTK_BOX(d->capture), d->test_shutter, FALSE, FALSE, 0);

  // At the bottom, on a row of its own under a section's rule with no title: Start, which turns
  // into Cancel while a sequence runs.
  gtk_box_pack_start(GTK_BOX(d->capture), dt_ui_section_label_new(""), FALSE, FALSE, 0);
  // Over Start, where it is read before a run: what fires the camera, the light's jack or USB.
  d->fired_by = dt_ui_wrapping_label_new(NULL);
  gtk_box_pack_start(GTK_BOX(d->capture), d->fired_by, FALSE, FALSE, 0);
  d->start = _button(_("Start"), NULL, G_CALLBACK(_start_clicked), d);
  gtk_box_pack_start(GTK_BOX(d->capture), d->start, FALSE, FALSE, 0);

  // Under the tabs: the progress of a sequence or of a normalization, whichever tab is up.
  d->progress = _message_label();
  gtk_box_pack_start(GTK_BOX(d->controls), d->progress, FALSE, FALSE, 0);

  _feature_widget(d->level[DT_SCANLIGHT_WHITE]);
  _feature_widget(d->mask_button[LIGHT_WHITE]);
  _feature_widget(d->mask_button[LIGHT_IR]);
  _feature_widget(d->normalize_white);
  _feature_widget(d->trim_section.expander);
  _feature_widget(d->capture);
  _feature_widget(d->focus);
  for(int k = 0; k < LIGHT_SEQUENCES; k++) _feature_widget(d->sequence_button[k]);

  _update_labels(d);
  _update_sensitivity(d);
  return d;
}

static void _view_enter(void *data)
{
  dt_lib_scanlight_t *d = (dt_lib_scanlight_t *)data;
  _update_labels(d);
  _update_sensitivity(d);
}

static void _release(void *data)
{
  dt_lib_scanlight_t *d = (dt_lib_scanlight_t *)data;
  // A search in progress is not waited for, which takes up to 1.5 s a port: the poll that picks up
  // its result closes the light it found.
  if(d->connector) d->dropped = TRUE;
  _disconnect(d);
  _set_problem(d, NULL);
  _update_labels(d);
  _update_sensitivity(d);
}

static void _gui_cleanup(void *data)
{
  dt_lib_scanlight_t *d = (dt_lib_scanlight_t *)data;
  // Frames still waiting for their imports are not merged once the page is gone.
  dt_capture_frame_set_merge_handler(NULL);
  if(d->poll) g_source_remove(d->poll);
  if(d->start_cooldown) g_source_remove(d->start_cooldown);
  if(d->connector)
  {
    g_thread_join(d->connector);
    if(d->found) dt_scanlight_close(d->found);
    dt_free(d->found_path);
  }
  _disconnect(d);
  dt_free(d->path);
  dt_free(d->problem);
  dt_free(d->hint);
  dt_free(d);
}

static void *_get_params(__attribute__((unused)) void *data, int *size)
{
  dt_lib_scanlight_params_t *params = g_malloc0(sizeof(dt_lib_scanlight_params_t));
  for(int c = 0; c < 4; c++) params->levels[c] = dt_conf_get_int(_level_keys[c]);
  *size = sizeof(dt_lib_scanlight_params_t);
  return params;
}

static int _set_params(void *data, const void *params, int size)
{
  if(size != (int)sizeof(dt_lib_scanlight_params_t)) return 1;
  const dt_lib_scanlight_t *d = (const dt_lib_scanlight_t *)data;
  dt_lib_scanlight_params_t p;
  memcpy(&p, params, sizeof(p));
  // The sliders' own callbacks store the levels and relight what is lit.
  for(int c = 0; c < 4; c++) dt_bauhaus_slider_set(d->level[c], _ev_of_level(CLAMP(p.levels[c], 0, 255)));
  return 0;
}

const dt_lib_light_device_t dt_lib_light_scanlight = {
  .name = "scanlight",
  .label = N_("Scanlight (jackw01)"),
  .gui_init = _gui_init,
  .view_enter = _view_enter,
  .release = _release,
  .gui_cleanup = _gui_cleanup,
  .get_params = _get_params,
  .set_params = _set_params,
};

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

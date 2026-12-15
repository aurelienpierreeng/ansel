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

    You should have received a copy of the GNU General Public License
    along with Ansel.  If not, see <http://www.gnu.org/licenses/>.
*/

/* Written from libgphoto2's own headers and documentation: one thread owns the Camera, waits for its
   events between commands, and copies every file it adds. See common/gphoto.h. */

#include "common/gphoto.h"
#include "common/camera_trigger.h"
#include "common/capture_frame.h"
#include "common/logging.h"
#include "common/utility.h"
#include "system/macros.h"
#include "system/mem_alloc.h"

#include <glib/gi18n.h>
#include <glib/gstdio.h>
#include <gphoto2/gphoto2-abilities-list.h>
#include <gphoto2/gphoto2-camera.h>
#include <gphoto2/gphoto2-context.h>
#include <gphoto2/gphoto2-file.h>
#include <gphoto2/gphoto2-list.h>
#include <gphoto2/gphoto2-port-info-list.h>
#include <gphoto2/gphoto2-port-result.h>
#include <gphoto2/gphoto2-result.h>
#include <gphoto2/gphoto2-widget.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

// How long the thread waits for an event before it looks at its commands again.
#define EVENT_WAIT_MS 100
// Failures of the event wait in a row taken as the camera gone; one alone can be a hiccup.
#define LOST_AFTER_ERRORS 3
// A capture not answered by then is given up: long enough for a 30 s exposure and its saving.
#define CAPTURE_TIMEOUT_US (60 * G_USEC_PER_SEC)
// The battery is read again this often; other settings when the camera says one changed.
#define BATTERY_EVERY_US (30 * G_USEC_PER_SEC)
// At most 25 live view frames a second: the camera's USB serves the events and the shots too.
#define PREVIEW_EVERY_US (G_USEC_PER_SEC / 25)
// Live view stops, and says why, after this many frames in a row fail.
#define PREVIEW_MAX_ERRORS 5
// How long a shutter speed set for a light's normalization is waited for: queued, set, then read back
// at the next quiet moment of the camera.
#define SHUTTER_SET_TIMEOUT_US (5 * G_USEC_PER_SEC)
// How far apart two speeds may be and still be taken as one, as a natural log of their ratio: half
// of a third of a stop, the step of most cameras (1.26 times).
#define SIXTH_OF_A_STOP (log(1.26) / 2.)

// The lens's motor steps of the small and the large drive steps, when the driver takes a number of
// steps (Nikon's). Not measured: the Z6's lens could not be driven, and a step's size is each lens's.
#define FOCUS_STEPS_FINE 50
#define FOCUS_STEPS_COARSE 500

/** An entry of the driver's configuration: its name, and for a PTP property ptp2 knows only by its
 * number, the label ptp2 gives it. The same number may be another setting on another maker's camera;
 * ptp2 labels it from the camera's own maker's table, so the label says which setting it is. */
typedef struct _entry_t
{
  const char *name;
  const char *label;  // NULL: any
} _entry_t;

// The entries each setting may be, the first found is used: ptp2 calls the aperture "f-number" on
// Nikon and Sony, "aperture" on Canon.
static const _entry_t _setting_entries[DT_GPHOTO_SETTINGS][4] = {
  [DT_GPHOTO_ISO] = { { "iso" } },
  // On Nikon, "shutterspeed" is in seconds rounded to 4 decimals, where 1/6400 and 1/5000 are both
  // 0.0002s and one is lost; "shutterspeed2" names the speeds exactly, as fractions.
  [DT_GPHOTO_SHUTTER] = { { "shutterspeed2" }, { "shutterspeed" } },
  [DT_GPHOTO_APERTURE] = { { "f-number" }, { "aperture" } },
  // Nikon's "silent photography", PTP property 0xd1ad, with the choices 0 and 1. On the Z6, turning it
  // on in the camera's menu moved it from 0 to 1 (2026-12-15).
  [DT_GPHOTO_SILENT] = { { "d1ad", "LiveViewPhotography" } },
  [DT_GPHOTO_TARGET] = { { "capturetarget" } },
  // "focusarea" is Sony's, "afmethod" Canon's.
  [DT_GPHOTO_FOCUS_AREA] = { { "focusmetermode" }, { "focusarea" }, { "afmethod" } },
  [DT_GPHOTO_QUALITY] = { { "imagequality" }, { "imageformat" } },
  [DT_GPHOTO_RAW_COMPRESSION] = { { "rawcompression" } },
  // Nikon's PTP property 0xd149, with the choices 0 and 1. On the Z6, 1 gave 14-bit NEFs (exiftool's
  // BitsPerSample, 2026-12-14): 0 is 12 bits.
  [DT_GPHOTO_RAW_BITS] = { { "d149", "Raw Bit Mode" } },
  [DT_GPHOTO_RAW_SIZE] = { { "rawimagesize" } },
  [DT_GPHOTO_JPEG_SIZE] = { { "imagesize" } },
  [DT_GPHOTO_COLOR_SPACE] = { { "colorspace" } },
  // Nikon's. Olympus's "liveviewzoom" (3x to 14x) has no choice for the whole frame, and Canon's
  // "eoszoom" is a text whose values ptp2 does not list: neither was tried.
  [DT_GPHOTO_LIVEVIEW_ZOOM] = { { "liveviewzoomarea" } },
};

typedef enum _command_type_t
{
  COMMAND_CAPTURE,
  COMMAND_SET,
  COMMAND_FOCUS_POINT,
  COMMAND_AUTOFOCUS,
  COMMAND_FOCUS_DRIVE
} _command_type_t;

typedef struct _command_t
{
  _command_type_t type;
  dt_gphoto_setting_t setting;
  char *value;
  double x;  // COMMAND_FOCUS_POINT's, and COMMAND_FOCUS_DRIVE's step: see dt_gphoto_drive_focus()
  double y;
} _command_t;

typedef struct _setting_t
{
  char *name;  // the driver's name for it, NULL when the camera has none
  char *value;
  char **choices;
  gboolean readonly;
} _setting_t;

typedef struct _failure_t
{
  dt_gphoto_failure_t kind;
  char *item;
} _failure_t;

struct dt_gphoto_t
{
  GThread *thread;
  GAsyncQueue *commands;
  gint quit;

  // The camera's thread only.
  GPContext *context;
  Camera *camera;
  GPPortInfoList *ports;  // kept while the camera is open: its port info comes from it
  char *model_hint;
  gint64 capture_deadline;
  gboolean settings_dirty;
  gboolean liveview_on;     // frames were asked of the camera, so its live view is to be turned off
  gint64 preview_last;      // when the last frame was asked for
  int preview_errors;       // frames that failed in a row
  // How the focus point is told, found once the camera is open: the entry, the size of the area its
  // coordinates span, and what separates them. NULL entry when the camera has none known.
  const char *focus_entry;
  int focus_width;
  int focus_height;
  char focus_separator;
  // The lens drive's choices when the driver lists them (Canon, Olympus, Panasonic), NULL when it takes
  // a number of steps (Nikon) or has no drive.
  char **drive_choices;

  // Shared, under lock.
  GMutex lock;
  GCond changed;        // a shot copied, a failure, the status or a setting changed, or closing
  int failures_queued;  // ever: a waiting shot sees one more as its failure
  dt_gphoto_state_t state;
  _setting_t settings[DT_GPHOTO_SETTINGS];
  GQueue failures;
  char *destination;
  char *redirect;       // where the files go instead, untold to the library, while a light calibrates
  gboolean delete_after;
  gboolean liveview_wanted;
  GBytes *preview;
};

static void _setting_clear(_setting_t *s)
{
  dt_free(s->name);
  dt_free(s->value);
  g_strfreev(s->choices);
  s->choices = NULL;
  s->readonly = FALSE;
}

static void _command_free(gpointer data)
{
  _command_t *command = (_command_t *)data;
  dt_free(command->value);
  dt_free(command);
}

static void _failure_free(gpointer data)
{
  _failure_t *failure = (_failure_t *)data;
  dt_free(failure->item);
  dt_free(failure);
}

static void _set_message(dt_gphoto_t *cam, const char *text)
{
  g_mutex_lock(&cam->lock);
  g_strlcpy(cam->state.message, text ? text : "", sizeof(cam->state.message));
  g_mutex_unlock(&cam->lock);
}

/** libgphoto2 explains its failures through the context, in its own words: kept for the GUI. */
static void _context_error(__attribute__((unused)) GPContext *context, const char *text, void *data)
{
  dt_print(DT_DEBUG_CAMCTL, "[gphoto] %s\n", text);
  _set_message((dt_gphoto_t *)data, text);
}

/** Lets a driver that asks stop a long transfer when the camera is being closed. */
static GPContextFeedback _context_cancel(__attribute__((unused)) GPContext *context, void *data)
{
  return g_atomic_int_get(&((dt_gphoto_t *)data)->quit) ? GP_CONTEXT_FEEDBACK_CANCEL : GP_CONTEXT_FEEDBACK_OK;
}

static void _fail(dt_gphoto_t *cam, const dt_gphoto_failure_t kind, const char *name, const char *reason)
{
  _failure_t *failure = g_malloc0(sizeof(_failure_t));
  failure->kind = kind;
  failure->item = g_strdup_printf("%s: %s", name, reason);
  dt_print(DT_DEBUG_CAMCTL, "[gphoto] %s\n", failure->item);
  g_mutex_lock(&cam->lock);
  g_queue_push_tail(&cam->failures, failure);
  cam->failures_queued++;
  g_cond_broadcast(&cam->changed);
  g_mutex_unlock(&cam->lock);
}

/** The libgphoto2 error the context last explained, else the code's generic text. */
static char *_reason(dt_gphoto_t *cam, const int result)
{
  g_mutex_lock(&cam->lock);
  char *reason = g_strdup(cam->state.message[0] ? cam->state.message : gp_result_as_string(result));
  g_mutex_unlock(&cam->lock);
  return reason;
}

// The speeds cameras offer below a second, as 1/N: third stops, then the half stops not among them.
static const double _nominal_speeds[] = {
  8000, 6400, 5000, 4000, 3200, 2500, 2000, 1600, 1250, 1000, 800, 640, 500, 400, 320, 250, 200, 160, 125, 100,
  80, 60, 50, 40, 30, 25, 20, 15, 13, 10, 8, 6, 5, 4, 3, 2.5, 2, 1.6, 1.3,
  6000, 3000, 1500, 750, 350, 180, 90, 45, 1.5,
};

/** @return the seconds @p value names, or 0 when it names none. */
static double _shutter_seconds(const char *value)
{
  // A driver formats its seconds with the locale's decimal separator.
  gchar *text = g_strdelimit(g_strdup(value), ",", '.');
  char *end = NULL;
  double seconds = g_ascii_strtod(text, &end);
  if(end != text && *end == '/')
  {
    const char *start = end + 1;
    const double denominator = g_ascii_strtod(start, &end);
    seconds = end != start && denominator > 0. ? seconds / denominator : 0.;
  }
  else if(end == text)
    seconds = 0.;
  while(*end == ' ') end++;
  if(*end == 's' || *end == '"') end++;
  if(*end) seconds = 0.;
  dt_free(text);
  return seconds > 0. && isfinite(seconds) ? seconds : 0.;
}

char *dt_gphoto_shutter_label(const char *value)
{
  if(IS_NULL_PTR(value)) return NULL;
  const double seconds = _shutter_seconds(value);
  if(seconds <= 0.) return g_strdup(value);

  // 13/10 is 1.3 s, and 1.0000s is 1 s: a tenth is all a speed from a second shows.
  if(seconds >= 0.9999)
  {
    const double tenths = round(seconds * 10.);
    return fmod(tenths, 10.) == 0. ? g_strdup_printf(_("%.0f s"), tenths / 10.)
                                   : g_strdup_printf(_("%.1f s"), tenths / 10.);
  }

  // The nearest nominal speed the value can be: one that rounds to it at 4 decimals, or one within a
  // sixth of a stop. Further away, it is a speed of its own.
  double inverse = 1. / seconds;
  double best = 0.;
  for(size_t k = 0; k < G_N_ELEMENTS(_nominal_speeds); k++)
  {
    const double nominal = _nominal_speeds[k];
    const gboolean rounds_to_it = fabs(1. / nominal - seconds) <= 0.00005 + 1e-9;
    const gboolean near = fabs(log(nominal / inverse)) < SIXTH_OF_A_STOP;
    if((rounds_to_it || near) && (best == 0. || fabs(log(nominal / inverse)) < fabs(log(best / inverse))))
      best = nominal;
  }
  if(best > 0.) inverse = best;
  const double rounded = round(inverse * 10.) / 10.;
  return fmod(rounded, 1.) == 0. ? g_strdup_printf(_("1/%.0f s"), rounded) : g_strdup_printf(_("1/%.1f s"), rounded);
}

char *dt_gphoto_choice_label(const dt_gphoto_setting_t setting, const char *value)
{
  if(IS_NULL_PTR(value)) return NULL;
  if(setting == DT_GPHOTO_SHUTTER) return dt_gphoto_shutter_label(value);
  if(setting == DT_GPHOTO_RAW_BITS && !g_strcmp0(value, "0")) return g_strdup(_("12 bits"));
  if(setting == DT_GPHOTO_RAW_BITS && !g_strcmp0(value, "1")) return g_strdup(_("14 bits"));
  return g_strdup(value);
}

void dt_gphoto_quality_files(const char *quality, gboolean *raw, gboolean *processed)
{
  if(IS_NULL_PTR(quality))
  {
    *raw = TRUE;
    *processed = TRUE;
    return;
  }
  gchar *lower = g_ascii_strdown(quality, -1);
  *raw = strstr(lower, "raw") || strstr(lower, "nef");
  *processed = !*raw || strchr(lower, '+') || strchr(lower, '&');
  dt_free(lower);
}

/** Copy a file of the camera into the destination folder. It is read whole into memory, a raw file
 * at most, then written under a temporary name that no import takes for an image, and renamed:
 * the import never sees half a file. */
static void _download(dt_gphoto_t *cam, const char *camera_folder, const char *name)
{
  g_mutex_lock(&cam->lock);
  const gboolean redirected = !IS_NULL_PTR(cam->redirect);
  char *folder = g_strdup(redirected ? cam->redirect : cam->destination);
  const gboolean delete_after = cam->delete_after;
  g_mutex_unlock(&cam->lock);

  if(IS_NULL_PTR(folder) || !folder[0])
  {
    _fail(cam, DT_GPHOTO_FAILURE_DOWNLOAD, name, _("no import folder is set"));
    dt_free(folder);
    return;
  }

  CameraFile *file = NULL;
  gp_file_new(&file);
  _set_message(cam, NULL);
  int result = gp_camera_file_get(cam->camera, camera_folder, name, GP_FILE_TYPE_NORMAL, file, cam->context);
  const char *data = NULL;
  unsigned long int size = 0;
  if(result >= GP_OK) result = gp_file_get_data_and_size(file, &data, &size);
  if(result < GP_OK)
  {
    char *reason = _reason(cam, result);
    _fail(cam, DT_GPHOTO_FAILURE_DOWNLOAD, name, reason);
    dt_free(reason);
    gp_file_unref(file);
    dt_free(folder);
    return;
  }

  // Never over a file already there: a new card restarts the camera's numbering, so its names come back.
  char *path = dt_util_unused_path(folder, name);
  GError *error = NULL;
  // g_file_set_contents() writes `path.XXXXXX` then renames it over `path`: atomic, and the
  // temporary extension is no image's.
  if(!g_file_set_contents(path, data, (gssize)size, &error))
  {
    _fail(cam, DT_GPHOTO_FAILURE_DOWNLOAD, name, error->message);
    g_clear_error(&error);
  }
  else
  {
    // A shot of a light's sequence: its frame follows the file to the library. Told before the
    // count below, which a sequence waits on to go on. A redirected file never reaches the library.
    if(!redirected) dt_capture_frame_file(path);
    char *written = g_path_get_basename(path);
    g_mutex_lock(&cam->lock);
    cam->state.downloaded++;
    g_strlcpy(cam->state.last_file, written, sizeof(cam->state.last_file));
    g_cond_broadcast(&cam->changed);
    g_mutex_unlock(&cam->lock);
    dt_print(DT_DEBUG_CAMCTL, "[gphoto] %s%s%s -> %s, %lu bytes\n", camera_folder,
             g_str_has_suffix(camera_folder, "/") ? "" : "/", name, path, size);
    dt_free(written);
    if(delete_after)
    {
      // Logged, not raised: the copy is in, and whether a shot kept in the camera's internal memory
      // can be deleted, or is already gone once read, has not been measured.
      const int deleted = gp_camera_file_delete(cam->camera, camera_folder, name, cam->context);
      dt_print(DT_DEBUG_CAMCTL, "[gphoto] %s%s%s deleted from the camera: %s\n", camera_folder,
               g_str_has_suffix(camera_folder, "/") ? "" : "/", name,
               deleted >= GP_OK ? "yes" : gp_result_as_string(deleted));
    }
  }
  gp_file_unref(file);
  dt_free(path);
  dt_free(folder);
}

/** Read one configuration entry: a choice among values, or a text when @p text is allowed.
 * @return FALSE when the camera has no such entry, or it is of another kind or under another label. */
static gboolean _read_entry(dt_gphoto_t *cam, const _entry_t *entry, const gboolean text, char **value,
                            char ***choices, gboolean *readonly)
{
  CameraWidget *widget = NULL;
  if(gp_camera_get_single_config(cam->camera, entry->name, &widget, cam->context) < GP_OK) return FALSE;

  CameraWidgetType type = GP_WIDGET_WINDOW;
  gp_widget_get_type(widget, &type);
  const char *label = NULL;
  gp_widget_get_label(widget, &label);
  const gboolean choice = (type == GP_WIDGET_RADIO || type == GP_WIDGET_MENU);
  const gboolean ok = (choice || (text && type == GP_WIDGET_TEXT))
                      && (IS_NULL_PTR(entry->label) || !g_strcmp0(label, entry->label));
  if(ok)
  {
    const char *current = NULL;
    gp_widget_get_value(widget, &current);
    *value = g_strdup(current);
  }
  if(ok && choices)
  {
    const int n = choice ? MAX(gp_widget_count_choices(widget), 0) : 0;
    char **list = g_new0(char *, n + 1);
    int kept = 0;
    for(int k = 0; k < n; k++)
    {
      const char *option = NULL;
      if(gp_widget_get_choice(widget, k, &option) >= GP_OK && option) list[kept++] = g_strdup(option);
    }
    *choices = list;
  }
  if(ok && readonly)
  {
    int locked = 0;
    gp_widget_get_readonly(widget, &locked);
    *readonly = locked != 0;
  }
  gp_widget_free(widget);
  return ok;
}

/** Set the configuration entry @p name to @p value, given as text: a toggle takes it as an int, a
 * range as a float, a choice or a text as it is. Each driver gives an entry the type it wants, and
 * one name may be a range on one maker's camera and a list on another's (the lens drive).
 * @return libgphoto2's result. */
static int _write_entry(dt_gphoto_t *cam, const char *name, const char *value)
{
  CameraWidget *widget = NULL;
  int result = gp_camera_get_single_config(cam->camera, name, &widget, cam->context);
  CameraWidgetType type = GP_WIDGET_TEXT;
  if(result >= GP_OK) gp_widget_get_type(widget, &type);
  const int toggle = atoi(value);
  const float range = (float)g_ascii_strtod(value, NULL);
  const void *typed = type == GP_WIDGET_TOGGLE  ? (const void *)&toggle
                      : type == GP_WIDGET_RANGE ? (const void *)&range
                                                : (const void *)value;
  if(result >= GP_OK) result = gp_widget_set_value(widget, typed);
  if(result >= GP_OK) result = gp_camera_set_single_config(cam->camera, name, widget, cam->context);
  if(widget) gp_widget_free(widget);
  return result;
}

/** The share of the frame's width a zoom @p value shows: Nikon's names the width shown in the
 * sensor's pixels, and the focus point's coordinates span the sensor. 0 when not known. */
static double _zoom_width(const char *value, const int sensor_width)
{
  char *end = NULL;
  const double area = value ? g_ascii_strtod(value, &end) : -1.;
  if(IS_NULL_PTR(end) || end == value || *end != '\0' || area < 0.) return 0.;
  if(area == 0.) return 1.;
  return sensor_width > 0 ? MIN(area / sensor_width, 1.) : 0.;
}

char *dt_gphoto_zoom_next(const char *const *choices, const char *value, const int direction)
{
  if(IS_NULL_PTR(choices) || IS_NULL_PTR(value)) return NULL;
  // Each choice's place from the whole frame in: 0 first, then the widest area to the narrowest. A
  // choice that is no number leaves the order unknown. Further out is the same search on the negated
  // areas.
  const int n = (int)g_strv_length((gchar **)choices);
  double *area = g_new(double, n);
  gboolean known = TRUE;
  int current = -1;
  for(int k = 0; k < n && known; k++)
  {
    char *end = NULL;
    area[k] = g_ascii_strtod(choices[k], &end);
    known = end != choices[k] && *end == '\0' && area[k] >= 0.;
    if(area[k] == 0.) area[k] = G_MAXDOUBLE;
    if(direction <= 0) area[k] = -area[k];
    if(!g_strcmp0(choices[k], value)) current = k;
  }
  // The nearest choice on the side asked for: the largest of those below the current one.
  int next = -1;
  for(int k = 0; known && current >= 0 && k < n; k++)
    if(area[k] < area[current] && (next < 0 || area[k] > area[next])) next = k;
  dt_free(area);
  return next >= 0 ? g_strdup(choices[next]) : NULL;
}

/** Find how this camera takes a focus point. Nikon's "changeafarea" takes "XxY" in the sensor's
 * pixels: the Z6's 6048x4024 matched what the zoomed frame showed (doc/camera-control.md), and the
 * largest image size is taken as the sensor's. Sony's "spotfocusarea" takes "x,y" in a 640x480 area,
 * by ptp2's own bounds; it was not tried. */
static void _find_focus_point(dt_gphoto_t *cam)
{
  char *value = NULL;
  char *size = NULL;
  char **sizes = NULL;
  if(_read_entry(cam, &(const _entry_t){ "changeafarea" }, TRUE, &value, NULL, NULL)
     && _read_entry(cam, &(const _entry_t){ "imagesize" }, FALSE, &size, &sizes, NULL))
  {
    for(int k = 0; sizes && sizes[k]; k++)
    {
      int w = 0;
      int h = 0;
      if(sscanf(sizes[k], "%dx%d", &w, &h) == 2 && (gint64)w * h > (gint64)cam->focus_width * cam->focus_height)
      {
        cam->focus_width = w;
        cam->focus_height = h;
      }
    }
    if(cam->focus_width > 0)
    {
      cam->focus_entry = "changeafarea";
      cam->focus_separator = 'x';
    }
  }
  else if(_read_entry(cam, &(const _entry_t){ "spotfocusarea" }, TRUE, &value, NULL, NULL))
  {
    cam->focus_entry = "spotfocusarea";
    cam->focus_width = 640;
    cam->focus_height = 480;
    cam->focus_separator = ',';
  }
  g_strfreev(sizes);
  dt_free(size);
  dt_free(value);
  dt_print(DT_DEBUG_CAMCTL, "[gphoto] focus point: %s %dx%d\n", cam->focus_entry ? cam->focus_entry : "none",
           cam->focus_width, cam->focus_height);
  g_mutex_lock(&cam->lock);
  cam->state.can_focus_point = !IS_NULL_PTR(cam->focus_entry);
  g_mutex_unlock(&cam->lock);
}

char *dt_gphoto_focus_drive_value(const char *const *choices, const int step)
{
  if(IS_NULL_PTR(choices))
    return g_strdup_printf("%d", (step < 0 ? -1 : 1) * (abs(step) > 1 ? FOCUS_STEPS_COARSE : FOCUS_STEPS_FINE));
  // The lists ptp2 gives are the near steps from the smallest, the choice that does not move, then the
  // far steps from the smallest: "Near 1", "Near 2", "Near 3", "None", "Far 1", "Far 2", "Far 3". Their
  // names are translated, so only their places are used.
  const int n = (int)g_strv_length((gchar **)choices);
  if(n < 3 || n % 2 == 0) return NULL;
  const int middle = n / 2;
  const int index = step == -2 ? middle - 1 : step == -1 ? 0 : step == 1 ? middle + 1 : n - 1;
  return g_strdup(choices[index]);
}

/** Find the entries that drive the lens's focus, and of which kind the drive is. ptp2 has an autofocus
 * toggle for Nikon, Canon and Fujifilm, and a lens drive for Nikon (a range of motor steps), Canon,
 * Olympus and Panasonic (a list of steps, see dt_gphoto_focus_drive_value()). */
static void _find_focus_drive(dt_gphoto_t *cam)
{
  CameraWidget *widget = NULL;
  CameraWidgetType autofocus = GP_WIDGET_WINDOW;
  if(gp_camera_get_single_config(cam->camera, "autofocusdrive", &widget, cam->context) >= GP_OK)
  {
    gp_widget_get_type(widget, &autofocus);
    gp_widget_free(widget);
  }
  CameraWidgetType drive = GP_WIDGET_WINDOW;
  if(gp_camera_get_single_config(cam->camera, "manualfocusdrive", &widget, cam->context) >= GP_OK)
  {
    gp_widget_get_type(widget, &drive);
    gp_widget_free(widget);
  }
  // A list is driven only when its places give the steps.
  char *value = NULL;
  if(drive == GP_WIDGET_RADIO || drive == GP_WIDGET_MENU)
    _read_entry(cam, &(const _entry_t){ "manualfocusdrive" }, FALSE, &value, &cam->drive_choices, NULL);
  dt_free(value);
  char *step = cam->drive_choices ? dt_gphoto_focus_drive_value((const char *const *)cam->drive_choices, 1) : NULL;

  g_mutex_lock(&cam->lock);
  cam->state.can_autofocus = autofocus == GP_WIDGET_TOGGLE;
  cam->state.can_drive_focus = drive == GP_WIDGET_RANGE || !IS_NULL_PTR(step);
  g_mutex_unlock(&cam->lock);
  dt_free(step);
}

/** Let the camera focus by itself, or drive the lens by the command's step. The Z6 with a manual lens
 * accepts the autofocus and refuses the drive with Invalid Status (doc/camera-control.md). */
static void _drive_focus(dt_gphoto_t *cam, const _command_t *command)
{
  const gboolean autofocus = command->type == COMMAND_AUTOFOCUS;
  const char *entry = autofocus ? "autofocusdrive" : "manualfocusdrive";
  char *value = autofocus ? g_strdup("1")
                          : dt_gphoto_focus_drive_value((const char *const *)cam->drive_choices, (int)command->x);
  const int result = _write_entry(cam, entry, value);
  dt_print(DT_DEBUG_CAMCTL, "[gphoto] %s %s: %s\n", entry, value, result >= GP_OK ? "done" : gp_result_as_string(result));
  dt_free(value);
  if(result >= GP_OK) return;
  g_mutex_lock(&cam->lock);
  cam->state.focus_refused++;
  g_mutex_unlock(&cam->lock);
}

static void _set_focus_point(dt_gphoto_t *cam, const double x, const double y)
{
  if(IS_NULL_PTR(cam->focus_entry)) return;
  const int px = (int)lround(CLAMP(x, 0., 1.) * (cam->focus_width - 1));
  const int py = (int)lround(CLAMP(y, 0., 1.) * (cam->focus_height - 1));
  char text[32];
  g_snprintf(text, sizeof(text), "%d%c%d", px, cam->focus_separator, py);
  const int result = _write_entry(cam, cam->focus_entry, text);
  dt_print(DT_DEBUG_CAMCTL, "[gphoto] focus point %s = %s: %s\n", cam->focus_entry, text,
           result >= GP_OK ? "done" : gp_result_as_string(result));
  if(result < GP_OK) return;
  g_mutex_lock(&cam->lock);
  cam->state.focus_known = TRUE;
  cam->state.focus_x = CLAMP(x, 0., 1.);
  cam->state.focus_y = CLAMP(y, 0., 1.);
  g_mutex_unlock(&cam->lock);
}

/** Read every setting, and the battery, and tell the GUI when anything changed. */
static void _read_settings(dt_gphoto_t *cam)
{
  _setting_t read[DT_GPHOTO_SETTINGS] = { { 0 } };
  for(int s = 0; s < DT_GPHOTO_SETTINGS; s++)
    for(int n = 0; _setting_entries[s][n].name && !read[s].name; n++)
      if(_read_entry(cam, &_setting_entries[s][n], FALSE, &read[s].value, &read[s].choices, &read[s].readonly))
        read[s].name = g_strdup(_setting_entries[s][n].name);

  char *battery = NULL;
  _read_entry(cam, &(const _entry_t){ "batterylevel" }, TRUE, &battery, NULL, NULL);

  g_mutex_lock(&cam->lock);
  gboolean changed = FALSE;
  for(int s = 0; s < DT_GPHOTO_SETTINGS; s++)
  {
    _setting_t *old = &cam->settings[s];
    const gboolean same = !g_strcmp0(old->name, read[s].name) && !g_strcmp0(old->value, read[s].value)
                          && old->readonly == read[s].readonly
                          && ((!old->choices && !read[s].choices)
                              || (old->choices && read[s].choices
                                  && g_strv_equal((const gchar *const *)old->choices,
                                                  (const gchar *const *)read[s].choices)));
    if(same)
      _setting_clear(&read[s]);
    else
    {
      _setting_clear(old);
      *old = read[s];
      changed = TRUE;
    }
  }
  if(changed)
  {
    cam->state.settings_serial++;
    g_cond_broadcast(&cam->changed);
  }
  cam->state.zoom_width = _zoom_width(cam->settings[DT_GPHOTO_LIVEVIEW_ZOOM].name
                                        ? cam->settings[DT_GPHOTO_LIVEVIEW_ZOOM].value : "0",
                                      cam->focus_width);
  g_strlcpy(cam->state.battery, battery ? battery : "", sizeof(cam->state.battery));
  g_mutex_unlock(&cam->lock);
  dt_free(battery);
  cam->settings_dirty = FALSE;
}

static void _set_setting(dt_gphoto_t *cam, const dt_gphoto_setting_t setting, const char *value)
{
  g_mutex_lock(&cam->lock);
  char *name = g_strdup(cam->settings[setting].name);
  g_mutex_unlock(&cam->lock);
  if(IS_NULL_PTR(name)) return;

  const int result = _write_entry(cam, name, value);
  if(result < GP_OK)
    dt_print(DT_DEBUG_CAMCTL, "[gphoto] %s = %s refused: %s\n", name, value, gp_result_as_string(result));
  dt_free(name);
  // What the camera kept, refused or not.
  cam->settings_dirty = TRUE;
}

static void _set_capturing(dt_gphoto_t *cam, const gboolean capturing)
{
  g_mutex_lock(&cam->lock);
  cam->state.capturing = capturing;
  g_mutex_unlock(&cam->lock);
  cam->capture_deadline = capturing ? g_get_monotonic_time() + CAPTURE_TIMEOUT_US : 0;
}

/** Fire the camera. A driver that can trigger returns at once, and the file comes as an event, like
 * one shot from the camera's own button; one that cannot captures and says where the file is. */
static void _capture(dt_gphoto_t *cam, const gboolean can_trigger)
{
  _set_capturing(cam, TRUE);
  _set_message(cam, NULL);
  int result = GP_ERROR_NOT_SUPPORTED;
  if(can_trigger) result = gp_camera_trigger_capture(cam->camera, cam->context);
  if(result == GP_ERROR_NOT_SUPPORTED)
  {
    CameraFilePath path = { 0 };
    result = gp_camera_capture(cam->camera, GP_CAPTURE_IMAGE, &path, cam->context);
    if(result >= GP_OK)
    {
      _set_capturing(cam, FALSE);
      _download(cam, path.folder, path.name);
    }
  }
  if(result < GP_OK)
  {
    _set_capturing(cam, FALSE);
    char *reason = _reason(cam, result);
    _fail(cam, DT_GPHOTO_FAILURE_CAPTURE, cam->state.model, reason);
    dt_free(reason);
  }
}

/** Find the camera among those on USB, and open it. */
static dt_gphoto_error_t _connect(dt_gphoto_t *cam, int *result)
{
  CameraList *list = NULL;
  gp_list_new(&list);
  const int found = gp_camera_autodetect(list, cam->context);
  if(found <= 0)
  {
    gp_list_unref(list);
    *result = found;
    return DT_GPHOTO_ERROR_NO_CAMERA;
  }

  int index = 0;
  if(cam->model_hint && cam->model_hint[0]) gp_list_find_by_name(list, &index, cam->model_hint);
  const char *model = NULL;
  const char *port = NULL;
  gp_list_get_name(list, index, &model);
  gp_list_get_value(list, index, &port);
  g_mutex_lock(&cam->lock);
  g_strlcpy(cam->state.model, model ? model : "", sizeof(cam->state.model));
  g_strlcpy(cam->state.port, port ? port : "", sizeof(cam->state.port));
  g_mutex_unlock(&cam->lock);

  // The driver for this model, and the port it was found on: with several cameras, libgphoto2 would
  // otherwise open the first.
  gp_camera_new(&cam->camera);
  CameraAbilitiesList *drivers = NULL;
  gp_abilities_list_new(&drivers);
  *result = gp_abilities_list_load(drivers, cam->context);
  CameraAbilities abilities = { 0 };
  if(*result >= GP_OK) *result = gp_abilities_list_lookup_model(drivers, cam->state.model);
  if(*result >= GP_OK) *result = gp_abilities_list_get_abilities(drivers, *result, &abilities);
  if(*result >= GP_OK) *result = gp_camera_set_abilities(cam->camera, abilities);
  gp_abilities_list_free(drivers);

  if(*result >= GP_OK)
  {
    gp_port_info_list_new(&cam->ports);
    *result = gp_port_info_list_load(cam->ports);
    GPPortInfo info = NULL;
    if(*result >= GP_OK) *result = gp_port_info_list_lookup_path(cam->ports, cam->state.port);
    if(*result >= GP_OK) *result = gp_port_info_list_get_info(cam->ports, *result, &info);
    if(*result >= GP_OK) *result = gp_camera_set_port_info(cam->camera, info);
  }
  gp_list_unref(list);

  if(*result >= GP_OK) *result = gp_camera_init(cam->camera, cam->context);
  if(*result >= GP_OK)
  {
    g_mutex_lock(&cam->lock);
    cam->state.can_capture
        = (abilities.operations & (GP_OPERATION_CAPTURE_IMAGE | GP_OPERATION_TRIGGER_CAPTURE)) != 0;
    cam->state.can_preview = (abilities.operations & GP_OPERATION_CAPTURE_PREVIEW) != 0;
    g_mutex_unlock(&cam->lock);
    return DT_GPHOTO_OK;
  }
  // The desktop's file manager opens a camera as soon as it is plugged, and keeps it.
  if(*result == GP_ERROR_IO_USB_CLAIM || *result == GP_ERROR_IO_LOCK || *result == GP_ERROR_CAMERA_BUSY)
    return DT_GPHOTO_ERROR_BUSY;
  return DT_GPHOTO_ERROR_OPEN;
}

static void _set_status(dt_gphoto_t *cam, const dt_gphoto_status_t status, const dt_gphoto_error_t error)
{
  g_mutex_lock(&cam->lock);
  cam->state.status = status;
  cam->state.error = error;
  cam->state.capturing = FALSE;
  g_cond_broadcast(&cam->changed);
  g_mutex_unlock(&cam->lock);
}

/** Turn the camera's own live view off, if it was asked for frames. Nikon's driver leaves it on
 * after the last frame, the camera's screen and sensor running, until `viewfinder` is cleared; a
 * driver without that entry stops by itself. */
static void _liveview_off(dt_gphoto_t *cam)
{
  if(!cam->liveview_on) return;
  cam->liveview_on = FALSE;
  const int result = _write_entry(cam, "viewfinder", "0");
  dt_print(DT_DEBUG_CAMCTL, "[gphoto] live view off: %s\n", result >= GP_OK ? "done" : gp_result_as_string(result));

  g_mutex_lock(&cam->lock);
  cam->state.liveview = FALSE;
  g_mutex_unlock(&cam->lock);
}

/** Fetch one live view frame and keep it for the GUI. */
static void _preview(dt_gphoto_t *cam)
{
  cam->preview_last = g_get_monotonic_time();
  cam->liveview_on = TRUE;
  CameraFile *file = NULL;
  gp_file_new(&file);
  const char *data = NULL;
  unsigned long int size = 0;
  int result = gp_camera_capture_preview(cam->camera, file, cam->context);
  if(result >= GP_OK) result = gp_file_get_data_and_size(file, &data, &size);
  if(result >= GP_OK && size > 0)
  {
    GBytes *frame = g_bytes_new(data, size);
    g_mutex_lock(&cam->lock);
    if(cam->preview) g_bytes_unref(cam->preview);
    cam->preview = frame;
    cam->state.preview_serial++;
    cam->state.liveview = TRUE;
    cam->state.liveview_error[0] = '\0';
    g_mutex_unlock(&cam->lock);
    cam->preview_errors = 0;
  }
  else if(++cam->preview_errors >= PREVIEW_MAX_ERRORS)
  {
    // A camera that will not give frames, in a mode or with a setting that forbids live view, says
    // so the same way every time: stop asking, and say why.
    char *reason = _reason(cam, result < GP_OK ? result : GP_ERROR);
    dt_print(DT_DEBUG_CAMCTL, "[gphoto] live view stopped: %s\n", reason);
    _liveview_off(cam);
    g_mutex_lock(&cam->lock);
    cam->liveview_wanted = FALSE;
    g_strlcpy(cam->state.liveview_error, reason, sizeof(cam->state.liveview_error));
    g_mutex_unlock(&cam->lock);
    dt_free(reason);
    cam->preview_errors = 0;
  }
  gp_file_unref(file);
}

/** Handle what the camera says, waiting at most @p wait_ms for it. @return FALSE when it stopped
 * answering. */
static gboolean _wait_for_event(dt_gphoto_t *cam, int *errors, const int wait_ms)
{
  CameraEventType type = GP_EVENT_TIMEOUT;
  void *data = NULL;
  const int result = gp_camera_wait_for_event(cam->camera, wait_ms, &type, &data, cam->context);
  if(result < GP_OK)
  {
    free(data);
    dt_print(DT_DEBUG_CAMCTL, "[gphoto] waiting for an event: %s\n", gp_result_as_string(result));
    if(result == GP_ERROR_CAMERA_BUSY) return TRUE;
    if(++*errors >= LOST_AFTER_ERRORS) return FALSE;
    g_usleep(wait_ms * 1000);
    return TRUE;
  }
  *errors = 0;

  switch(type)
  {
    case GP_EVENT_FILE_ADDED:
    {
      const CameraFilePath *path = (const CameraFilePath *)data;
      _set_capturing(cam, FALSE);
      _download(cam, path->folder, path->name);
      break;
    }
    case GP_EVENT_CAPTURE_COMPLETE:
      dt_print(DT_DEBUG_CAMCTL, "[gphoto] capture complete\n");
      _set_capturing(cam, FALSE);
      break;
    case GP_EVENT_UNKNOWN:
      // ptp2 reports a property changed on the camera, a turned dial, as an unknown event.
      dt_print(DT_DEBUG_CAMCTL, "[gphoto] %s\n", data ? (const char *)data : "unknown event");
      cam->settings_dirty = TRUE;
      break;
    case GP_EVENT_TIMEOUT:
      if(cam->settings_dirty) _read_settings(cam);
      break;
    default:
      break;
  }
  // The documentation leaves eventdata to the caller, freed with free(): a CameraFilePath, a text
  // or NULL.
  free(data);
  return TRUE;
}

/** What a capture sequence calls, on its own thread: one shot, and its wait for the first file it
 * adds, so the next colour is lit only once this one's exposure is over. */
static gboolean _fire(void *owner)
{
  dt_gphoto_t *cam = (dt_gphoto_t *)owner;
  g_mutex_lock(&cam->lock);
  const int downloaded = cam->state.downloaded;
  const int failures = cam->failures_queued;
  g_mutex_unlock(&cam->lock);

  dt_gphoto_capture(cam);

  const gint64 deadline = g_get_monotonic_time() + CAPTURE_TIMEOUT_US;
  gboolean timed_out = FALSE;
  g_mutex_lock(&cam->lock);
  while(!g_atomic_int_get(&cam->quit) && cam->state.status == DT_GPHOTO_READY
        && cam->state.downloaded == downloaded && cam->failures_queued == failures && !timed_out)
    timed_out = !g_cond_wait_until(&cam->changed, &cam->lock, deadline);
  const gboolean taken = cam->state.downloaded != downloaded;
  g_mutex_unlock(&cam->lock);

  // A failure, a lost camera or a closed one has its own message already; silence has none.
  if(!taken && timed_out) _fail(cam, DT_GPHOTO_FAILURE_CAPTURE, cam->state.model, _("no picture came in time"));
  return taken;
}

static void _redirect(void *owner, const char *folder)
{
  dt_gphoto_t *cam = (dt_gphoto_t *)owner;
  g_mutex_lock(&cam->lock);
  dt_free(cam->redirect);
  cam->redirect = g_strdup(folder);
  g_mutex_unlock(&cam->lock);
}

static gboolean _focus_point(void *owner, double *x, double *y)
{
  dt_gphoto_t *cam = (dt_gphoto_t *)owner;
  g_mutex_lock(&cam->lock);
  const gboolean known = cam->state.focus_known;
  *x = cam->state.focus_x;
  *y = cam->state.focus_y;
  g_mutex_unlock(&cam->lock);
  return known;
}

static int _compare_doubles(gconstpointer a, gconstpointer b)
{
  const double x = *(const double *)a;
  const double y = *(const double *)b;
  return (x > y) - (x < y);
}

static gboolean _shutter_speeds(void *owner, double **speeds, int *count, double *current)
{
  dt_gphoto_t *cam = (dt_gphoto_t *)owner;
  g_mutex_lock(&cam->lock);
  const _setting_t *s = &cam->settings[DT_GPHOTO_SHUTTER];
  const gboolean settable = s->name && s->value && s->choices && !s->readonly;
  int n = 0;
  double *list = settable ? g_new(double, g_strv_length(s->choices)) : NULL;
  for(int k = 0; settable && s->choices[k]; k++)
  {
    const double seconds = _shutter_seconds(s->choices[k]);
    if(seconds > 0.) list[n++] = seconds;
  }
  *current = settable ? _shutter_seconds(s->value) : 0.;
  g_mutex_unlock(&cam->lock);

  if(!settable || n == 0 || *current <= 0.)
  {
    dt_free(list);
    return FALSE;
  }
  qsort(list, n, sizeof(double), _compare_doubles);
  *speeds = list;
  *count = n;
  return TRUE;
}

/** The choice of the shutter speed setting that names @p seconds, within a sixth of a stop; newly
 * allocated, or NULL. Under the lock. */
static char *_shutter_choice(const dt_gphoto_t *cam, const double seconds)
{
  const _setting_t *s = &cam->settings[DT_GPHOTO_SHUTTER];
  const char *best = NULL;
  double best_distance = SIXTH_OF_A_STOP;
  for(int k = 0; s->choices && s->choices[k]; k++)
  {
    const double choice = _shutter_seconds(s->choices[k]);
    if(choice <= 0.) continue;
    const double distance = fabs(log(choice / seconds));
    if(distance < best_distance)
    {
      best_distance = distance;
      best = s->choices[k];
    }
  }
  return g_strdup(best);
}

static gboolean _set_shutter_speed(void *owner, const double seconds)
{
  dt_gphoto_t *cam = (dt_gphoto_t *)owner;
  g_mutex_lock(&cam->lock);
  char *choice = seconds > 0. ? _shutter_choice(cam, seconds) : NULL;
  g_mutex_unlock(&cam->lock);
  if(IS_NULL_PTR(choice)) return FALSE;

  dt_gphoto_set_setting(cam, DT_GPHOTO_SHUTTER, choice);
  // Set, then read back once the camera is quiet: until then the old value is what is known.
  const gint64 deadline = g_get_monotonic_time() + SHUTTER_SET_TIMEOUT_US;
  gboolean timed_out = FALSE;
  g_mutex_lock(&cam->lock);
  while(!g_atomic_int_get(&cam->quit) && cam->state.status == DT_GPHOTO_READY
        && g_strcmp0(cam->settings[DT_GPHOTO_SHUTTER].value, choice) && !timed_out)
    timed_out = !g_cond_wait_until(&cam->changed, &cam->lock, deadline);
  const gboolean set = !g_strcmp0(cam->settings[DT_GPHOTO_SHUTTER].value, choice);
  g_mutex_unlock(&cam->lock);
  dt_print(DT_DEBUG_CAMCTL, "[gphoto] shutter speed %s for a light: %s\n", choice, set ? "set" : "not set");
  dt_free(choice);
  return set;
}

static const dt_camera_trigger_t _trigger = {
  .fire = _fire,
  .redirect = _redirect,
  .focus_point = _focus_point,
  .shutter_speeds = _shutter_speeds,
  .set_shutter_speed = _set_shutter_speed,
};

/** Do what the GUI or a sequence asked, and free the command. */
static void _run_command(dt_gphoto_t *cam, _command_t *command, const gboolean can_trigger)
{
  switch(command->type)
  {
    case COMMAND_CAPTURE:
      _capture(cam, can_trigger);
      break;
    case COMMAND_SET:
      _set_setting(cam, command->setting, command->value);
      break;
    case COMMAND_FOCUS_POINT:
      _set_focus_point(cam, command->x, command->y);
      break;
    case COMMAND_AUTOFOCUS:
    case COMMAND_FOCUS_DRIVE:
      _drive_focus(cam, command);
      break;
  }
  _command_free(command);
}

/** Serve the open camera until told to quit, or until it stops answering: the commands first, then
 * the live view's frames and the camera's events. */
static void _serve(dt_gphoto_t *cam, const gboolean can_trigger)
{
  int errors = 0;
  gint64 battery_read = g_get_monotonic_time();
  while(!g_atomic_int_get(&cam->quit))
  {
    _command_t *command = (_command_t *)g_async_queue_try_pop(cam->commands);
    if(command)
    {
      _run_command(cam, command, can_trigger);
      continue;
    }

    // Live view: a frame when one is due, unless a shot is being taken, then only the events
    // waiting already. Otherwise a tenth of a second for the camera to say something.
    g_mutex_lock(&cam->lock);
    const gboolean liveview = cam->liveview_wanted && cam->state.can_preview;
    const gboolean capturing = cam->state.capturing;
    g_mutex_unlock(&cam->lock);
    int wait_ms = EVENT_WAIT_MS;
    if(liveview && !capturing)
    {
      const gint64 due = cam->preview_last + PREVIEW_EVERY_US - g_get_monotonic_time();
      if(due <= 0)
      {
        _preview(cam);
        continue;
      }
      wait_ms = MAX((int)(due / 1000), 1);
    }
    else if(!liveview)
      _liveview_off(cam);

    if(!_wait_for_event(cam, &errors, wait_ms))
    {
      dt_print(DT_DEBUG_CAMCTL, "[gphoto] %s stopped answering\n", cam->state.model);
      _set_status(cam, DT_GPHOTO_LOST, DT_GPHOTO_OK);
      break;
    }

    const gint64 now = g_get_monotonic_time();
    if(cam->capture_deadline && now > cam->capture_deadline) _set_capturing(cam, FALSE);
    if(now - battery_read > BATTERY_EVERY_US)
    {
      battery_read = now;
      cam->settings_dirty = TRUE;
    }
  }
}

static gpointer _worker(gpointer user_data)
{
  dt_gphoto_t *cam = (dt_gphoto_t *)user_data;
  cam->context = gp_context_new();
  gp_context_set_error_func(cam->context, _context_error, cam);
  gp_context_set_cancel_func(cam->context, _context_cancel, cam);

  int result = GP_OK;
  const dt_gphoto_error_t error = _connect(cam, &result);
  if(error != DT_GPHOTO_OK)
  {
    dt_print(DT_DEBUG_CAMCTL, "[gphoto] no camera opened: %s\n", gp_result_as_string(result));
    if(error == DT_GPHOTO_ERROR_OPEN && !cam->state.message[0]) _set_message(cam, gp_result_as_string(result));
    _set_status(cam, DT_GPHOTO_FAILED, error);
  }
  else
  {
    CameraAbilities abilities = { 0 };
    gp_camera_get_abilities(cam->camera, &abilities);
    const gboolean can_trigger = (abilities.operations & GP_OPERATION_TRIGGER_CAPTURE) != 0;
    dt_print(DT_DEBUG_CAMCTL, "[gphoto] %s on %s, trigger %d\n", cam->state.model, cam->state.port, can_trigger);
    // Before the settings: the zoom's share of the frame needs the sensor's size.
    _find_focus_point(cam);
    _find_focus_drive(cam);
    _read_settings(cam);
    _set_message(cam, NULL);
    _set_status(cam, DT_GPHOTO_READY, DT_GPHOTO_OK);
    if(cam->state.can_capture) dt_camera_trigger_offer(&_trigger, cam);

    _serve(cam, can_trigger);
    // A shot a sequence waits for gave up when the status or quit changed: this returns at once.
    dt_camera_trigger_withdraw(cam);
    if(g_atomic_int_get(&cam->quit)) _liveview_off(cam);
    gp_camera_exit(cam->camera, cam->context);
  }
  g_strfreev(cam->drive_choices);
  cam->drive_choices = NULL;

  if(cam->camera) gp_camera_unref(cam->camera);
  cam->camera = NULL;
  if(cam->ports) gp_port_info_list_free(cam->ports);
  cam->ports = NULL;
  gp_context_unref(cam->context);
  cam->context = NULL;
  return NULL;
}

dt_gphoto_t *dt_gphoto_open(const char *model_hint)
{
  dt_gphoto_t *cam = g_malloc0(sizeof(dt_gphoto_t));
  g_mutex_init(&cam->lock);
  g_cond_init(&cam->changed);
  g_queue_init(&cam->failures);
  cam->commands = g_async_queue_new_full(_command_free);
  cam->model_hint = g_strdup(model_hint);
  cam->state.status = DT_GPHOTO_CONNECTING;
  cam->thread = g_thread_new("gphoto", _worker, cam);
  return cam;
}

void dt_gphoto_close(dt_gphoto_t *camera)
{
  if(IS_NULL_PTR(camera)) return;
  g_mutex_lock(&camera->lock);
  g_atomic_int_set(&camera->quit, TRUE);
  g_cond_broadcast(&camera->changed);
  g_mutex_unlock(&camera->lock);
  g_thread_join(camera->thread);
  g_async_queue_unref(camera->commands);
  for(int s = 0; s < DT_GPHOTO_SETTINGS; s++) _setting_clear(&camera->settings[s]);
  g_queue_clear_full(&camera->failures, _failure_free);
  dt_free(camera->destination);
  dt_free(camera->redirect);
  dt_free(camera->model_hint);
  if(camera->preview) g_bytes_unref(camera->preview);
  g_cond_clear(&camera->changed);
  g_mutex_clear(&camera->lock);
  dt_free(camera);
}

void dt_gphoto_get_state(dt_gphoto_t *camera, dt_gphoto_state_t *state)
{
  g_mutex_lock(&camera->lock);
  *state = camera->state;
  g_mutex_unlock(&camera->lock);
}

void dt_gphoto_set_destination(dt_gphoto_t *camera, const char *folder, const gboolean delete_after)
{
  g_mutex_lock(&camera->lock);
  if(g_strcmp0(camera->destination, folder))
  {
    dt_free(camera->destination);
    camera->destination = g_strdup(folder);
  }
  camera->delete_after = delete_after;
  g_mutex_unlock(&camera->lock);
}

gboolean dt_gphoto_get_setting(dt_gphoto_t *camera, const dt_gphoto_setting_t setting, char **value,
                               char ***choices, gboolean *readonly)
{
  g_mutex_lock(&camera->lock);
  const _setting_t *s = &camera->settings[setting];
  const gboolean present = !IS_NULL_PTR(s->name);
  if(value) *value = g_strdup(s->value);
  if(choices) *choices = g_strdupv(s->choices);
  if(readonly) *readonly = s->readonly;
  g_mutex_unlock(&camera->lock);
  return present;
}

void dt_gphoto_set_setting(dt_gphoto_t *camera, const dt_gphoto_setting_t setting, const char *value)
{
  _command_t *command = g_malloc0(sizeof(_command_t));
  command->type = COMMAND_SET;
  command->setting = setting;
  command->value = g_strdup(value);
  g_async_queue_push(camera->commands, command);
}

void dt_gphoto_capture(dt_gphoto_t *camera)
{
  // Said at once, not when the thread gets to it: a GUI reading the state in between would offer
  // a second shot.
  g_mutex_lock(&camera->lock);
  camera->state.capturing = TRUE;
  g_mutex_unlock(&camera->lock);
  _command_t *command = g_malloc0(sizeof(_command_t));
  command->type = COMMAND_CAPTURE;
  g_async_queue_push(camera->commands, command);
}

void dt_gphoto_set_liveview(dt_gphoto_t *camera, const gboolean on)
{
  g_mutex_lock(&camera->lock);
  camera->liveview_wanted = on;
  if(on) camera->state.liveview_error[0] = '\0';
  g_mutex_unlock(&camera->lock);
}

void dt_gphoto_set_focus_point(dt_gphoto_t *camera, const double x, const double y)
{
  _command_t *command = g_malloc0(sizeof(_command_t));
  command->type = COMMAND_FOCUS_POINT;
  command->x = x;
  command->y = y;
  g_async_queue_push(camera->commands, command);
}

void dt_gphoto_autofocus(dt_gphoto_t *camera)
{
  _command_t *command = g_malloc0(sizeof(_command_t));
  command->type = COMMAND_AUTOFOCUS;
  g_async_queue_push(camera->commands, command);
}

void dt_gphoto_drive_focus(dt_gphoto_t *camera, const int step)
{
  _command_t *command = g_malloc0(sizeof(_command_t));
  command->type = COMMAND_FOCUS_DRIVE;
  command->x = step;
  g_async_queue_push(camera->commands, command);
}

GBytes *dt_gphoto_get_preview(dt_gphoto_t *camera, guint *serial)
{
  g_mutex_lock(&camera->lock);
  GBytes *frame = camera->preview ? g_bytes_ref(camera->preview) : NULL;
  if(serial) *serial = camera->state.preview_serial;
  g_mutex_unlock(&camera->lock);
  return frame;
}

char *dt_gphoto_pop_failure(dt_gphoto_t *camera, dt_gphoto_failure_t *kind)
{
  g_mutex_lock(&camera->lock);
  _failure_t *failure = (_failure_t *)g_queue_pop_head(&camera->failures);
  g_mutex_unlock(&camera->lock);
  if(IS_NULL_PTR(failure)) return NULL;
  char *item = failure->item;
  if(kind) *kind = failure->kind;
  dt_free(failure);
  return item;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

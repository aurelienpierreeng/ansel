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

/** A camera on USB, through libgphoto2: its exposure settings, a capture asked from Ansel, and every
 * file the camera adds, whoever fired it, copied into a folder. Studio Capture points that folder at
 * the one its import watches, so the shots are imported and styled like any other.
 *
 * libgphoto2 refuses a second call on a camera while one runs, so one thread of its own owns the
 * camera from dt_gphoto_open() to dt_gphoto_close(): the calls below only queue a command or copy
 * what that thread last stored, and return at once. No GTK: the GUI polls dt_gphoto_get_state().
 * doc/camera-control.md has the design and what was measured. */

#ifndef DT_COMMON_GPHOTO_H
#define DT_COMMON_GPHOTO_H

#include <glib.h>

typedef enum dt_gphoto_status_t
{
  DT_GPHOTO_CONNECTING = 0,  // looking for the camera and opening it
  DT_GPHOTO_READY,
  DT_GPHOTO_FAILED,          // it could not be opened: dt_gphoto_state_t.error says why
  DT_GPHOTO_LOST             // it was open, and stopped answering: unplugged or switched off
} dt_gphoto_status_t;

typedef enum dt_gphoto_error_t
{
  DT_GPHOTO_OK = 0,
  DT_GPHOTO_ERROR_NO_CAMERA,  // libgphoto2 found none on USB
  DT_GPHOTO_ERROR_BUSY,       // another program holds it, the desktop's file manager for one
  DT_GPHOTO_ERROR_OPEN        // found, but it would not open: dt_gphoto_state_t.message has libgphoto2's words
} dt_gphoto_error_t;

/** The settings shown, each under the name its driver gives it; a camera may have none of them. */
typedef enum dt_gphoto_setting_t
{
  DT_GPHOTO_ISO = 0,
  DT_GPHOTO_SHUTTER,
  DT_GPHOTO_APERTURE,
  DT_GPHOTO_SILENT,           // "1": an electronic shutter, nothing moves in the camera; "0": not
  DT_GPHOTO_TARGET,           // where the camera keeps a shot: its memory card or its internal memory
  DT_GPHOTO_FOCUS_AREA,       // the AF-area mode: single point, wide area, auto…
  // The file a shot gives, then what depends on it: see dt_gphoto_quality_files().
  DT_GPHOTO_QUALITY,          // raw, JPEG, both
  DT_GPHOTO_RAW_COMPRESSION,  // lossless, lossy…
  DT_GPHOTO_RAW_BITS,         // 12 or 14 bits a sample: see dt_gphoto_choice_label()
  DT_GPHOTO_RAW_SIZE,
  DT_GPHOTO_JPEG_SIZE,
  DT_GPHOTO_COLOR_SPACE,      // the JPEG's, sRGB or Adobe RGB
  // The live view window's own, after the module's.
  DT_GPHOTO_LIVEVIEW_ZOOM,  // how much of the frame they show: see dt_gphoto_zoom_next()
  DT_GPHOTO_SETTINGS
} dt_gphoto_setting_t;

/** The settings the module itself shows: those before the live view window's. */
#define DT_GPHOTO_MODULE_SETTINGS DT_GPHOTO_LIVEVIEW_ZOOM

/** Why a shot did not reach the folder, for dt_gphoto_pop_failure(). */
typedef enum dt_gphoto_failure_t
{
  DT_GPHOTO_FAILURE_CAPTURE = 0,  // the camera refused or failed to take it
  DT_GPHOTO_FAILURE_DOWNLOAD      // taken, but not copied: it is still on the camera
} dt_gphoto_failure_t;

typedef struct dt_gphoto_t dt_gphoto_t;

/** What the camera's thread last stored. Strings are empty until known. */
typedef struct dt_gphoto_state_t
{
  dt_gphoto_status_t status;
  dt_gphoto_error_t error;  // when FAILED
  char model[128];
  char port[64];            // libgphoto2's name for it, "usb:002,014"
  char message[256];        // libgphoto2's last error, in its own words
  char battery[32];         // as the camera says it, "75%"
  char last_file[256];      // the name the last shot was written under
  int downloaded;           // files written to the folder since dt_gphoto_open()
  gboolean can_capture;     // the driver can fire it over USB
  gboolean capturing;       // dt_gphoto_capture() asked, and the camera has not answered yet
  gboolean can_preview;     // the driver gives live view frames
  gboolean liveview;        // frames are coming: dt_gphoto_get_preview() has one
  guint preview_serial;     // changes with each new frame
  char liveview_error[256]; // why live view stopped by itself; empty while it runs or was not asked
  gboolean can_focus_point; // dt_gphoto_set_focus_point() knows how to tell this camera
  gboolean focus_known;     // focus_x, focus_y were set from here: the camera's own is not known
  gboolean can_autofocus;   // dt_gphoto_autofocus() has an entry to drive
  gboolean can_drive_focus; // dt_gphoto_drive_focus() has an entry to drive
  guint focus_refused;      // changes each time the camera refuses to focus: with a manual lens, say
  double focus_x;  // the focus point last set, in fractions of the whole frame
  double focus_y;
  double zoom_width;        // the share of the frame's width a zoomed frame shows: 1 when it is whole,
                            // 0 when not known
  guint settings_serial;    // changes with any setting's value or choices: read them again
} dt_gphoto_state_t;

/** @brief Start looking for a camera on a thread of its own and return. With several on USB, the one
 * whose model is @p model_hint, else the first libgphoto2 lists. */
dt_gphoto_t *dt_gphoto_open(const char *model_hint);

/** @brief Stop the camera's thread and release the camera. Waits for the command or download that
 * runs, a second or so for a raw file. */
void dt_gphoto_close(dt_gphoto_t *camera);

/** @brief Copy what the camera's thread last stored. Any thread. */
void dt_gphoto_get_state(dt_gphoto_t *camera, dt_gphoto_state_t *state);

/** @brief Where the files the camera adds are copied, and whether they are deleted from the camera
 * once copied. Until a folder is set, they are left on the camera, each counted as a failure. */
void dt_gphoto_set_destination(dt_gphoto_t *camera, const char *folder, const gboolean delete_after);

/** @brief A setting as last read from the camera.
 * @param value newly allocated, or NULL; free with g_free().
 * @param choices newly allocated, NULL-terminated, or NULL; free with g_strfreev().
 * @param readonly the camera shows it but does not let it be changed, often because of a dial.
 * @return FALSE when the camera has no such setting, or is not open yet. */
gboolean dt_gphoto_get_setting(dt_gphoto_t *camera, const dt_gphoto_setting_t setting, char **value,
                               char ***choices, gboolean *readonly);

/** @brief Ask the camera to set @p setting to @p value, one of its choices. It is read again
 * afterwards: a camera may refuse silently. */
void dt_gphoto_set_setting(dt_gphoto_t *camera, const dt_gphoto_setting_t setting, const char *value);

/** @brief Ask the camera to take a picture. Its file arrives like any other it adds. */
void dt_gphoto_capture(dt_gphoto_t *camera);

/** @brief Start or stop live view. While on, the camera's thread fetches frames between its other
 * work, and holds off while a shot is taken. Stopping turns the camera's own live view off. */
void dt_gphoto_set_liveview(dt_gphoto_t *camera, const gboolean on);

/** @brief The last live view frame, as the camera sends it: a JPEG on the cameras measured.
 * @param serial set to the frame's dt_gphoto_state_t.preview_serial.
 * @return a new reference, or NULL before the first frame; free with g_bytes_unref(). */
GBytes *dt_gphoto_get_preview(dt_gphoto_t *camera, guint *serial);

/** @brief Set the camera's focus point, where the frame is zoomed in, to @p x, @p y: fractions of the
 * whole frame's width and height, from its top left corner. Only when can_focus_point. */
void dt_gphoto_set_focus_point(dt_gphoto_t *camera, const double x, const double y);

/** @brief Ask the camera to focus by itself, as a half-press would. Only when can_autofocus. */
void dt_gphoto_autofocus(dt_gphoto_t *camera);

/** @brief Ask the camera to move its lens's focus by @p step: 1 or 2 towards infinity, -1 or -2 closer,
 * 2 and -2 by a large step. Only when can_drive_focus. */
void dt_gphoto_drive_focus(dt_gphoto_t *camera, const int step);

/** @brief The value the driver's lens drive takes for @p step (see dt_gphoto_drive_focus()), among its
 * @p choices when it lists them, as Canon, Olympus and Panasonic do: near steps, the choice that does
 * not move, far steps, each side from the smallest. NULL @p choices for a drive that takes a number of
 * motor steps, as Nikon does, positive towards infinity: ptp2 passes the sign on as the direction, and
 * which way is closer was not measured.
 * @return newly allocated, free with g_free(); NULL when the choices are not laid out so. */
char *dt_gphoto_focus_drive_value(const char *const *choices, const int step);

/** @brief The zoom choice one step from @p value among the driver's @p choices: closer in when
 * @p direction is positive, further out otherwise. On Nikon, `liveviewzoomarea` names the width of
 * the area shown, in the sensor's pixels, and 0 the whole frame: the smaller, the closer in.
 * @return newly allocated, or NULL when there is no step that way; free with g_free(). */
char *dt_gphoto_zoom_next(const char *const *choices, const char *value, const int direction);

/** @brief The oldest shot that did not reach the folder, with what happened to it.
 * @return newly allocated "file: reason", or NULL when there is none; free with g_free(). */
char *dt_gphoto_pop_failure(dt_gphoto_t *camera, dt_gphoto_failure_t *kind);

/** @brief How a shutter speed the driver names @p value is shown: `1/250 s` below a second, `1.3 s`
 * from one, in the locale's decimals. Drivers name it as a fraction (`1/250`, `10/25`, `13/10`) or in
 * seconds (`0.0040s`, `2"`), the latter rounded to 4 decimals: below a second, it is put back on the
 * nearest nominal speed. A name that is no duration (`Bulb`, `Time`) is returned as it is.
 * @return newly allocated; free with g_free(). */
char *dt_gphoto_shutter_label(const char *value);

/** @brief How the choice the driver names @p value is shown for @p setting: shutter speeds by
 * dt_gphoto_shutter_label(), Nikon's raw bit mode (`0`, `1`) as `12 bits`, `14 bits`, any other as it is.
 * @return newly allocated; free with g_free(). */
char *dt_gphoto_choice_label(const dt_gphoto_setting_t setting, const char *value);

/** @brief Which files a shot gives, from the image quality the driver names @p quality: a raw when it
 * says `RAW` or `NEF`, a processed file (JPEG, TIFF, HEIF) when it says nothing of a raw or adds one
 * with `+` or `&` (`NEF+Fine`, `RAW + Large Fine JPEG`). Both when @p quality is NULL: not known. */
void dt_gphoto_quality_files(const char *quality, gboolean *raw, gboolean *processed);

#endif

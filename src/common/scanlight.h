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

/** The scanlight: the RGB film-scanning light of jackw01/scanlight, driven over its USB serial
 * port. It lights its red, green, blue, white and infrared LEDs at the levels it is sent, and
 * fires the camera through its 3.5 mm jack for the time it is sent; the sequence of one shot per
 * colour is timed here, not by the light. No GTK: the GUI polls dt_scanlight_get_state().
 * The protocol and what was measured on the hardware are in doc/scanlight.md. */

#ifndef DT_COMMON_SCANLIGHT_H
#define DT_COMMON_SCANLIGHT_H

#include <glib.h>
#include <stdint.h>

/** The LEDs, in the order of a colour packet. */
typedef enum dt_scanlight_channel_t
{
  DT_SCANLIGHT_RED = 0,
  DT_SCANLIGHT_GREEN,
  DT_SCANLIGHT_BLUE,
  DT_SCANLIGHT_WHITE,
  DT_SCANLIGHT_IR,
  DT_SCANLIGHT_CHANNELS
} dt_scanlight_channel_t;

/** The hardware the light says it is (HW_VERSION_ID of its firmware). */
typedef enum dt_scanlight_hardware_t
{
  DT_SCANLIGHT_HW_BIG_V1 = 0,   // big scanlight v1: no focus contact on the jack
  DT_SCANLIGHT_HW_V4A = 1,
  DT_SCANLIGHT_HW_V2_V3 = 2,    // no white, no shutter, no telemetry
  DT_SCANLIGHT_HW_V4B = 3,      // focus contact
  DT_SCANLIGHT_HW_BIG_V1_1 = 4  // focus contact, jack isolated from USB
} dt_scanlight_hardware_t;

/** What a board can do, from its hardware id: dt_scanlight_features(). */
typedef enum dt_scanlight_feature_t
{
  DT_SCANLIGHT_FEATURE_WHITE = 1 << 0,
  DT_SCANLIGHT_FEATURE_IR = 1 << 1,
  DT_SCANLIGHT_FEATURE_SHUTTER = 1 << 2,
  DT_SCANLIGHT_FEATURE_FOCUS = 1 << 3,
  DT_SCANLIGHT_FEATURE_TRIM = 1 << 4,       // two halves of the panel to balance
  DT_SCANLIGHT_FEATURE_TELEMETRY = 1 << 5   // supply voltage and LED temperature
} dt_scanlight_feature_t;

/** What the supply lets the LEDs do, as the firmware decides it: dt_scanlight_supply(). */
typedef enum dt_scanlight_supply_t
{
  DT_SCANLIGHT_SUPPLY_UNKNOWN = 0,  // no telemetry, or none received yet
  DT_SCANLIGHT_SUPPLY_NONE,         // too low: the firmware keeps the LEDs off
  DT_SCANLIGHT_SUPPLY_REDUCED,      // the firmware caps the levels
  DT_SCANLIGHT_SUPPLY_FULL
} dt_scanlight_supply_t;

typedef enum dt_scanlight_error_t
{
  DT_SCANLIGHT_OK = 0,
  DT_SCANLIGHT_ERROR_OPEN,       // no such port, or not a serial port
  DT_SCANLIGHT_ERROR_BUSY,       // another program holds the port, the web app for one
  DT_SCANLIGHT_ERROR_NO_ANSWER,  // a port, but nothing on it answered as the light
  DT_SCANLIGHT_ERROR_WRITE,      // the light is gone: unplugged
  DT_SCANLIGHT_ERROR_RUNNING     // a sequence is already running
} dt_scanlight_error_t;

typedef struct dt_scanlight_t dt_scanlight_t;

/** What the light last said. Values it has not sent yet are -1 (versions) or G_MININT32. */
typedef struct dt_scanlight_state_t
{
  int fw_version;
  int hw_version;                // a dt_scanlight_hardware_t
  int32_t vbus_mv;               // supply voltage, every 200 ms
  int32_t led_temp_mdegc;        // LED temperature, every 200 ms, not sent by every board
  uint8_t default_rgb[3];        // what its button lights, kept in its flash
  int8_t trim[4];                // R, G, B, W balance of the two halves of the panel
  gboolean has_default_rgb;
  gboolean has_trim;
  gboolean lost;                 // a read or a write failed, unplugged: every command will fail
  gboolean sequence_running;
  int sequence_shots;            // shots fired by the running sequence, or by the last one
  gboolean sequence_failed;      // the last sequence stopped on a shot its fire() did not get
} dt_scanlight_state_t;

/** One shot per step: the light is set to the step's levels, then the camera is fired: through the
 * light's jack, or by @p fire when it is set. */
typedef struct dt_scanlight_sequence_t
{
  const uint8_t (*steps)[DT_SCANLIGHT_CHANNELS];
  int n_steps;
  int pre_ms;     // from the levels to the pulse: the LEDs settle
  int pulse_ms;   // how long the shutter contact is closed, 10 to 2550, in steps of 10
  int post_ms;    // from the end of the pulse, or the shot fire() waited for, to the next step
  uint8_t end[DT_SCANLIGHT_CHANNELS];  // the levels left once the sequence ends or is cancelled
  gboolean focus; // hold the focus contact (half-press) through the sequence
  // Fires the camera another way, over its USB for one, and returns once its shot is in: then the
  // jack is not used, nor pulse_ms. Called on the sequence's thread. FALSE stops the sequence.
  gboolean (*fire)(void);
} dt_scanlight_sequence_t;

/** @brief What a board with hardware id @p hw_version can do, as the web app decides it. An
 * unknown id gets what every board but the scanlight v2/v3 has: white, shutter, telemetry.
 * @return a mask of dt_scanlight_feature_t. */
uint32_t dt_scanlight_features(const int hw_version);

/** @brief Whether the supply lets the LEDs light, from the last voltage and the thresholds of the
 * light's firmware: they changed after v1.0.0. */
dt_scanlight_supply_t dt_scanlight_supply(const dt_scanlight_state_t *state);

/** @brief The LED temperature at which firmware @p fw_version switches the LEDs off, in m°C;
 * 0 when it does not: v1.0.0. */
int32_t dt_scanlight_cutoff_mdegc(const int fw_version);

/** @brief The board's product name, untranslated; NULL for an id this code does not know. */
const char *dt_scanlight_hardware_name(const int hw_version);

/** @brief The firmware's release name, "v1.2.0"; NULL for an id this code does not know. */
const char *dt_scanlight_firmware_name(const int fw_version);

/** @brief The serial ports the light may be on: `/dev/ttyACM*` on Linux, `/dev/cu.usbmodem*` on
 * macOS, `COMn` on Windows. Only dt_scanlight_open() tells which one is the light.
 * @return a list of newly allocated paths; free with g_list_free_full(list, g_free). */
GList *dt_scanlight_list_ports(void);

/** @brief Open @p path and ask the light its version; succeed only once it answers, within 1.5 s.
 * The port is held exclusively until dt_scanlight_close(). */
dt_scanlight_error_t dt_scanlight_open(const char *path, dt_scanlight_t **light);

/** @brief Stop a running sequence, leaving its end levels, and release the port. The LEDs keep
 * the state they were last sent. A sequence waiting in its fire() is waited for. */
void dt_scanlight_close(dt_scanlight_t *light);

/** @brief Copy what the light last said. Any thread. */
void dt_scanlight_get_state(dt_scanlight_t *light, dt_scanlight_state_t *state);

/** @brief Light the LEDs at @p levels, 0 to 255. The light refuses white or infrared together
 * with red, green or blue, and caps the power its supply cannot give.
 * @param save_default also write red, green and blue to its flash, as what its button lights. */
dt_scanlight_error_t dt_scanlight_set_color(dt_scanlight_t *light, const uint8_t levels[DT_SCANLIGHT_CHANNELS],
                                            const gboolean save_default);

/** @brief Ask the light again for the settings in its flash, its default R, G, B and its trim:
 * their answers update the state. dt_scanlight_open() asks them once. */
dt_scanlight_error_t dt_scanlight_request_settings(dt_scanlight_t *light);

/** @brief Close the shutter contact for @p ms, rounded to 10 ms, 10 to 2550. */
dt_scanlight_error_t dt_scanlight_shutter_pulse(dt_scanlight_t *light, const int ms);

/** @brief Write the balance of the two halves of the panel, -127 to 127 for R, G, B and W, to the
 * light's flash. Big scanlight only. */
dt_scanlight_error_t dt_scanlight_set_trim(dt_scanlight_t *light, const int8_t trim[4]);

/** @brief Start @p sequence on a thread of its own and return. The steps are copied. A write that
 * fails stops it and sets dt_scanlight_state_t.lost: the shots after it are not taken.
 * @return DT_SCANLIGHT_ERROR_RUNNING while another sequence runs. */
dt_scanlight_error_t dt_scanlight_run_sequence(dt_scanlight_t *light, const dt_scanlight_sequence_t *sequence);

/** @brief Stop the running sequence before its next command; it still sends its end levels. */
void dt_scanlight_cancel_sequence(dt_scanlight_t *light);

#endif

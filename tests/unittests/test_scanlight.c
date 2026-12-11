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

/** What common/scanlight.c sends a scanlight, and what it makes of what the light sends back.
 *
 * The light is played by a thread on the master side of a pseudo-terminal, whose slave is the
 * "serial port" dt_scanlight_open() is given: it records every packet with the time it came in,
 * and answers the requests as the firmware does (automation/firmware_bsl1/protocol.c). Those
 * cases are POSIX only: Windows has no pseudo-terminal to open as a COM port. The features, the
 * supply thresholds and the names need no light, and run everywhere.
 *
 * Checked against the defects, one at a time: the halves of the version word swapped fails
 * _open_reads_the_versions_and_the_settings(); a cancelled sequence not sending its end levels
 * fails _cancel_skips_the_shot_and_leaves_the_end_levels(); a second sequence let in while one
 * runs fails _sequence_takes_one_shot_per_step_in_order().
 */

// posix_openpt() and its siblings are XSI: glibc declares them only on request. macOS does
// unasked, and ignores the macro.
#define _GNU_SOURCE

#include "common/scanlight.h"

#include <glib.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
// cmocka.h declares `extern jmp_buf global_expect_assert_env' at file scope without including
// <setjmp.h> itself. Same suppression as test_pipe_cache_policy.c, and for the same reason.
#include <setjmp.h>  // NOLINT(misc-include-cleaner)
#include <cmocka.h>

#ifdef _WIN32
#include "win/main_wrapper.h"
#else
#include <fcntl.h>
#include <stdlib.h>
#include <sys/select.h>
#include <unistd.h>

typedef struct packet_t
{
  gint64 time;
  uint8_t header;
  uint8_t length;
  uint8_t data[8];
} packet_t;

typedef struct fake_light_t
{
  int master;
  char *path;
  gint answer;        // answer the version request, as a light does; set before the light is opened
  gint stop;
  GThread *thread;
  GAsyncQueue *packets;  // packet_t *, as they came in
} fake_light_t;

static fake_light_t _fake;

static void _fake_write(const uint8_t *bytes, const size_t size)
{
  assert_int_equal(write(_fake.master, bytes, size), (ssize_t)size);
}

/** The answers of the firmware, each preceded by what a reader must skip or reassemble: junk
 * before the start byte, and a telemetry packet cut in two writes. */
static void _fake_answer(const packet_t *packet)
{
  if(!g_atomic_int_get(&_fake.answer)) return;
  if(packet->header == 2)  // GET_FW_VERSION: firmware 3 on hardware 0, as main.c packs them
  {
    const uint8_t junk[] = { 0x41, 0x54, 0x0D, 0xFE, 0x02 };  // "AT\r" a modem prober sends, then half a packet
    _fake_write(junk, sizeof(junk));
    g_usleep(20000);
    const uint8_t vbus_rest[] = { 0x04, 0x00, 0x00, 0x23, 0x28 };  // the other half: 9000 mV
    _fake_write(vbus_rest, sizeof(vbus_rest));
    const uint8_t version[] = { 0xFE, 3, 4, 0x00, 0x00, 0x00, 0x03 };
    _fake_write(version, sizeof(version));
  }
  else if(packet->header == 1)  // GET_DEFAULT_RGB
  {
    const uint8_t rgb[] = { 0xFE, 4, 3, 200, 150, 100 };
    _fake_write(rgb, sizeof(rgb));
  }
  else if(packet->header == 6)  // GET_TRIM
  {
    const uint8_t trim[] = { 0xFE, 5, 4, 0, 0xFF, 2, 17 };
    _fake_write(trim, sizeof(trim));
  }
}

static gpointer _fake_run(gpointer user_data __attribute__((unused)))
{
  uint8_t packet[3 + 128];
  int index = 0;
  while(!g_atomic_int_get(&_fake.stop))
  {
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(_fake.master, &readable);
    struct timeval timeout = { 0, 20000 };
    if(select(_fake.master + 1, &readable, NULL, NULL, &timeout) <= 0) continue;
    uint8_t byte;
    if(read(_fake.master, &byte, 1) != 1) break;
    if(index == 0 && byte != 0xFE) continue;
    packet[index++] = byte;
    if(index >= 3 && index == 3 + packet[2])
    {
      packet_t *p = g_new0(packet_t, 1);
      p->time = g_get_monotonic_time();
      p->header = packet[1];
      p->length = packet[2];
      memcpy(p->data, packet + 3, MIN(packet[2], sizeof(p->data)));
      _fake_answer(p);
      g_async_queue_push(_fake.packets, p);
      index = 0;
    }
  }
  return NULL;
}

static int _setup(void **state __attribute__((unused)))
{
  _fake.master = posix_openpt(O_RDWR | O_NOCTTY);
  if(_fake.master < 0 || grantpt(_fake.master) != 0 || unlockpt(_fake.master) != 0) return -1;
  _fake.path = g_strdup(ptsname(_fake.master));
  g_atomic_int_set(&_fake.answer, TRUE);
  _fake.stop = FALSE;
  _fake.packets = g_async_queue_new_full(g_free);
  _fake.thread = g_thread_new("fake scanlight", _fake_run, NULL);
  return 0;
}

static int _teardown(void **state __attribute__((unused)))
{
  g_atomic_int_set(&_fake.stop, TRUE);
  if(_fake.thread) g_thread_join(_fake.thread);
  if(_fake.master >= 0) close(_fake.master);
  g_async_queue_unref(_fake.packets);
  g_free(_fake.path);
  return 0;
}

/** The next packet the light received, waiting up to @p ms for it; NULL if none came. */
static packet_t *_next(const int ms)
{
  return g_async_queue_timeout_pop(_fake.packets, (guint64)ms * 1000);
}

static void _expect(packet_t *p, const uint8_t header, const uint8_t length)
{
  assert_non_null(p);
  assert_int_equal(p->header, header);
  assert_int_equal(p->length, length);
}

static void _open_reads_the_versions_and_the_settings(void **state __attribute__((unused)))
{
  dt_scanlight_t *light = NULL;
  assert_int_equal(dt_scanlight_open(_fake.path, &light), DT_SCANLIGHT_OK);

  packet_t *version = _next(500);
  packet_t *rgb = _next(500);
  packet_t *trim = _next(500);
  _expect(version, 2, 0);
  _expect(rgb, 1, 0);
  _expect(trim, 6, 0);  // asked because hardware 0 is a big scanlight

  dt_scanlight_state_t s;
  const gint64 deadline = g_get_monotonic_time() + G_TIME_SPAN_SECOND;
  do
  {
    g_usleep(10000);
    dt_scanlight_get_state(light, &s);
  } while(!(s.has_default_rgb && s.has_trim) && g_get_monotonic_time() < deadline);

  assert_int_equal(s.fw_version, 3);
  assert_int_equal(s.hw_version, DT_SCANLIGHT_HW_BIG_V1);
  assert_int_equal(s.vbus_mv, 9000);  // reassembled across the junk and the two writes
  assert_int_equal(s.led_temp_mdegc, G_MININT32);
  assert_true(s.has_default_rgb);
  assert_memory_equal(s.default_rgb, ((uint8_t[]){ 200, 150, 100 }), 3);
  assert_true(s.has_trim);
  assert_memory_equal(s.trim, ((int8_t[]){ 0, -1, 2, 17 }), 4);
  assert_false(s.lost);

  dt_scanlight_close(light);
  g_free(version);
  g_free(rgb);
  g_free(trim);
}

static void _open_fails_when_nothing_answers(void **state __attribute__((unused)))
{
  g_atomic_int_set(&_fake.answer, FALSE);
  dt_scanlight_t *light = NULL;
  const gint64 start = g_get_monotonic_time();
  assert_int_equal(dt_scanlight_open(_fake.path, &light), DT_SCANLIGHT_ERROR_NO_ANSWER);
  assert_true(g_get_monotonic_time() - start >= 1400 * G_TIME_SPAN_MILLISECOND);
  assert_null(light);
}

static dt_scanlight_t *_open_and_drain(void)
{
  dt_scanlight_t *light = NULL;
  assert_int_equal(dt_scanlight_open(_fake.path, &light), DT_SCANLIGHT_OK);
  for(int i = 0; i < 3; i++) g_free(_next(500));
  return light;
}

static const uint8_t _rgb_steps[3][DT_SCANLIGHT_CHANNELS] = {
  { 10, 0, 0, 0, 0 }, { 0, 20, 0, 0, 0 }, { 0, 0, 30, 0, 0 } };

static void _sequence_takes_one_shot_per_step_in_order(void **state __attribute__((unused)))
{
  dt_scanlight_t *light = _open_and_drain();
  const dt_scanlight_sequence_t sequence = { .steps = _rgb_steps, .n_steps = 3,
                                             .pre_ms = 40, .pulse_ms = 24, .post_ms = 60,
                                             .end = { 0, 0, 0, 0, 0 }, .focus = TRUE };
  assert_int_equal(dt_scanlight_run_sequence(light, &sequence), DT_SCANLIGHT_OK);
  assert_int_equal(dt_scanlight_run_sequence(light, &sequence), DT_SCANLIGHT_ERROR_RUNNING);

  gint64 previous_pulse = 0;
  for(int step = 0; step < 3; step++)
  {
    packet_t *color = _next(1000);
    packet_t *focus = _next(1000);
    packet_t *pulse = _next(1000);
    _expect(color, 0, 6);
    assert_memory_equal(color->data, _rgb_steps[step], DT_SCANLIGHT_CHANNELS);
    assert_int_equal(color->data[5], 0);  // never written to the flash
    _expect(focus, 7, 1);
    assert_int_equal(focus->data[0], 1);
    _expect(pulse, 3, 1);
    assert_int_equal(pulse->data[0], 2);  // 24 ms, rounded to 10 ms steps
    // Measured where the fake reads them, which can only shorten a gap by its own lateness.
    assert_true(pulse->time - color->time >= 30 * G_TIME_SPAN_MILLISECOND);
    if(step) assert_true(color->time - previous_pulse >= 70 * G_TIME_SPAN_MILLISECOND);
    previous_pulse = pulse->time;
    g_free(color);
    g_free(focus);
    g_free(pulse);
  }
  packet_t *end = _next(1000);
  packet_t *release = _next(1000);
  _expect(end, 0, 6);
  assert_memory_equal(end->data, sequence.end, DT_SCANLIGHT_CHANNELS);
  _expect(release, 7, 1);
  assert_int_equal(release->data[0], 0);
  g_free(end);
  g_free(release);

  dt_scanlight_state_t s;
  const gint64 deadline = g_get_monotonic_time() + G_TIME_SPAN_SECOND;
  do
  {
    g_usleep(5000);
    dt_scanlight_get_state(light, &s);
  } while(s.sequence_running && g_get_monotonic_time() < deadline);
  assert_false(s.sequence_running);
  assert_int_equal(s.sequence_shots, 3);
  // A finished sequence leaves room for the next.
  assert_int_equal(dt_scanlight_run_sequence(light, &sequence), DT_SCANLIGHT_OK);
  dt_scanlight_close(light);
}

static void _cancel_skips_the_shot_and_leaves_the_end_levels(void **state __attribute__((unused)))
{
  dt_scanlight_t *light = _open_and_drain();
  const dt_scanlight_sequence_t sequence = { .steps = _rgb_steps, .n_steps = 3,
                                             .pre_ms = 5000, .pulse_ms = 100, .post_ms = 1000,
                                             .end = { 255, 255, 255, 0, 0 }, .focus = FALSE };
  assert_int_equal(dt_scanlight_run_sequence(light, &sequence), DT_SCANLIGHT_OK);
  packet_t *first = _next(1000);
  _expect(first, 0, 6);
  dt_scanlight_cancel_sequence(light);
  packet_t *end = _next(500);  // well before the 5 s of the pre-delay
  _expect(end, 0, 6);
  assert_memory_equal(end->data, sequence.end, DT_SCANLIGHT_CHANNELS);
  assert_null(_next(200));  // no pulse, no focus
  dt_scanlight_state_t s;
  dt_scanlight_get_state(light, &s);
  assert_false(s.sequence_running);
  assert_int_equal(s.sequence_shots, 0);
  dt_scanlight_close(light);
  g_free(first);
  g_free(end);
}

static void _unplugging_marks_the_light_lost(void **state __attribute__((unused)))
{
  dt_scanlight_t *light = _open_and_drain();
  g_atomic_int_set(&_fake.stop, TRUE);
  g_thread_join(_fake.thread);
  _fake.thread = NULL;
  close(_fake.master);  // the slave now reads EIO, as a ttyACM once unplugged
  _fake.master = -1;

  dt_scanlight_state_t s;
  const gint64 deadline = g_get_monotonic_time() + G_TIME_SPAN_SECOND;
  do
  {
    g_usleep(10000);
    dt_scanlight_get_state(light, &s);
  } while(!s.lost && g_get_monotonic_time() < deadline);
  assert_true(s.lost);
  assert_int_equal(dt_scanlight_shutter_pulse(light, 100), DT_SCANLIGHT_ERROR_WRITE);
  dt_scanlight_close(light);
}
#endif

static dt_scanlight_supply_t _supply(const int hw, const int fw, const int32_t vbus_mv)
{
  const dt_scanlight_state_t state = { .hw_version = hw, .fw_version = fw, .vbus_mv = vbus_mv };
  return dt_scanlight_supply(&state);
}

static void _supply_follows_the_thresholds_of_each_firmware(void **state __attribute__((unused)))
{
  // v1.0.0: off below 4.0 V, capped up to 8.0 V.
  assert_int_equal(_supply(DT_SCANLIGHT_HW_BIG_V1, 0, 3999), DT_SCANLIGHT_SUPPLY_NONE);
  assert_int_equal(_supply(DT_SCANLIGHT_HW_BIG_V1, 0, 4100), DT_SCANLIGHT_SUPPLY_REDUCED);
  assert_int_equal(_supply(DT_SCANLIGHT_HW_BIG_V1, 0, 8000), DT_SCANLIGHT_SUPPLY_REDUCED);
  assert_int_equal(_supply(DT_SCANLIGHT_HW_BIG_V1, 0, 8001), DT_SCANLIGHT_SUPPLY_FULL);
  // Since v1.1.0: off below 4.4 V, capped up to 7.8 V.
  assert_int_equal(_supply(DT_SCANLIGHT_HW_BIG_V1, 2, 4100), DT_SCANLIGHT_SUPPLY_NONE);
  assert_int_equal(_supply(DT_SCANLIGHT_HW_BIG_V1_1, 3, 7800), DT_SCANLIGHT_SUPPLY_REDUCED);
  assert_int_equal(_supply(DT_SCANLIGHT_HW_BIG_V1, 2, 7801), DT_SCANLIGHT_SUPPLY_FULL);
  // A scanlight v4 is never capped; a v2/v3 reports nothing; nor does a light not heard yet.
  assert_int_equal(_supply(DT_SCANLIGHT_HW_V4A, 2, 5000), DT_SCANLIGHT_SUPPLY_FULL);
  assert_int_equal(_supply(DT_SCANLIGHT_HW_V4B, 2, 4000), DT_SCANLIGHT_SUPPLY_NONE);
  assert_int_equal(_supply(DT_SCANLIGHT_HW_V2_V3, 2, 9000), DT_SCANLIGHT_SUPPLY_UNKNOWN);
  assert_int_equal(_supply(DT_SCANLIGHT_HW_BIG_V1, 2, G_MININT32), DT_SCANLIGHT_SUPPLY_UNKNOWN);
}

static void _features_and_names_follow_the_ids(void **state __attribute__((unused)))
{
  const uint32_t big = dt_scanlight_features(DT_SCANLIGHT_HW_BIG_V1);
  assert_true(big & DT_SCANLIGHT_FEATURE_IR);
  assert_true(big & DT_SCANLIGHT_FEATURE_TRIM);
  assert_false(big & DT_SCANLIGHT_FEATURE_FOCUS);
  assert_true(dt_scanlight_features(DT_SCANLIGHT_HW_BIG_V1_1) & DT_SCANLIGHT_FEATURE_FOCUS);
  assert_int_equal(dt_scanlight_features(DT_SCANLIGHT_HW_V2_V3), 0);
  assert_int_equal(dt_scanlight_features(9), DT_SCANLIGHT_FEATURE_WHITE | DT_SCANLIGHT_FEATURE_SHUTTER
                                                 | DT_SCANLIGHT_FEATURE_TELEMETRY);
  assert_string_equal(dt_scanlight_hardware_name(DT_SCANLIGHT_HW_BIG_V1), "big scanlight v1");
  assert_null(dt_scanlight_hardware_name(5));
  assert_null(dt_scanlight_hardware_name(-1));
  assert_string_equal(dt_scanlight_firmware_name(2), "v1.2.0");
  assert_null(dt_scanlight_firmware_name(4));
  assert_int_equal(dt_scanlight_cutoff_mdegc(0), 0);
  assert_int_equal(dt_scanlight_cutoff_mdegc(2), 80000);
}

int main(int argc, char *argv[])
{
  const struct CMUnitTest tests[] = {
    cmocka_unit_test(_supply_follows_the_thresholds_of_each_firmware),
    cmocka_unit_test(_features_and_names_follow_the_ids),
#ifndef _WIN32
    cmocka_unit_test_setup_teardown(_open_reads_the_versions_and_the_settings, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_open_fails_when_nothing_answers, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_sequence_takes_one_shot_per_step_in_order, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_cancel_skips_the_shot_and_leaves_the_end_levels, _setup, _teardown),
    cmocka_unit_test_setup_teardown(_unplugging_marks_the_light_lost, _setup, _teardown),
#endif
  };
  return cmocka_run_group_tests(tests, NULL, NULL);
}

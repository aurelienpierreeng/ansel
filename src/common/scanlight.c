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

/** The protocol is that of the light's firmware (jackw01/scanlight, automation/firmware_bsl1,
 * MIT): packets of a start byte, a header, a length and up to 128 data bytes, no checksum, no
 * acknowledgement. Rewritten here from its description and its sources, not copied. */

#include "common/scanlight.h"
#include "common/logging.h"
#include "system/macros.h"
#include "system/mem_alloc.h"

#include <string.h>

#ifdef _WIN32
#include <windows.h>     // conditional-ok: the Windows serial port, used only in the _WIN32 branches below
#else
#include <errno.h>       // conditional-ok: the POSIX serial port, used only in the #else branches below
#include <fcntl.h>       // conditional-ok: idem
#include <sys/ioctl.h>   // conditional-ok: idem
#include <sys/select.h>  // conditional-ok: idem
#include <termios.h>     // conditional-ok: idem
#include <unistd.h>      // conditional-ok: idem
#endif

#define SCANLIGHT_START 0xFE
#define SCANLIGHT_MAX_DATA 128
#define SCANLIGHT_ANSWER_US (1500 * G_TIME_SPAN_MILLISECOND)

enum
{
  H2D_SET_COLOR = 0,
  H2D_GET_DEFAULT_RGB = 1,
  H2D_GET_FW_VERSION = 2,
  H2D_SHUTTER_PULSE = 3,
  H2D_SET_TRIM = 5,
  H2D_GET_TRIM = 6,
  H2D_SET_FOCUS = 7
};

enum
{
  D2H_LED_TEMP = 1,
  D2H_VBUS = 2,
  D2H_FW_VERSION = 3,
  D2H_DEFAULT_RGB = 4,
  D2H_TRIM = 5
};

struct dt_scanlight_t
{
  char *path;
#ifdef _WIN32
  HANDLE port;
#else
  int fd;
#endif
  GThread *reader;
  GThread *sequencer;
  GMutex write_lock;              // one packet at a time on the port
  GMutex lock;                    // everything below
  GCond changed;                  // a packet came in, or stop/cancel was asked
  gboolean stop;
  gboolean cancel;
  dt_scanlight_state_t state;
  dt_scanlight_sequence_t sequence;  // the running one; its steps are owned here
};

GList *dt_scanlight_list_ports(void)
{
  GList *ports = NULL;
#ifdef _WIN32
  // Every DOS device name, NUL-separated; the serial ports are the COMn among them.
  DWORD size = 65536;
  char *names = g_malloc(size);
  if(QueryDosDeviceA(NULL, names, size))
  {
    for(const char *name = names; *name; name += strlen(name) + 1)
      if(g_str_has_prefix(name, "COM") && g_ascii_isdigit(name[3])) ports = g_list_prepend(ports, g_strdup(name));
  }
  dt_free(names);
#else
#ifdef __APPLE__
  const char *prefix = "cu.usbmodem";  // the call-out device: tty.* waits for carrier on open
#else
  const char *prefix = "ttyACM";
#endif
  GDir *dir = g_dir_open("/dev", 0, NULL);
  if(IS_NULL_PTR(dir)) return NULL;
  const char *name;
  while((name = g_dir_read_name(dir)))
    if(g_str_has_prefix(name, prefix)) ports = g_list_prepend(ports, g_build_filename("/dev", name, NULL));
  g_dir_close(dir);
#endif
  return g_list_sort(ports, (GCompareFunc)g_strcmp0);
}

static dt_scanlight_error_t _send(dt_scanlight_t *light, const uint8_t header, const uint8_t *data, const uint8_t length)
{
  uint8_t packet[3 + SCANLIGHT_MAX_DATA] = { SCANLIGHT_START, header, length };
  if(length) memcpy(packet + 3, data, length);
  const size_t size = 3 + length;

  g_mutex_lock(&light->write_lock);
#ifdef _WIN32
  DWORD written = 0;
  const gboolean ok = WriteFile(light->port, packet, (DWORD)size, &written, NULL) && written == size;
#else
  size_t written = 0;
  while(written < size)
  {
    const ssize_t n = write(light->fd, packet + written, size - written);
    if(n < 0 && errno == EINTR) continue;
    if(n <= 0) break;
    written += n;
  }
  const gboolean ok = written == size;
#endif
  g_mutex_unlock(&light->write_lock);
  if(ok) return DT_SCANLIGHT_OK;

  // Taken after the write lock is released: the two are never nested.
  g_mutex_lock(&light->lock);
  light->state.lost = TRUE;
  g_cond_broadcast(&light->changed);
  g_mutex_unlock(&light->lock);
  return DT_SCANLIGHT_ERROR_WRITE;
}

static int32_t _be32(const uint8_t *data)
{
  return (int32_t)((uint32_t)data[0] << 24 | (uint32_t)data[1] << 16 | (uint32_t)data[2] << 8 | data[3]);
}

static void _store_packet(dt_scanlight_t *light, const uint8_t header, const uint8_t *data, const uint8_t length)
{
  g_mutex_lock(&light->lock);
  dt_scanlight_state_t *state = &light->state;
  if((header == D2H_LED_TEMP || header == D2H_VBUS || header == D2H_FW_VERSION) && length == 4)
  {
    const int32_t value = _be32(data);
    if(header == D2H_LED_TEMP) state->led_temp_mdegc = value;
    else if(header == D2H_VBUS) state->vbus_mv = value;
    else
    {
      // One big-endian word, FW_VERSION_ID + (HW_VERSION_ID << 16), as main.c sends it and the
      // web app reads it; the protocol document puts the two halves the other way round.
      // Firmware v1.0.0 sends its id alone, 0, which reads as hardware 0: the only board it ran on.
      state->fw_version = (uint32_t)value & 0xFFFF;
      state->hw_version = (uint32_t)value >> 16;
    }
  }
  else if(header == D2H_DEFAULT_RGB && length == 3)
  {
    memcpy(state->default_rgb, data, 3);
    state->has_default_rgb = TRUE;
  }
  else if(header == D2H_TRIM && length == 4)
  {
    memcpy(state->trim, data, 4);
    state->has_trim = TRUE;
  }
  g_cond_broadcast(&light->changed);
  g_mutex_unlock(&light->lock);
}

/* The parser restarts on the next start byte after anything it cannot read, as the firmware's own
 * does; a lost byte costs one packet, and telemetry repeats every 200 ms. */
static gpointer _reader(gpointer user_data)
{
  dt_scanlight_t *light = (dt_scanlight_t *)user_data;
  uint8_t packet[3 + SCANLIGHT_MAX_DATA];
  int index = 0;
  gboolean lost = FALSE;

  while(!g_atomic_int_get(&light->stop) && !lost)
  {
    uint8_t buffer[256];
#ifdef _WIN32
    DWORD n = 0;
    lost = !ReadFile(light->port, buffer, sizeof(buffer), &n, NULL);
#else
    fd_set readable;
    FD_ZERO(&readable);
    FD_SET(light->fd, &readable);
    struct timeval timeout = { 0, 100000 };  // to see stop; select(), as poll() fails on macOS ttys
    const int ready = select(light->fd + 1, &readable, NULL, NULL, &timeout);
    if(ready <= 0)
    {
      lost = ready < 0 && errno != EINTR;
      continue;
    }
    const ssize_t n = read(light->fd, buffer, sizeof(buffer));
    // Readable, then nothing or an error: the device went away (EIO once unplugged).
    lost = n <= 0 && !(n < 0 && (errno == EINTR || errno == EAGAIN));
#endif
    for(ssize_t i = 0; !lost && i < (ssize_t)n; i++)
    {
      if(index == 0 && buffer[i] != SCANLIGHT_START) continue;
      packet[index++] = buffer[i];
      if(index == 3 && packet[2] > SCANLIGHT_MAX_DATA) index = 0;
      if(index >= 3 && index == 3 + packet[2])
      {
        _store_packet(light, packet[1], packet + 3, packet[2]);
        index = 0;
      }
    }
  }

  if(lost)
  {
    dt_print(DT_DEBUG_CONTROL, "[scanlight] %s stopped answering\n", light->path);
    g_mutex_lock(&light->lock);
    light->state.lost = TRUE;
    g_cond_broadcast(&light->changed);
    g_mutex_unlock(&light->lock);
  }
  return NULL;
}

#ifdef _WIN32
static dt_scanlight_error_t _open_port(dt_scanlight_t *light)
{
  // \\.\COMn: the plain name only reaches COM1 to COM9.
  char *device = g_strconcat("\\\\.\\", light->path, NULL);
  light->port = CreateFileA(device, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
  dt_free(device);
  if(light->port == INVALID_HANDLE_VALUE)
    return GetLastError() == ERROR_ACCESS_DENIED ? DT_SCANLIGHT_ERROR_BUSY : DT_SCANLIGHT_ERROR_OPEN;

  DCB dcb = { .DCBlength = sizeof(DCB) };
  GetCommState(light->port, &dcb);
  dcb.BaudRate = 115200;  // ignored by a USB CDC device; set as the web app does
  dcb.ByteSize = 8;
  dcb.Parity = NOPARITY;
  dcb.StopBits = ONESTOPBIT;
  dcb.fBinary = TRUE;
  dcb.fParity = FALSE;
  dcb.fOutxCtsFlow = FALSE;
  dcb.fOutxDsrFlow = FALSE;
  dcb.fOutX = FALSE;
  dcb.fInX = FALSE;
  dcb.fDtrControl = DTR_CONTROL_ENABLE;
  dcb.fRtsControl = RTS_CONTROL_ENABLE;
  // A synchronous handle runs one I/O at a time: a write waits for the reader's ReadFile to time
  // out. 10 ms, one tick of the firmware, bounds what that delays a shutter pulse.
  COMMTIMEOUTS timeouts = { .ReadIntervalTimeout = MAXDWORD,
                            .ReadTotalTimeoutMultiplier = MAXDWORD,
                            .ReadTotalTimeoutConstant = 10,
                            .WriteTotalTimeoutConstant = 1000 };
  if(!SetCommState(light->port, &dcb) || !SetCommTimeouts(light->port, &timeouts))
  {
    CloseHandle(light->port);
    return DT_SCANLIGHT_ERROR_OPEN;
  }
  PurgeComm(light->port, PURGE_RXCLEAR | PURGE_TXCLEAR);
  return DT_SCANLIGHT_OK;
}
#else
static dt_scanlight_error_t _open_port(dt_scanlight_t *light)
{
  // O_NONBLOCK so that open() does not wait for a carrier; cleared below.
  light->fd = open(light->path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
  if(light->fd < 0) return errno == EBUSY ? DT_SCANLIGHT_ERROR_BUSY : DT_SCANLIGHT_ERROR_OPEN;

  struct termios tio;
  if(ioctl(light->fd, TIOCEXCL) != 0 || tcgetattr(light->fd, &tio) != 0)
  {
    close(light->fd);
    return DT_SCANLIGHT_ERROR_OPEN;
  }
  cfmakeraw(&tio);
  cfsetispeed(&tio, B115200);  // ignored by a USB CDC device; set as the web app does
  cfsetospeed(&tio, B115200);
  tio.c_cflag |= CLOCAL | CREAD;
  tio.c_cc[VMIN] = 0;
  tio.c_cc[VTIME] = 0;
  if(tcsetattr(light->fd, TCSANOW, &tio) != 0 || fcntl(light->fd, F_SETFL, 0) != 0)
  {
    close(light->fd);
    return DT_SCANLIGHT_ERROR_OPEN;
  }
  // The web app raises both lines; a pseudo-terminal has neither, hence no check.
  const int lines = TIOCM_DTR | TIOCM_RTS;
  ioctl(light->fd, TIOCMBIS, &lines);
  tcflush(light->fd, TCIOFLUSH);
  return DT_SCANLIGHT_OK;
}
#endif

static void _close_port(dt_scanlight_t *light)
{
#ifdef _WIN32
  CloseHandle(light->port);
#else
  close(light->fd);
#endif
}

void dt_scanlight_close(dt_scanlight_t *light)
{
  g_mutex_lock(&light->lock);
  light->cancel = TRUE;
  g_cond_broadcast(&light->changed);
  g_mutex_unlock(&light->lock);
  if(light->sequencer) g_thread_join(light->sequencer);

  g_atomic_int_set(&light->stop, TRUE);
  g_thread_join(light->reader);
  _close_port(light);

  dt_free(light->sequence.steps);
  g_mutex_clear(&light->write_lock);
  g_mutex_clear(&light->lock);
  g_cond_clear(&light->changed);
  dt_free(light->path);
  dt_free(light);
}

dt_scanlight_error_t dt_scanlight_open(const char *path, dt_scanlight_t **light)
{
  dt_scanlight_t *l = g_new0(dt_scanlight_t, 1);
  l->path = g_strdup(path);
  const dt_scanlight_error_t opened = _open_port(l);
  if(opened != DT_SCANLIGHT_OK)
  {
    dt_free(l->path);
    dt_free(l);
    return opened;
  }

  g_mutex_init(&l->write_lock);
  g_mutex_init(&l->lock);
  g_cond_init(&l->changed);
  l->state = (dt_scanlight_state_t){ .fw_version = -1, .hw_version = -1,
                                     .vbus_mv = G_MININT32, .led_temp_mdegc = G_MININT32 };
  l->reader = g_thread_new("scanlight", _reader, l);

  // The web app's handshake: nothing else on a serial port answers this packet with its own.
  dt_scanlight_error_t error = _send(l, H2D_GET_FW_VERSION, NULL, 0);
  const gint64 deadline = g_get_monotonic_time() + SCANLIGHT_ANSWER_US;
  g_mutex_lock(&l->lock);
  while(!error && l->state.fw_version < 0 && !l->state.lost)
    if(!g_cond_wait_until(&l->changed, &l->lock, deadline)) break;
  if(!error && l->state.fw_version < 0) error = DT_SCANLIGHT_ERROR_NO_ANSWER;
  const int hw = l->state.hw_version;
  const int fw = l->state.fw_version;
  g_mutex_unlock(&l->lock);

  if(!error) error = dt_scanlight_request_settings(l);
  if(error)
  {
    dt_scanlight_close(l);
    return error;
  }

  dt_print(DT_DEBUG_CONTROL, "[scanlight] %s: firmware %d, hardware %d\n", path, fw, hw);
  *light = l;
  return DT_SCANLIGHT_OK;
}

void dt_scanlight_get_state(dt_scanlight_t *light, dt_scanlight_state_t *state)
{
  g_mutex_lock(&light->lock);
  *state = light->state;
  g_mutex_unlock(&light->lock);
}

dt_scanlight_error_t dt_scanlight_set_color(dt_scanlight_t *light, const uint8_t levels[DT_SCANLIGHT_CHANNELS],
                                            const gboolean save_default)
{
  uint8_t data[DT_SCANLIGHT_CHANNELS + 1];
  memcpy(data, levels, DT_SCANLIGHT_CHANNELS);
  data[DT_SCANLIGHT_CHANNELS] = save_default ? 1 : 0;
  return _send(light, H2D_SET_COLOR, data, sizeof(data));
}

dt_scanlight_error_t dt_scanlight_request_settings(dt_scanlight_t *light)
{
  g_mutex_lock(&light->lock);
  const int hw = light->state.hw_version;
  g_mutex_unlock(&light->lock);

  // The web app asks the trim only of the boards that have one; so do we.
  dt_scanlight_error_t error = _send(light, H2D_GET_DEFAULT_RGB, NULL, 0);
  if(!error && (dt_scanlight_features(hw) & DT_SCANLIGHT_FEATURE_TRIM)) error = _send(light, H2D_GET_TRIM, NULL, 0);
  return error;
}

dt_scanlight_error_t dt_scanlight_shutter_pulse(dt_scanlight_t *light, const int ms)
{
  const uint8_t ticks = CLAMP((ms + 5) / 10, 1, 255);
  return _send(light, H2D_SHUTTER_PULSE, &ticks, 1);
}

dt_scanlight_error_t dt_scanlight_set_trim(dt_scanlight_t *light, const int8_t trim[4])
{
  return _send(light, H2D_SET_TRIM, (const uint8_t *)trim, 4);
}

/** Wait @p ms, or less if the sequence is cancelled. @return TRUE once cancelled. */
static gboolean _sequence_wait(dt_scanlight_t *light, const int ms)
{
  const gint64 deadline = g_get_monotonic_time() + (gint64)ms * G_TIME_SPAN_MILLISECOND;
  g_mutex_lock(&light->lock);
  while(!light->cancel && g_cond_wait_until(&light->changed, &light->lock, deadline))
    ;
  const gboolean cancelled = light->cancel;
  g_mutex_unlock(&light->lock);
  return cancelled;
}

/** One step of the running sequence: its colour, the wait before the shot, the shot, by the camera or
 * by the light's own shutter pulse, and the wait after it.
 * @return whether the sequence goes on; a failure of the light is left in @p error. */
static gboolean _sequence_step(dt_scanlight_t *light, const int step, dt_scanlight_error_t *error)
{
  const dt_scanlight_sequence_t *sequence = &light->sequence;
  if(_sequence_wait(light, 0)) return FALSE;
  *error = dt_scanlight_set_color(light, sequence->steps[step], FALSE);
  if(!*error && sequence->focus) *error = _send(light, H2D_SET_FOCUS, (const uint8_t[]){ 1 }, 1);
  if(*error || _sequence_wait(light, sequence->pre_ms)) return FALSE;

  if(sequence->fire)
  {
    // Its own wait covers the exposure: once the shot is in, the light can change.
    const gboolean taken = sequence->fire();
    g_mutex_lock(&light->lock);
    if(taken)
      light->state.sequence_shots++;
    else
      light->state.sequence_failed = TRUE;
    g_mutex_unlock(&light->lock);
    dt_print(DT_DEBUG_CONTROL, "[scanlight] step %d: %s\n", step + 1, taken ? "shot in" : "no shot");
    return taken && !_sequence_wait(light, sequence->post_ms);
  }

  *error = dt_scanlight_shutter_pulse(light, sequence->pulse_ms);
  if(*error) return FALSE;
  g_mutex_lock(&light->lock);
  light->state.sequence_shots++;
  g_mutex_unlock(&light->lock);
  dt_print(DT_DEBUG_CONTROL, "[scanlight] step %d: shutter closed %d ms\n", step + 1, sequence->pulse_ms);
  return !_sequence_wait(light, sequence->pulse_ms + sequence->post_ms);
}

static gpointer _sequencer(gpointer user_data)
{
  dt_scanlight_t *light = (dt_scanlight_t *)user_data;
  const dt_scanlight_sequence_t *sequence = &light->sequence;
  dt_scanlight_error_t error = DT_SCANLIGHT_OK;

  int step = 0;
  while(step < sequence->n_steps && _sequence_step(light, step, &error)) step++;

  // Ended or cancelled, the light is left at the end levels, the focus released. Failed, the
  // light is lost: the GUI, which started the sequence, tells the user.
  if(!error) error = dt_scanlight_set_color(light, sequence->end, FALSE);
  if(!error && sequence->focus) _send(light, H2D_SET_FOCUS, (const uint8_t[]){ 0 }, 1);

  g_mutex_lock(&light->lock);
  light->state.sequence_running = FALSE;
  g_cond_broadcast(&light->changed);
  g_mutex_unlock(&light->lock);
  return NULL;
}

dt_scanlight_error_t dt_scanlight_run_sequence(dt_scanlight_t *light, const dt_scanlight_sequence_t *sequence)
{
  g_mutex_lock(&light->lock);
  const gboolean running = light->state.sequence_running;
  if(!running)
  {
    light->state.sequence_running = TRUE;
    light->state.sequence_shots = 0;
    light->state.sequence_failed = FALSE;
    light->cancel = FALSE;
  }
  g_mutex_unlock(&light->lock);
  if(running) return DT_SCANLIGHT_ERROR_RUNNING;

  // The previous sequence has ended: its thread is only left to be joined.
  if(light->sequencer) g_thread_join(light->sequencer);
  dt_free(light->sequence.steps);
  light->sequence = *sequence;
  const size_t size = sizeof(*sequence->steps) * sequence->n_steps;
  light->sequence.steps = memcpy(g_malloc(size), sequence->steps, size);  // g_memdup2() is GLib 2.68
  light->sequencer = g_thread_new("scanlight sequence", _sequencer, light);
  return DT_SCANLIGHT_OK;
}

void dt_scanlight_cancel_sequence(dt_scanlight_t *light)
{
  g_mutex_lock(&light->lock);
  light->cancel = TRUE;
  g_cond_broadcast(&light->changed);
  g_mutex_unlock(&light->lock);
}

uint32_t dt_scanlight_features(const int hw_version)
{
  // From the web app's hwSupports*() (app_bsl/src/components/Main.vue).
  const uint32_t all_but_v2 = DT_SCANLIGHT_FEATURE_WHITE | DT_SCANLIGHT_FEATURE_SHUTTER | DT_SCANLIGHT_FEATURE_TELEMETRY;
  switch(hw_version)
  {
    case DT_SCANLIGHT_HW_V2_V3:
      return 0;
    case DT_SCANLIGHT_HW_BIG_V1:
      return all_but_v2 | DT_SCANLIGHT_FEATURE_IR | DT_SCANLIGHT_FEATURE_TRIM;
    case DT_SCANLIGHT_HW_BIG_V1_1:
      return all_but_v2 | DT_SCANLIGHT_FEATURE_IR | DT_SCANLIGHT_FEATURE_TRIM | DT_SCANLIGHT_FEATURE_FOCUS;
    case DT_SCANLIGHT_HW_V4B:
      return all_but_v2 | DT_SCANLIGHT_FEATURE_FOCUS;
    default:
      return all_but_v2;
  }
}

dt_scanlight_supply_t dt_scanlight_supply(const dt_scanlight_state_t *state)
{
  if(!(dt_scanlight_features(state->hw_version) & DT_SCANLIGHT_FEATURE_TELEMETRY) || state->vbus_mv == G_MININT32)
    return DT_SCANLIGHT_SUPPLY_UNKNOWN;

  // USBVBUSThreshold5V and USBVBUSThreshold9V of each firmware's config.h. Only the big scanlight
  // caps its levels between the two; a scanlight v4 runs at full power above the first.
  const gboolean v1_0 = state->fw_version == 0;
  const int32_t off_below = v1_0 ? 4000 : 4400;
  const int32_t full_above = v1_0 ? 8000 : 7800;
  const gboolean big = state->hw_version == DT_SCANLIGHT_HW_BIG_V1 || state->hw_version == DT_SCANLIGHT_HW_BIG_V1_1;
  if(state->vbus_mv < off_below) return DT_SCANLIGHT_SUPPLY_NONE;
  if(big && state->vbus_mv <= full_above) return DT_SCANLIGHT_SUPPLY_REDUCED;
  return DT_SCANLIGHT_SUPPLY_FULL;
}

int32_t dt_scanlight_cutoff_mdegc(const int fw_version)
{
  // OverTemperatureThresholdMdegc came with v1.1.0.
  return fw_version >= 1 ? 80000 : 0;
}

const char *dt_scanlight_hardware_name(const int hw_version)
{
  static const char *const names[] = { "big scanlight v1", "scanlight v4a", "scanlight v2/v3", "scanlight v4b",
                                       "big scanlight v1.1" };
  return hw_version >= 0 && hw_version < (int)G_N_ELEMENTS(names) ? names[hw_version] : NULL;
}

const char *dt_scanlight_firmware_name(const int fw_version)
{
  static const char *const names[] = { "v1.0.0", "v1.1.0", "v1.2.0", "v1.3.0" };
  return fw_version >= 0 && fw_version < (int)G_N_ELEMENTS(names) ? names[fw_version] : NULL;
}

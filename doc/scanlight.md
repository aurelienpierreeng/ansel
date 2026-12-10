# The scanlight: driving an RGB film-scanning light

*Established on top of `4753c5a2c1`, 2026-12-09, from the light's sources (jackw01/scanlight,
branch `main` at `0cd2102`, `automation/`) and a big scanlight v1 (boards `25d901c` and `25d902b`,
firmware v1.0.0, then v1.2.0) on Linux.*

The scanlight is an open-hardware light for scanning film with a camera: red (665 nm), green
(525 nm), blue (455 nm), white (5000 K) and infrared (850 nm) LEDs behind a diffuser, a 3.5 mm
jack that fires the camera, and an RP2040 that a computer drives over USB. Its author's web app
(`automation/app_bsl`) lights it and takes the three shots of a frame, one per colour, which
the RGB trichrome merge turns into one raw ([`trichrome.md`](trichrome.md)). `common/scanlight.c` does what the web app does, from Ansel, and
its page in the Light module (`libs/studio_light_scanlight.c`) puts it in Studio Capture's right
panel.

## The protocol

Read from `automation/bsl_control_interface.md`, `firmware_bsl1/protocol.c`, `main.c`, `config.h`
and `app_bsl/src/protocol.js`, `components/Main.vue`, `config.js`. MIT, copyright jackw01: the C is
rewritten from them, not copied.

- **Transport**: a USB CDC serial port, `2e8a:000a` "Raspberry_Pi_Pico" (the Pico SDK's ids, so
  any Pico-based device has them too). The web app opens it at 115200 bauds, which a CDC device
  ignores, and raises DTR and RTS. It lists every port and identifies none: the user picks one.
  `dt_scanlight_open()` identifies it by its answer to the version request.
- **Packets**: `0xFE`, a header, a length N (≤ 128), N data bytes. No checksum, no
  acknowledgement, no error packet (`PKT_D2H_ACK` is declared and never sent). Integers are
  big-endian. The firmware's parser restarts on a malformed byte; so does ours.
- **To the light**: 0 `SET_COLOR` (R, G, B, W, IR 0–255, then 1 to also write R, G, B to the
  flash as what the top button lights); 1 `GET_DEFAULT_RGB`; 2 `GET_FW_VERSION`; 3
  `SHUTTER_PULSE` (one byte, in 10 ms: the firmware closes the contact and opens it on its next
  10 ms tick past the end); 4 `DFU_MODE` (reboots into the bootloader: the port disappears);
  5 `SET_TRIM` (R, G, B, W −127..127, balance between the two halves of the panel, written to the
  flash at once); 6 `GET_TRIM`; 7 `SET_FOCUS` (0/1, compiled into the firmware only for boards
  with a focus contact).
- **From the light**: 1 LED temperature and 2 supply voltage (int32, m°C and mV) every 200 ms;
  3 the versions, answering 2; 4 the default R, G, B, answering 1; 5 the trim, answering 6.
- **The version word**: `main.c` sends `FW_VERSION_ID + (HW_VERSION_ID << 16)` as one big-endian
  int32, and the web app takes the low 16 bits as the firmware. The protocol document says bytes
  0–1 are the firmware: it has the halves the other way round. We follow the code, and the light
  confirms it (below). Firmware ids are 0 v1.0.0 (`43c5425`, 2025-12-16), 1 v1.1.0 (`8d46e1b`),
  2 v1.2.0, 3 v1.3.0 (`56e606c`, 2026-11-18). v1.0.0 sends its own id alone, no hardware id: it
  was built only for the big scanlight v1, so its word, 0, still reads as hardware 0. Since v1.1.0
  every firmware adds the hardware id. The web app's `LatestFWVersionID` is 0, so it never offers
  an update.
- **Hardware ids** (`config.h`): 0 big scanlight v1 (no focus contact), 1 scanlight v4a, 2
  scanlight v2/v3 (no white, shutter or telemetry), 3 scanlight v4b (focus), 4 big scanlight v1.1
  (focus, jack isolated from USB). The web app asks the trim only of ids 0 and 4; so do we.
- **What the firmware does on its own**: below a supply threshold it switches every LED off and
  clears the levels; coming back, it flashes W, R, G, B for 150 ms each and stays off. Between that
  threshold and a higher one it runs at reduced power: R, G and B together are capped at 153/255
  and one channel alone at 204/255; above the higher one nothing is capped. White or infrared
  switch the other channels off. There is no timeout: a light left on stays on. The thresholds
  changed: v1.0.0 has 4.0 V and 8.0 V and **no over-temperature cutoff**; since v1.1.0, 4.4 V and
  7.8 V and a cutoff above 80 °C (v1.3.0 reads the USB-C CC line too). A light on v1.0.0 that
  overheats stays on. The newest binary built for the big scanlight v1 is
  `automation/bsl1_controller_v1.2.uf2`; `bsl1p1_controller_v1.3.uf2` is for v1.1.
- **Every command Ansel sends is handled alike by v1.0.0 and v1.3.0** (`SET_COLOR` with its six
  bytes, the pulse in 10 ms, `GET/SET_TRIM`). v1.0.0 has no `SET_FOCUS`, which its board has no
  contact for.

## Measured on the light

A big scanlight v1, boards `25d901c`/`25d902b`, on a 9 V USB-C supply, 2026-12-09, with a
read-only probe over `common/scanlight.c` and a raw byte dump of the same three requests:

- **The version word is `00 00 00 00` on v1.0.0, `00 00 00 02` on v1.2.0**: firmware in the low
  half, as the code says. Read the protocol document's way, the second would be firmware 0 on
  hardware 2, a scanlight v2/v3.
- **The update to v1.2.0 keeps the settings.** `DFU_MODE` took the port away and mounted the
  bootloader's `RPI-RP2` drive within a second; `bsl1_controller_v1.2.uf2` copied to it writes
  `0x10000000`–`0x1000b400` only, and the light came back on its own with the same default R, G,
  B and trim. They live in the last 4 KiB sector of its 2 MiB flash, read back beforehand over the
  bootloader's PICOBOOT interface (which needs write access to the USB device node, root's by
  default): the program read there was byte for byte the published `bsl1_controller_v1.0.uf2`.
- **Open to version answered: 9 ms** (8 ms on v1.2.0). The default R, G, B answer `ff b9 65`
  (255, 185, 101); the trim answers `00 00 00 11` (0, 0, 0, +17: only white is rebalanced between
  the halves, by the firmware's own default).
- **Telemetry**: one temperature and one voltage packet every 200 ms, 9.31–9.34 V and
  21.5 °C at rest. This board does report a temperature.
- **The port name is not stable.** Unplugged and plugged back while Brave still held
  `/dev/ttyACM0`, the light came back as `/dev/ttyACM1` (kernel log). The stable name on Linux is
  `/dev/serial/by-id/usb-Raspberry_Pi_Pico_<serial>-if00`; the serial is the Pico's own, but
  `2e8a:000a` and `Pico` are shared by every Pico-based device. A saved path is therefore a hint,
  not an identity: the light is the port that answers the version request.

## The sequence is timed by the computer

Nothing in the firmware sequences the colours. The web app, for each step: sends the step's levels,
the focus (if ticked), waits the **pre-delay** (default 0.1 s, 0.01–1), sends the pulse
(default 0.1 s, 0.01–0.5), waits **pulse + post-delay** (default 1.0 s, 0.1–12.75), and goes on;
the LEDs are never switched off between steps. At the end it sends RGB (if "keep light on") or
off, then releases the focus. Its four sequences are R, G, B · R, G, B, IR · RGB together, IR ·
W, IR. The defaults were chosen on Fujifilm bodies in single-shot drive (about 300 ms of pulse and
1 s between shots at the least, per the protocol document).

`dt_scanlight_run_sequence()` runs the same steps on a thread of its own, with three differences:
- one sequence at a time (the web app has no guard: two clicks interleave two sequences);
- a cancel stops it before its next command, and the end levels are still sent;
- a failed write stops it and marks the light `lost`, as a failed read does. It raises no alert
  itself: `common/` may not include `control/` (`tools/check_layering.sh`), so the GUI that started
  the sequence is the one to tell the user that its last shots are missing.

When `dt_scanlight_sequence_t.fire` is set, the sequencer calls it in place of the pulse, and goes
on once it returns. The light's module sets it when a camera is open in the Camera module, to fire
that camera over USB and wait for its picture ([`camera-control.md`](camera-control.md)). Then `pulse_ms` and the focus are not used, and a shot
that does not come stops the sequence and sets `sequence_failed`.

The waits are `g_cond_wait_until()` on the monotonic clock. On Windows, the port is a synchronous
handle, on which a write waits for the reader's `ReadFile()` to time out: the read timeout is
10 ms, one firmware tick, so that it cannot delay a pulse by more.

## On the machine

- **The port is exclusive.** The web app, through Brave, holds `/dev/ttyACM0` with `TIOCEXCL`:
  our `open()` gets `EBUSY` while it is connected (measured 2026-12-09). We take the port the same
  way, and report `DT_SCANLIGHT_ERROR_BUSY` so the GUI can say who to disconnect.
- **ModemManager** marks the port `ID_MM_CANDIDATE=1` and may send AT commands to it when it is
  plugged in: they carry no `0xFE` and the firmware skips them (the test feeds `AT\r` to our
  parser for the same reason). It was running when the light was plugged back in and logged
  nothing about it; not measured whether it delays an open made right after the plug.
- **Linux permissions**: `/dev/ttyACM*` is `root:dialout 660`; the user must be in `dialout`.
- **macOS**: `/dev/cu.usbmodem*`, the call-out device, as `tty.*` waits for a carrier on open; the
  reader uses `select()`, as `poll()` does not work on ttys there. Not run on a Mac.

## The page: Scanlight, in Studio Capture's Light module

*On top of `a75141979c`, 2026-12-09; used on the same light, firmware v1.2.0: connection, status,
telemetry and manual control. The module, written as Scanning light, became Light on top of
`8d4c757f36`, and the scanlight one kind of light among others, its page
`libs/studio_light_scanlight.c` ([`studio-capture.md`](studio-capture.md#kinds-of-light)).*

The page sits in Studio Capture's right panel, which the view used to hide: the left panel holds
the session's settings, the right one what is used while shooting.

- **The GUI thread never waits on the light.** An open waits up to 1.5 s for a port that does not
  answer, so connecting runs on a thread of its own: the port saved in `studio_capture/light/scanlight/port`
  first, then every other. A 200 ms timer picks up the result (an atomic flag, then
  `g_thread_join()`) and, while connected, copies the light's state. It removes itself when there
  is neither a light nor an attempt. Nothing is queued with `g_idle_add()` or
  `g_main_context_invoke()`, so nothing can run after the page's cleanup, which joins the thread.
- **A failure says why**, keeping the most telling outcome over all ports: a port held by another
  program (the web app, `EBUSY`), then one that did not answer, then one that would not open (on
  Linux, the `dialout` group). No port at all says to plug the light in by its control port.
- **Connecting sends nothing.** The web app loads the light's default R, G, B into its sliders and
  sends zeros. The page keeps its own levels
  (`studio_capture/light/scanlight/{red,green,blue,white}`, which are a film's balance and survive
  the session; a preset holds those four, after the name of the kind, and nothing else), and leaves
  alone a light that was lit with its button. **Load the light's default** copies the
  default into the sliders on request.
- **The level sliders are in EV below full power**, 0 to −8 EV (*on top of `f63b0d4746`, 2026-12-10*).
  The firmware sets the duty cycle of a 40 kHz PWM to `level / 255` of its period, linearly
  (`firmware_bsl1/main.c`, `update_pwm_pin()`), but the light is not proportional to the level:
  measured with the camera, it is proportional to the level plus an offset of each LED, about 52
  levels for green and 17 for blue, both found again in two normalizations; red's could not be told
  from the noise. The EV of a slider is that of the duty
  cycle, not of the light. What is stored, sent and kept in presets is
  still the level, 1 to 255: the EV set goes to the nearest level, so near −8 EV the light moves by
  whole levels (level 1 is −7.99 EV, 2 is −6.99).
- **What a board can do is the web app's choice, by hardware id** (`dt_scanlight_features()`):
  white, shutter and telemetry on every board but 2; infrared and trim on 0 and 4; focus on 3 and
  4. An unknown id gets white, shutter and telemetry. Widgets a board lacks are hidden, and
  `gtk_widget_set_no_show_all()` keeps them hidden: entering a view runs `gtk_widget_show_all()`
  on every module's frame.
- **The supply** (`dt_scanlight_supply()`, with each firmware's thresholds): below the lower one
  every control is insensitive, as in the web app, and the module says to plug in a USB-C supply;
  between the two, on boards 0 and 4 only, it says the brightness is reduced. Above 77 °C, the web
  app's threshold, it warns of the heat, and says whether this firmware cuts off at 80 °C.
- **What writes the flash asks first, or waits for a button.** **Store as default** opens a
  question before `SET_COLOR` with its save flag, which also lights R, G, B (the firmware does,
  and so does the web app). The trim sliders are written only by **Write to the light**. Both then
  ask the light for what it stored.
- **A light lost during a sequence is an alert** (rule 8): "Capture interrupted", with the item
  `<sequence> on <port>: n of m shots taken`. The sequencer counts its pulses in
  `dt_scanlight_state_t.sequence_shots`. Lost while idle, the module's status says it.
- **The colours of a frame are merged once imported**, when the Camera module fires the camera:
  [Merging a frame once it is imported](studio-capture.md#merging-a-frame-once-it-is-imported).
- **Its sliders are given no module** (`DT_GUI_MODULE(NULL)`, as in the other utility modules).
  Given the utility module, bauhaus takes them for a processing module's controls. It printed
  `has an IOP module but doesn't use default callback` on every change (142 lines in one test
  session), and would have registered their focus actions under `Darkroom/Modules`.
  `studio_import.c`'s two comboboxes still pass their module.

## Tests

`tests/unittests/test_scanlight.c` plays the light on the master side of a pseudo-terminal and
gives its slave to `dt_scanlight_open()`: the handshake and what it reads back (a telemetry packet
split across writes after junk), the silence of a port that is not the light (1.5 s), the order
and spacing of a sequence's packets and its shot count, a cancel, and the light unplugged (the
master closed, the slave reading EIO as a `ttyACM` does). Those are POSIX only. The supply
thresholds of v1.0.0 and v1.1.0, the features and the names by id are plain functions and run on
every system.

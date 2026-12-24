# Camera control

*Written on top of `8d4c757f36`, 2026-12-10. Built and unit-tested on Linux with libgphoto2 2.5.31,
and used on a Nikon Z6 the same day: what that showed is under [Measured on a Nikon Z6](#measured-on-a-nikon-z6).
Nothing else here about a camera's behaviour was measured.*

Studio Capture's right panel holds **Camera** (`libs/studio_camera.c`), above **Light**. It
opens a camera on USB through libgphoto2, shows its exposure settings, fires it, and copies every file
the camera adds into the folder the Import module watches (`studio_capture/folder`). The folder survey
then imports and styles those files as it does any other file arriving there
([`studio-capture.md`](studio-capture.md)). The module has no import path of its own.

The code was written from libgphoto2's own headers (`/usr/include/gphoto2/`), its documentation
comments in `gphoto2-camera.c` and its example `examples/sample-tether.c`. darktable's camera code,
removed from Ansel, was not read, so as not to carry over its defects.

## Build

libgphoto2 is optional. The top-level `CMakeLists.txt` probes `libgphoto2>=2.5.27` when `USE_GPHOTO2`
is on (the default). It probes there, above `add_subdirectory(tests)`, so that `test_gphoto` can see
the result.

When the probe finds it:
- `src/CMakeLists.txt` links `PkgConfig::GPHOTO2` into `ansel_deps` and compiles
  `common/gphoto.c`;
- `src/libs/CMakeLists.txt` builds the `studio_camera` module.

When it does not, none of the three exists, and nothing else refers to them: no `#ifdef` anywhere.

Neither `packaging/install-deps-*.sh` nor the nightly workflows install libgphoto2 yet (no
`gphoto` in `.github/` or `packaging/` on 2026-12-10), so a build machine set up by them builds no
module. To ship the module, a bundle must also carry libgphoto2's camera drivers and port drivers,
which it loads at run time, and point `CAMLIBS`/`IOLIBS` at them.

## The device layer: `common/gphoto.c`

**One thread owns the camera.** `gp_camera_wait_for_event()` holds the camera for its whole wait, and
a second call on the camera meanwhile fails with `GP_ERROR_CAMERA_BUSY` (`CHECK_INIT` in
`gphoto2-camera.c`). So every libgphoto2 call is made by the thread `dt_gphoto_open()` starts:
- the public calls only queue a command (`GAsyncQueue`) or copy, under a mutex, what the thread last
  stored;
- the thread pops one command, or else waits up to 100 ms for an event, and loops.

The GUI polls the state every 200 ms, as the scanlight's page (`studio_light_scanlight.c`) does with the light. Nothing is queued for
the GUI thread.

**Every file the camera adds is copied, whoever fired it.** A `GP_EVENT_FILE_ADDED` triggers the
download, whether the shot came from:
- the module's button;
- the camera's own release;
- the scanning light's jack.

A shot fired through the light's jack arrives the same way.

The module's button calls `gp_camera_trigger_capture()` when the driver can trigger: it returns at
once, and the file comes as an event. A driver that cannot gets `gp_camera_capture()`, which waits and
returns the file's path, and the file is downloaded from there.

**A file is never seen half-written, and never replaces another.**
- The file is read whole into memory (`gp_camera_file_get()`, a raw file at most).
- It is written with `g_file_set_contents()`. That writes `name.XXXXXX` and renames it: the survey
  takes only supported image extensions, so it never picks up the temporary file.
- The name is the camera's. When that name is taken, it becomes `stem_1.ext`, `stem_2.ext`… A new
  card restarts the camera's numbering. `dt_util_unused_path()` (`common/utility.c`) decides the name,
  as it does for the raw a light's frame is merged into; `test_util_unused_path` covers it.

**Deleting from the camera.** Off by default (`studio_capture/camera/delete`), so the card keeps a
copy. libgphoto2's tether example deletes every file after downloading it. Whether a camera set to
keep its shots in internal memory fills up when they are not deleted has not been measured, nor
whether such a shot can be deleted at all: the delete's result is only logged under `-d camctl`
(`[gphoto] <file> deleted from the camera: yes`, or libgphoto2's error), never raised, since the
copy is in.

**Any camera libgphoto2 drives.** The module names no maker. A setting is an entry of the driver's
configuration, found by its name, and shown only when the camera has it. Where makers differ, the
code follows what the driver says of the entry, never the camera's maker:
- **One setting, several names.** The table lists each name a driver gives the setting, and the
  first the camera answers to is used.
- **A PTP property ptp2 knows only by its number** (`d149`, `d1ad`) may be another setting on
  another maker's camera. ptp2 labels such an entry from the table of the camera's own maker
  (`ptp_get_property_description()` in `camlibs/ptp2/ptp.c`), and leaves an unknown one as
  `PTP Property 0x…`. So the entry is taken only under the label given in the table; on another
  camera, the setting is hidden.
- **One name, several types.** `_write_entry()` takes every value as text and writes it as the entry's
  type asks: an int for a toggle, a float for a range, the text for a list or a text. The lens drive
  is a range on Nikon and a list on Canon.

The settings are read with `gp_camera_get_single_config()`:

| Setting | Entries tried |
|---|---|
| ISO | `iso` |
| Shutter speed | `shutterspeed2` (ptp2 on Nikon), `shutterspeed` |
| Aperture | `f-number` (ptp2 on Nikon and Sony), `aperture` (Canon) |
| Silent photography | `d1ad` labelled `LiveViewPhotography` (Nikon) |
| Where shots are kept | `capturetarget` |
| AF-area mode | `focusmetermode`, `focusarea` (Sony), `afmethod` (Canon) |
| Image quality | `imagequality`, `imageformat` |
| Raw compression | `rawcompression` |
| Raw bit depth | `d149` labelled `Raw Bit Mode` (Nikon) |
| Raw size | `rawimagesize` |
| JPEG size | `imagesize` |
| JPEG color space | `colorspace` |
| Battery | `batterylevel` (text) |

The names, labels and types were read in libgphoto2 2.5.31's `camlibs/ptp2/config.c` and `ptp.c`
(2026-12-15, on top of `c5a6410f8e`). Only the Nikon Z6's were tried on a camera: in its
`gphoto2 --list-all-config`, under a French locale, `d1ad` and `d149` carry the labels of the table,
untranslated.

Only choice entries (radio, menu) are shown. A setting the camera lacks is hidden. Each entry keeps
the driver's own name, which is what is set; only its label may differ (`dt_gphoto_choice_label()`).

The raw's settings are hidden while the image quality gives no raw, and the JPEG's while it gives
no JPEG (`dt_gphoto_quality_files()`, covered by `test_gphoto`). A quality gives a raw when it says
`RAW` or `NEF`, and a processed file when it says nothing of a raw or adds one with `+` or `&`.

**Nikon's silent photography** (an electronic shutter) has no name in ptp2 either: it is the PTP
property `0xd1ad`, listed as `d1ad` with the label `LiveViewPhotography`, and the choices `0` and
`1`. Measured on the Z6 on 2026-12-15, on top of `c5a6410f8e`, by comparing `gphoto2
--list-all-config` before and after turning it on in the camera's menu: `d1ad` went from 0 to 1, the
flash and the highest sensitivities went away, and writing 0 over USB brought them back. Shots taken
with it on still read 14 in exiftool's `BitsPerSample` (lossless NEF, ISO 100, 0.4 s and 0.6 s,
`SilentPhotography: On`), and reached the import folder.

**Nikon's raw bit depth** has no name in ptp2: it is the PTP property `0xd149`, listed as `d149` with
the label `Raw Bit Mode`, and the choices `0` and `1`. On the Z6, with `1`, three NEFs read 14 in exiftool's `BitsPerSample`
(on top of `c5a6410f8e`, 2026-12-14), so `1` is shown as 14 bits and `0` as 12. The 12 was not
measured.

**Shutter speeds** are shown as `1/250 s` below a second and `1.3 s` from one
(`dt_gphoto_shutter_label()`, covered by `test_gphoto`). Measured on the Z6 on 2026-12-10 with
`gphoto2 --get-config`, the two names hold two lists:
- `shutterspeed` is the speed in seconds, rounded to 4 decimals, with the locale's decimal separator
  (`0,0002s`). The rounding merges speeds: 1/6400 and 1/5000 are both `0,0002s`, 1/4000 and 1/3200
  both `0,0003s`. The list has 55 entries.
- `shutterspeed2` names each speed exactly, as a fraction (`1/8000`, `10/25` for 1/2.5, `13/10` for
  1.3 s). It has 58 entries, the flash sync speed `x 200` among them.

So `shutterspeed2` is tried first. A speed in seconds is put back on the nearest nominal speed that
rounds to it, so a camera with only that list still reads `1/8000 s`, not `1/10000 s`.

The thread reads the settings again:
- after setting one, because a camera may refuse silently;
- after any `GP_EVENT_UNKNOWN`, which is how ptp2 reports a property changed on the camera (a turned
  dial), once the burst of events is drained;
- every 30 s, for the battery.

A `settings_serial` that changes with any value or choice tells the GUI to fill its comboboxes again.

**Failures.**

When opening fails, the reason is one of three:
- no camera at all;
- the camera is busy (`GP_ERROR_IO_USB_CLAIM`, `GP_ERROR_IO_LOCK` or `GP_ERROR_CAMERA_BUSY`). On a
  Linux desktop, `gvfs-gphoto2-volume-monitor` opens a PTP camera as soon as it is plugged in, so the
  message names the file manager;
- any other failure, given in libgphoto2's own words, which its context error function keeps.

Once open, three failed event waits in a row mark the camera lost. One failed wait alone can be a
hiccup.

A capture the camera refuses, and a file that cannot be copied, go to a queue. The module raises them
as alerts ("Capture failed", "Camera download failed"), because common/ cannot include control/.

## Sequences fired over USB: `common/camera_trigger.c`

When the camera is open, the light's sequences fire it over USB instead of the jack, and each colour
waits for its picture before the next is lit.

The light's module is built with or without libgphoto2, so it does not call `common/gphoto.c`. A
registry of one camera stands between them, compiled always:
- `common/gphoto.c` offers its camera (`dt_camera_trigger_offer()`) once it is open and can capture,
  and withdraws it when its thread stops, lost or closed;
- the light's module, on starting a sequence, sets `dt_scanlight_sequence_t.fire` to
  `dt_camera_trigger_fire()` if a camera is offered, and the sequencer calls it in place of the pulse.

`fire` queues a capture and waits, on the sequence's thread, until the camera's thread has copied a
file. It gives up on a failure, on the camera lost or closed, or after 60 s, the capture timeout;
silence is the only one of these without a message of its own, so it gets one ("no picture came in
time"). The first file copied is the shot: a raw + JPEG camera sends its second file while the next
colour is already lit.

The pulse length and the half-press are the jack's, so they are not used, and the light's module
greys them out and says the camera module fires. The pre-delay and the post-delay still apply. A
failed shot stops the sequence: the camera's module raises the failure ("Capture failed", "Camera
download failed"), and the light's module raises "Capture interrupted" with the shots taken.

`dt_camera_trigger_withdraw()` returns only once no shot is in progress, and a shot in progress gives up
as soon as the camera's status or `quit` changes. So the camera is never freed under a waiting
sequence. Disconnecting the light during a shot waits for that shot.

The camera offers itself as a table of operations, `dt_camera_trigger_t`, of which only `fire` is
required (*on top of `f63b0d4746`, 2026-12-10*). The others serve the light's normalization
([`scanlight.md`](scanlight.md#normalizing-red-green-and-blue)), run on a Nikon Z6:
- `redirect` writes the files the camera adds into another folder until set back to NULL. A
  redirected file is not told to the frame tracker;
- `focus_point` gives the point set from the live view, and nothing when none was: the camera's own
  is not read;
- `shutter_speeds` gives the driver's choices that name a duration, in seconds and ascending, and
  refuses when the setting is read-only, its dial in another mode than manual;
- `set_shutter_speed` queues the choice within a sixth of a stop, and waits up to 5 s for the camera
  to read it back. The settings are read again on the event wait's timeout, and `_read_settings()`
  now signals `changed` when one changed.

Every call through the registry is counted, like a shot, so `dt_camera_trigger_withdraw()` waits for
all of them.

`test_camera_trigger` covers the registry: who is fired, that another owner's withdrawal leaves the
offer, and that what a camera does not offer is refused.

Each file copied is also told to `common/capture_frame.c` (`dt_capture_frame_file()`), before the count
that `fire` waits on, so that the frame of a sequence knows its files before the sequence goes on: see
[Merging a frame once it is imported](studio-capture.md#merging-a-frame-once-it-is-imported).

## The module

What it shows:
- **Connect**, then the model and the battery.
- Two tabs of settings, with the camera's own choices. A value set by a dial is shown greyed out.
  - **Exposure**: ISO, shutter speed, aperture, **Silent photography**, where shots are kept, and
    **Delete from the camera once copied**. Under it, **Focusing**: the AF-area mode, **Autofocus**,
    and four buttons that move the focus closer or towards infinity, by a small or a large step
    ([Driving the focus](#live-view)).
  - **File options**: the image quality, then the raw's and the JPEG's settings it calls for.
- **Take a picture**. It is greyed out from the click until the camera answers, or for 60 s, so a
  second click cannot queue a second shot.
- **Live view**, in a window of its own ([Live view](#live-view)).
- The number of shots copied, and the name the last one was given.

A line says when there is no folder to copy into. Another says when the import is stopped: shots are
copied anyway, and the survey offers to import them when it starts.

The model opened is stored (`studio_capture/camera/model`). With several cameras on USB, that model is
opened first.

## Live view

*Added on top of `63e1b0e036`, 2026-12-10; size, zoom and focus point on top of `5ca56b8fa2`, the same
day. Used on the Nikon Z6 the same day, and measured under [Live view on the Z6](#live-view-on-the-z6).*

**The device layer.** `dt_gphoto_set_liveview()` only says whether frames are wanted. The thread that
owns the camera does the rest:
- It asks for a frame (`gp_camera_capture_preview()`) at most every 1/25 s, when the driver can
  preview (`GP_OPERATION_CAPTURE_PREVIEW`) and no shot is being taken.
- Between frames, it waits for events, as long as remains until the next frame is due. So a shot
  fired from the camera or the light is still copied while live view runs.
- The last frame is kept, as the JPEG the camera sent, with a serial. `dt_gphoto_get_preview()`
  returns it, referenced, only when the serial moved.

Five failed frames in a row stop live view, and `state.liveview_error` gives the reason. That is how
a camera in a mode that forbids live view answers, every time.

**Turning it off.** On the Z6, the camera's screen and sensor stay in live view after the last frame,
until the `viewfinder` setting is cleared. So the thread clears it when frames are no longer wanted,
and before it closes the camera. A driver without that setting stops by itself, and the failure is
only logged (`[gphoto] live view off: …` under `-d camctl`). On the Z6, `PTP Property d1a2 changed,
"Live View Status"` goes to `0` within a second of each `live view off: done`.

**The module.** **Live view**, under **Take a picture**, opens a window kept above Ansel's only
(transient for the main window, not `gtk_window_set_keep_above()`: other applications can cover it), not
modal, so shots can still be taken. Closing the window turns live view off. The button is hidden when the
camera opened cannot preview. The module polls for a new frame every 20 ms.

**Colour.** A live view JPEG carries no profile. Each frame is taken as sRGB and converted to the
display profile with `dt_colorprofiles_rgba8_to_display_bgra8()`, as thumbnails are. The frame is the
camera's own rendering, with its picture style and white balance: it does not show what the raw will
give in Ansel.

**Guides.** The window's guides button draws the guides with `dt_guides_draw_lines()`, over the frame
only. Its popover is a second `dt_guides_popover()`, over the same settings as the guides button of
the view it is in, Studio Capture: guide type and flip are stored per view
(`guides/studio_capture/global/guide`), while colour and contrast (`darkroom/ui/overlay_*`) are
shared by every view. Only the on/off state is the window's own
(`studio_capture/camera/liveview_guides`).

**The zoom** is one more setting, read and set like the module's, under the name the driver gives
it, and shown in the window's toolbar rather than the module (`DT_GPHOTO_MODULE_SETTINGS` counts the
module's). It is Nikon's `liveviewzoomarea`, stepped by **−** and **+** (`dt_gphoto_zoom_next()`,
covered by `test_gphoto`). Its choices name the width shown in the sensor's pixels, 0 the whole frame.
A zoom whose choices are not all numbers is not offered: Olympus's `liveviewzoom` (3x to 14x) has no
choice for the whole frame, and Canon's `eoszoom` is a text whose values ptp2 does not list. Neither
was tried.

The frame's size (`liveviewsize`) is left as the camera has it: at every size measured below, the
Z6 sends about as many new frames a second (on top of `c5a6410f8e`, 2026-12-14).

**Focus peaking** is not offered: the camera's own does not reach the frames. On the Z6, Nikon's PTP
property `0xd1b9` (`d1b9` in ptp2, choices 0 to 3) sets it, but in one `gphoto2` session, five
previews taken with it at 0, 0, 3, 3 then 1 differed by at most 41 of 255 on one pixel, and otherwise
by at most 35: no more between levels than between two frames at one level, where peaking would
paint the edges (on top of `c5a6410f8e`, 2026-12-14).

**Driving the focus.** Two entries, found when the camera opens (`state.can_autofocus`,
`state.can_drive_focus`); a camera without them shows neither:
- `autofocusdrive`, a toggle set to 1: the camera focuses by itself. ptp2 has it for Nikon (PTP
  `AfDrive`, 0x90c1), Canon and Fujifilm.
- `manualfocusdrive`, the lens drive, of two kinds (`dt_gphoto_focus_drive_value()`, covered by
  `test_gphoto`):
  - **A range** of ±32767 on Nikon: the lens's motor moves by that many steps (PTP `MfDrive`,
    0x9204), 50 for a small step and 500 for a large one (`FOCUS_STEPS_FINE`, `FOCUS_STEPS_COARSE`,
    not measured). ptp2 passes the sign on as the direction: 200 went out as direction 2 and 200
    steps. Positive is taken as towards infinity; which way is closer was not measured.
  - **A list** on Canon, Olympus and Panasonic: `Near 1`, `Near 2`, `Near 3`, `None`, `Far 1`,
    `Far 2`, `Far 3` (two of each on Panasonic). The names are translated by libgphoto2, so only
    their places are used: the first and the one before the middle are the small and the large step
    closer, the one after the middle and the last the small and the large step towards infinity. A
    list not laid out around one middle choice is not driven. Not tried on a camera.

On the Z6 with a manual lens (f/0, focus mode `Manual`), with live view on, `AfDrive` was answered
without error and `MfDrive` with `Invalid Status` (0xa004), for both directions and both step sizes
(on top of `c5a6410f8e`, 2026-12-15, libgphoto2's debug log while the module drove the camera). A
refusal counts in `state.focus_refused`, and the module says so in a toast.

**The focus point.** A click on the frame sets the camera's focus point
(`dt_gphoto_set_focus_point()`, in fractions of the whole frame). Each driver takes it its own way,
found once the camera is open:

| Driver | Entry | Coordinates | Tried |
|---|---|---|---|
| Nikon | `changeafarea`, `XxY` | the sensor's pixels, taken as the largest `imagesize` choice | Z6 |
| Sony | `spotfocusarea`, `x,y` | 640x480, by ptp2's own bounds | no |

With neither, a click does nothing. Canon's `eoszoomposition` and Olympus's `afpoint` exist in ptp2,
but in coordinates its code does not give.

On the Z6, zooming in centres the frame on the focus point. So a click on a zoomed frame moves the
point by its distance from the frame's centre, scaled by the share of the width shown
(`state.zoom_width`: the zoom's width over the sensor's). Near the sensor's edges, the camera
cannot centre the zoomed area on the point, and a click lands less exactly. The camera's own point is
not known until one is set from Ansel, so the first **+** sets it at the centre first. A square marks
the point on the whole frame.

## Measured on a Nikon Z6

On 2026-12-10, a Nikon Z6 on USB, with the big scanlight v1 (hardware id 0):
- **Opening** took about 1 s and worked. Each time, the context first reported `PTP I/O Error`, which
  did not stop it.
- **Take a picture** copied a 26.8 MB raw in about 1 s. With the camera keeping its shots in its
  internal memory, ptp2 names them `capt0000.nef`, `capt0001.nef`…
- **Events.** As soon as the camera opens, the Z6 reports its light meter (`PTP Property d1b1 changed,
  "lightmeter"`) about once a second, while the reading changes. Each of these marks the settings to be
  read again.
- **The jack did not fire it.** In three R, G, B sequences, the light sent its three pulses, and the
  camera's light meter followed each colour, but no shot was taken, whether the camera was open in
  Ansel or not. The likely reason is that this board has no focus contact, and Nikon bodies need the
  half-press to fire. This was the reason to fire sequences over USB.

- **A sequence fired over USB** worked, twice, three shots each. From one shot copied to the next
  took 2.7–2.8 s with the defaults (0.1 s before the shot, 1.0 s after): about 1.6 s for the capture and
  the copy of a 27 MB raw. Each step's `shot in` line follows its file's copy by less than 0.1 ms.
- **Names.** The camera's numbering had restarted, and `capt0000.nef` was still in the folder from an
  earlier shot. The new one was written as `capt0000_1.nef`.

### Live view on the Z6

On 2026-12-10, with a program calling `gp_camera_capture_preview()` 80 times per setting
(`gphoto2 --get-config` for the choices), the light bare between the film holder's edges:

| `liveviewsize` | Frame | JPEG | New frames a second |
|---|---|---|---|
| QVGA | 320 x 212 | 3 kB | 23 |
| VGA (as set) | 640 x 424 | 7 kB | 27 |
| XGA | 1024 x 680 | 14 kB | 28 |

- The camera answered 75–125 calls a second, but sent the same frame again in between: a frame was
  counted new when its MD5 changed. About 25–30 new frames a second at every size: the 25 a second
  the thread asks for loses next to nothing, and XGA costs no rate.
- `liveviewzoomarea` offered `0`, `512`, `1024`, `2048`. Zoomed, the frame stays 640 x 424 and shows
  part of the sensor. With 1024 and `changeafarea` at 5500x2000, the film holder's right edge, at about
  5290 sensor pixels in the whole XGA frame, showed 180 pixels from the left: an area about 1000
  sensor pixels wide, centred on the point. So the choice is the area's width, and 6048x4024 the
  point's coordinates, to within that reading.
- The rate zoomed in was not measured: the bare light saturates, and a new frame of it gives the same
  JPEG.
- In Ansel, zoomed in, the camera reports `aelocked` On and `movieprohibit` "In enlarged liveview",
  both cleared back on the whole frame.


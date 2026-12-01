# Trichrome scans: merging the shots of a red, a green and a blue light

*Established on top of `07d60d0a53`, 2026-12-01.*

A film scanned under a light made of three narrow LEDs (red, green, blue) can be shot once with the
three lit together, or three times with one lit at a time. **File > Merge trichrome shots** turns
the second kind into raws: each frame's three shots become one DNG, `<first shot>-rgb.dng`, whose
every photosite comes from the shot of its own colour. The work is the job
`dt_control_merge_rgb()` (`control/jobs/control_jobs.c`); the window is
`dt_gui_trichrome_merge_dialog()` (`gui/trichrome.c`).

## What makes it work

- **The colour of a shot is read from the shot.** Each shot goes through the pipe up to
  rawprepare (`"pre:rawprepare"`), and the mean of each colour of the mosaic is taken over the
  whole frame. A shot lit by one narrow light has its own colour far above the two others,
  whatever the crosstalk of the sensor; the colour kept is the brightest, and only if it is at
  least 1.5 times the second. White light, two lights, or two shots of the same colour stop that
  frame with an alert naming the file.
- **The pattern is rawprepare's.** The buffer comes out of rawprepare, trimmed of the sensor's
  borders, so the colour of a photosite is read from the pattern shifted by that trim, and the DNG
  declares the same pattern. For Bayer, `_merge_trimmed_filters()` rebuilds the shifted pattern
  from `FC()` rather than calling `dt_rawspeed_crop_dcraw_filters()`, which would make
  `control/` include `imageio/`, a layer above it (`tools/check_layering.sh`); the two agree on
  all 12,800 cases of 8 patterns × trims 0–39 in x and y (scratch test, 2026-12-01). For X-Trans,
  the 6x6 is read from the trim. The HDR merge next to it declares the untrimmed Bayer pattern,
  which agrees only when the trim is even.
- **Exposure is levelled** by aperture, time and ISO, as for the HDR merge, so the three shots of
  a frame may have different exposure times.
- **The DNG declares no camera.** Its white balance is 1, 1, 1 (the LED powers level the channels at
  capture), and its colour matrix is XYZ (D65) to linear Rec2020: the input profile is then an
  identity into the working space instead of the camera's matrix, which assumes broadband light.
  There is no crosstalk to correct in it: each photosite saw only its own LED.
- **The header names the byte order of the pixels.** `dt_imageio_write_dng()`
  (`imageio/imageio_dng.c`, shared with the HDR merge) writes its header in the machine's byte
  order, `II` on x86 and arm64, because the float pixels follow it as `fwrite()` gives them. The
  pixels cannot be swapped to big-endian instead: rawspeed copies 32-bit float samples in the
  machine's order whatever the header names (`UncompressedDecompressor::readUncompressedRaw()`),
  so Ansel would read them wrong, while tifffile and LibRaw (`uncompressed_fp_dng_load_raw()`)
  follow the header. The DNGs written before 2026-12-05 say `MM` over little-endian pixels: Ansel
  reads them right, other readers do not (tifffile on `20261204_0001-rgb.dng`: 8,555 NaN, values
  up to ±3e38). Measured on top of `488a91b064`, 2026-12-05, with a 640×480 DNG written through
  the merge's path (the NEF's Exif blob in DNG mode, then Exiv2): Exiv2 keeps `II`, the 392 tags
  exiftool lists are those of the old writer but for the byte order, and rawspeed reads the same
  mean (0.4992) from both.

## Frames, order and the selection

The job takes the selection as it is when **Launch** is clicked, in groups of three. A selection is
kept in the order of its image ids, which is the order of import, so the job sorts the shots by
capture time, then file name (which a camera counts up), then image id, before grouping: the
three shots of a frame must be consecutive in that order, in any colour order. A frame that fails
is skipped; the others are still written.

With **Remove source files from collection**, the shots of each frame written leave the library
(not the disk) at the end of the job, as one undo step (`_remove_images_from_library()`, shared
with **Remove from library**). The shots of a frame that failed stay.

A frame fails for a shot the merge refuses, for a shot that cannot be loaded (the export returns
an error without calling the merge, so the job raises the alert), and for a DNG that cannot be
written (`dt_imageio_write_dng()` returns an error): each raises an alert, writes nothing and
keeps its shots. Checked without a GUI on top of `4753c5a2c1`, 2026-12-09, by a program linked
to `libansel.so` that imports three synthetic 16-bit Bayer DNGs and calls
`dt_control_merge_rgb()` with the removal on: a folder without write permission and a second
shot deleted after its import each raised their alert, and the shots stayed in the library.

## The window

`DT_GUI_ALERT_TOOL` (`gui/alert.h`): a notice-like window, not modal and kept above the main window,
so the selection can change while it is up; it differs from a NOTICE by its information icon only.
It says how many images are selected and how many raws the merge would write, and **Launch** stays
insensitive unless the selection is a non-empty multiple of three. It follows
`DT_SIGNAL_SELECTION_CHANGED`, and closes on `DT_SIGNAL_VIEWMANAGER_VIEW_CHANGED`, since the merge
acts on the lighttable's selection; the menu entry is sensitive in the lighttable only. The check
box is kept in `ui_last/trichrome_merge_remove_sources`.

Exercised on Xephyr, 2026-12-01, with six Nikon Z6 NEFs (two frames of three shots) on a fresh
library, the window driven by an `LD_PRELOAD` shim through the menu entry, `dt_selection_*()`, the
check box and `gtk_button_clicked()` on **Launch**: **Launch** was insensitive with 0 and 4 images
selected and sensitive with 6; the window closed on the click, the job wrote both DNGs, and the six
shots left the collection. With `--disable-opencl` the second frame took 27 s against 2.6 s for
the first: its exports waited for the first DNG's thumbnail, whose highlight reconstruction ran
23.4 s on the CPU (`-d perf`), since one pipe runs at a time.

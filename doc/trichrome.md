# Trichrome scans: the shots of a red, a green and a blue light

*The merge was established on top of `07d60d0a53`, the LED correction on top of `afb170971c`, both
2026-12-01; the window of the merges on top of `650f38e244`, 2026-12-10.*

A film scanned under a light made of three narrow LEDs (red, green, blue) can be shot once with the
three lit together, or three times with one lit at a time. **File > Blend or merge images...** turns
the second kind into raws: each frame's three shots become one DNG, `<first shot>-rgb.dng`, whose
every photosite comes from the shot of its own colour. It is the **RGB trichrome** choice of that
window; the work is the job `dt_control_merge_rgb()` (`control/jobs/control_jobs.c`).

## What makes it work

- **The colour of a shot is read from the shot.** Each shot goes through the pipe up to
  rawprepare (`"pre:rawprepare"`), and the mean of each colour of the mosaic is taken over the
  whole frame. A shot lit by one narrow light has its own colour far above the two others,
  whatever the crosstalk of the sensor; the colour kept is the brightest, and only if it is at
  least 1.5 times the second. White light, two lights, or two shots of the same colour stop that
  frame with an alert naming the file. A shot whose colour does not stand out while more than one
  photosite in 1,000 of one colour reaches the white point (0.99 after rawprepare) is called
  overexposed instead, and its alert asks to check the camera's exposure and the light's power:
  a blue LED that clips the sensor flattens blue against the two others, and the first frame
  shot through Studio Capture with the scanning light failed that way (on top of `f63b0d4746`,
  2026-12-10).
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

The job takes the images selected when **Run** is clicked, in groups of three. A selection is
kept in the order of its image ids, which is the order of import, so the job sorts the shots by
capture time, then file name (which a camera counts up), then image id, before grouping: the
three shots of a frame must be consecutive in that order, in any colour order. A frame that fails
is skipped; the others are still written.

With **Remove originals from the library**, the shots of each frame written leave the library
(not the disk) at the end of the job, as one undo step (`_remove_images_from_library()`, shared
with **Remove from library**). The shots of a frame that failed stay.

A frame fails for a shot the merge refuses, for a shot that cannot be loaded (the export returns
an error without calling the merge, so the job raises the alert), and for a DNG that cannot be
written (`dt_imageio_write_dng()` returns an error): each raises an alert, writes nothing and
keeps its shots. Checked without a GUI on top of `4753c5a2c1`, 2026-12-09, by a program linked
to `libansel.so` that imports three synthetic 16-bit Bayer DNGs and calls
`dt_control_merge_rgb()` with the removal on: a folder without write permission and a second
shot deleted after its import each raised their alert, and the shots stayed in the library.

Run on Xephyr, 2026-12-01, with six Nikon Z6 NEFs (two frames of three shots) on a fresh library:
the job wrote both DNGs and the six shots left the collection. With `--disable-opencl` the second
frame took 27 s against 2.6 s for the first: its exports waited for the first DNG's thumbnail,
whose highlight reconstruction ran 23.4 s on the CPU (`-d perf`), since one pipe runs at a time.

Studio Capture merges the frames of a scanning light's sequences by itself, once their shots are
imported, through `dt_control_merge_rgb_capture()`: one frame, the DNG written into the folder the
survey watches and imported by it ([`studio-capture.md`](studio-capture.md#merging-a-frame-once-it-is-imported)).

## The window of the merges

**File > Blend or merge images...** (`dt_gui_merge_dialog()`, `gui/merge.c`) opens a window with
two choices: **HDR**, the exposures of one scene into `<first image>-hdr.dng`
(`dt_control_merge_hdr()`), and **RGB trichrome**. It is not modal: the selection can be changed
while it is up, a label under the choices follows it and says what the chosen merge does and how
many raws it would write, and the images merged are those selected when **Run** is clicked.
**Run** is insensitive with no image selected, and for RGB trichrome unless they are a multiple of
three. Leaving the lighttable closes the window. The choice and the **Remove originals from the
library** box are kept in `ui_last/merge_trichrome` and `ui_last/merge_remove_sources`. The menu
entry is sensitive in the lighttable only, as **Remove from library** is, since the merge can remove
images.

A second box, **Delete original images from disk**, active only while the first is checked, deletes
the originals' files and sidecars as **Delete from disk** does (`_delete_images()`, shared with it):
into the trash when the `send_to_trash` preference is on (`DT_MERGE_SOURCES_TRASH`), for good when it
is off (`DT_MERGE_SOURCES_DELETE`). A QUESTION alert says which before the merge starts, whatever
`ask_before_delete` says: **Cancel** goes back to the window. The window reads the preference when
**Run** is clicked and hands the job the answer, so what the alert said holds. The box is not
remembered. A file that another version of the image uses is kept.

The removal and the deletion hold for HDR as for RGB trichrome: only once the raw is written. An exposure that
cannot be loaded stops the HDR merge with an alert, as does a raw that cannot be written, and a
merge cancelled before its last exposure is read writes and removes nothing.

Checked on top of `650f38e244`, 2026-12-10, on synthetic DNGs, by programs linked to
`libansel.so`. The jobs without a GUI: an HDR merge with the removal on wrote its DNG and removed
the three exposures; with it off they stayed; with an exposure deleted after its import, or a
folder without write permission, an alert was raised and the three stayed. The window on a
broadway display, driven from a timeout: the label and **Run** follow a selection changed while it
is up, a second call opens no second window, **Cancel** changes neither the library nor the
settings, and **Run** merges the images selected at that moment with the box as set.

Checked on top of `e5e4de973d`, 2026-12-10, the same way. With both boxes checked, **Run** asks
first, and **Cancel** left the files and the window. With `send_to_trash` on, **Continue** left only
the merged DNG and put the three DNGs and their sidecars in the trash, for both merges; with it off
(RGB merge) they were erased and the trash stayed empty. The second box alone does nothing. The
question asked when the trash cannot take a file was not exercised.

## Correcting the mix of the three LEDs in one shot

A film shot once with the three LEDs lit together does not separate them: each sensor colour also
sees some of the two other LEDs. **File > Apply RGB LED correction...** measures that leak on three
raws of the bare lights and undoes it on the images acted on. The window is
`dt_gui_trichrome_led_dialog()` (`gui/trichrome.c`); the job is
`dt_imageio_trichrome_led_correction()` (`imageio/imageio_trichrome.c`), reached through
`dt_control_led_correction()`, since a job in `control/` that wrote history would include
`develop/`, two layers above it. `dt_imageio_init()` registers the handler.

- **The leak is read from the calibration raws.** Each is decoded with
  `dt_imageio_open_standalone()`, and the mean of each colour of the mosaic, black subtracted, is
  taken over the area rawprepare keeps. As in the merge, the shot's colour is the brightest, at
  least 1.5 times the second. A shot with more than one photosite in 10,000 of its own colour at
  the white point is refused as overexposed. The three must come from one camera, in three
  colours. `A[c][led]` is the mean of colour `c` over the mean of the LED's own colour, so the
  exposure of each shot only scales a column, which the inversion cancels.
- **The same reading on a spot** is `dt_imageio_trichrome_measure_spot()`: the means over a square
  around a point rather than the whole mosaic, the clipping of each colour, and the colour that
  stands out or none. The Light module's normalization measures its shots with it
  ([`scanlight.md`](scanlight.md#normalizing-red-green-and-blue), *on top of `f63b0d4746`,
  2026-12-10*).
- **The correction is carried through each image's own transforms.** A dummy pipe synchronised
  on the image's history gives the white balance (the temperature piece's `dsc_out`) and the input
  and working profiles: `T = work.matrix_out · input.matrix_in · diag(wb)`. The mix is
  `M = (T·A)⁻¹`, each row divided by its sum, so that the white of the working space stays white.
  A profile that is not a matrix (NaN matrix, or tone curves) is refused: the leak cannot be carried
  through it as a 3×3.
- **It is written as color calibration, not a new module.** The instance is named `LED`, not
  translated, so that it is found again in any language; it is created by duplicating the first
  instance and moved right after input color profile, so that it comes before negadoctor. It is set
  as the "basic channel mixer" preset is: adaptation `DT_ADAPTATION_RGB` (the mix applies to the
  pipe's RGB as it is), illuminant `DT_ILLUMINANT_PIPE`, rows normalised, saturation, lightness and
  grey rows zero, gamut 0, no clipping. A coefficient outside the range of the mixer (±2) refuses
  the image. Running again rewrites the instance where it is, as a new history item.
- **The history is written like a paste**, on a dev of its own (`dt_dev_init(&dev, FALSE)`):
  history reloaded, first-run state kept in the image cache, then `dt_dev_write_history_ext()`.
  Each image is one `DT_UNDO_LT_HISTORY` step, the job one group.
- **The calibration must be shot with the LED powers of the film shots.** The leak depends mostly
  on how the LEDs are set: green into blue was 20 % higher at the settings for C41 than at the
  others (NEF series of 2026-11-29/30, raw means).

The window is a GTK file chooser, not the native one, which cannot carry a preview: a raw filter
(`dt_import_passes_filter(DT_IMPORT_FILTER_RAW)`), the preview of the Import dialog
(`dt_import_get_thumbnail()`), and a label saying what to choose and how many images will be
corrected. **Apply** is sensitive with exactly three files. It opens where the last calibration was
taken from (`ui_last/trichrome_led_calibration_directory`), else in the folder of the first image.

Exercised on Xephyr, 2026-12-01, on a fresh library with six Z6 NEFs, the chooser driven by an
`LD_PRELOAD` shim (the three rows selected in its tree view, since each
`gtk_file_chooser_select_filename()` moves the cursor and unselects the others): with the bare
lights 0037/0038/0039 (measured red, green, blue) and 0006/0014/0023 selected, the response was

    1.00000 0.11096 0.04687
    0.08340 1.00000 0.26156
    0.03151 0.31270 1.00000

and the mix, under white balance 2.0253/1/1.1632, rows
`1.37735 -0.42805 0.05070`, `-0.03304 1.00879 0.02425`, `-0.04740 -0.19470 1.24210`, written as
those params to the `LED` instance (`multi_priority` 1) right after colorin in `module_order`. A
second run added a history item to the same instance; an undo after a third run took the three
images back to the second's history. Choosing film shot 0023 as a calibration raised the
overexposure alert naming it. The mix was not checked on the pixels of a processed image.

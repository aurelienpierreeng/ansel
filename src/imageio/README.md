# `src/imageio/` — image files in and out

Reading and writing image **files**: codecs, container formats, and the format/storage
module APIs. Layer **6**, alongside `iop/`.

## What lives here

| area | files |
|---|---|
| core | `imageio_core.{c,h}` |
| decoders / encoders | `imageio_{jpeg,png,tiff,pnm,rgbe,j2k,avif,heif,exr,gm,im,dng,pfm,libraw,rawspeed,qoi,webp}.*` |
| module APIs | `format/`, `storage/` |
| the RGB LED correction job, behind `dt_control_led_correction()` | `imageio_trichrome.{c,h}` |

## Rules

**`imageio_core.h`, never `imageio.h`.** The file was renamed for a reason: macOS ships
`<ImageIO/ImageIO.h>`, and on a case-insensitive filesystem a header named `imageio.h` in the
include path **shadows the Apple framework**, breaking the macOS build in a way that
reproduces nowhere else. That bug cost a bisect. Do not reintroduce the name.

**The `*_api.h` headers are X-macro headers.** `format/imageio_format_api.h` and
`storage/imageio_storage_api.h` have **no include guard**: they are re-included several times
per translation unit with different macros defined, and expand *inside struct bodies* (see
`dt_imageio_module_format_t` in `imageio_module.h`).

Consequently an `#include` at the top level of one would land inside a struct. The rule is
therefore precise rather than absolute:

* Real `#include`s must sit inside the `#ifdef FULL_API_H` block. That macro is defined only
  in full-API mode; the struct-body expansion defines `INCLUDE_API_FROM_MODULE_H` instead, so
  the block is skipped and nothing lands in the struct.
* Only *other X-macro headers* may be included unguarded — `common/module_api.h` is, and it
  has no includes of its own.

Symbols used outside that block are the consuming `.c` file's responsibility. See `CLAUDE.md`.

**Codecs are leaves.** A decoder converts bytes to pixels. It does not touch the database,
the history stack, or the GUI.

**A DNG's header names the byte order of its pixels.** `dt_imageio_write_dng()`
(`imageio_dng.c`, used by the merges in `control/jobs/control_jobs.c`) writes its header in the
machine's byte order, `II` on x86 and arm64, because the float pixels follow it as `fwrite()`
gives them. The pixels cannot be swapped to big-endian instead: rawspeed copies 32-bit float
samples in the machine's order whatever the header names
(`UncompressedDecompressor::readUncompressedRaw()`), so Ansel would read them wrong, while
tifffile and LibRaw (`uncompressed_fp_dng_load_raw()`) follow the header. The DNGs written
before 2026-12-05 say `MM` over little-endian pixels: Ansel reads them right, other readers do
not (tifffile on a merged DNG of 6064×4040: 8,555 NaN, values up to ±3e38). Measured on top of
`1bc3f2f8c7`, 2026-12-05, with a 640×480 DNG written through the merge's path (a NEF's Exif blob
in DNG mode, then Exiv2): Exiv2 keeps `II`, the 392 tags exiftool lists are those of the old
writer but for the byte order, and rawspeed reads the same mean (0.4992) from both.

**Its WhiteLevel is an integer, 1 over normalised float samples.** The DNG spec has no float
white level: readers divide float samples by the integer. The DNGs written before 2026-12-05 hold
0x3F800000, the bits of 1.0f, in that LONG; `imageio_rawspeed.cc` still reads that value as 1,
but LibRaw divides by 1,065,353,216 and gets a black image. Measured 2026-12-05 with the 640×480
DNG above: LibRaw (rawpy 0.27, LibRaw 0.22.1) reads a median of 8,175 of 16,383 from the file
with 1, against 0 from the old one, and `ansel-cli` renders both to the same TIFF, to the bit.

**The source's levels are not copied into it.** The merges copy the first source's Exif into the
DNG they write, and a tag of the copy replaces the header's. `dt_exif_read_blob()`
(`common/xmp_sidecar.cc`) therefore drops WhiteLevel, the BlackLevel tags and LinearizationTable
with the rest of the source's raw encoding: a DNG source's WhiteLevel of 65535 over normalised
samples renders black. A NEF holds its black level in its maker note, which readers of the merged
DNG ignore. Measured on top of `8e55ca75b2`, 2026-12-10, on 16-bit DNG sources: both merges wrote
WhiteLevel 65535 and `ansel-cli` rendered them black; without those tags they write 1.

**It carries a preview of its own.** The source's Exif blob brings no usable one:
`dt_exif_write_blob()` removes `Exif.Thumbnail`, and a makernote's preview points into the source
file (Exiv2 lists no preview in a merged DNG written without one). `dt_imageio_write_dng()` embeds
a JPEG of at most 1024 px on its long edge as IFD1, `NewSubfileType` 1, through
`dt_exif_write_blob()`. Each of its pixels averages each colour over whole periods
of the pattern, then goes through the white balance and the colour matrix the DNG declares, to
sRGB: it shows what a reader of the file sees, a negative for a negative. rawspeed drops that IFD
(JPEG compression, reduced image) and reads IFD0. The import window decodes a file without a
preview only if the decoder gives RGBA floats (`dt_import_get_thumbnail()`): a raw DNG gives one
float a photosite. Measured on top of `fa05130dcf`, 2026-12-11, rewriting the 6064×4040 mosaic of a
merged DNG through `dt_imageio_write_dng()`: a 1010×673 JPEG of 117,022 bytes, returned by
`dt_exif_get_thumbnail()`, and `ansel-rs-identify` reads the same float sum (10,495,337.398170)
from the new file as from the old.

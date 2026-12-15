/*
    This file is part of darktable,
    Copyright (C) 2010-2011 Henrik Andersson.
    Copyright (C) 2010-2013 johannes hanika.
    Copyright (C) 2012 Frédéric Grollier.
    Copyright (C) 2012 marcel.
    Copyright (C) 2012-2015, 2020-2021 Pascal Obry.
    Copyright (C) 2012 Richard Wonka.
    Copyright (C) 2012-2017, 2020 Tobias Ellinghaus.
    Copyright (C) 2013, 2015 Jérémy Rosen.
    Copyright (C) 2014 Edouard Gomez.
    Copyright (C) 2014, 2016 Roman Lebedev.
    Copyright (C) 2017 pgkos.
    Copyright (C) 2019, 2021-2022 Philippe Weyland.
    Copyright (C) 2019 Sam Smith.
    Copyright (C) 2020 Aldric Renaudin.
    Copyright (C) 2020 Hanno Schwalm.
    Copyright (C) 2021 Diederik Ter Rahe.
    Copyright (C) 2022 Martin Bařinka.
    Copyright (C) 2024-2025 Aurélien PIERRE.
    Copyright (C) 2024, 2026 Guillaume Stutin.
    Copyright (C) 2025 Alynx Zhou.
    
    darktable is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.
    
    darktable is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.
    
    You should have received a copy of the GNU General Public License
    along with darktable.  If not, see <http://www.gnu.org/licenses/>.
*/

#ifndef DT_CONTROL_JOBS_CONTROL_JOBS_H
#define DT_CONTROL_JOBS_CONTROL_JOBS_H

#include "colorprofiles/profile_types.h"
#include "common/image.h"   // dt_image_transform_t
#include "control/jobs.h"
#include "common/variables.h"
#include <inttypes.h>

#ifdef HAVE_PRINT
#include "common/cups_print.h"
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dt_control_image_enumerator_t
{
  GList *index;
  int flag;
  gpointer data;
} dt_control_image_enumerator_t;

void *dt_control_image_enumerator_alloc();
void dt_control_image_enumerator_cleanup(void *p);

void dt_control_gpx_apply(const gchar *filename, int32_t filmid, const gchar *tz, GList *imgs);

void dt_control_datetime(const GTimeSpan offset, const char *datetime, GList *imgs);

void dt_control_save_xmp(const int32_t imgid);
void dt_control_save_xmps(const GList *imgids, const gboolean check_history);
void dt_control_save_xmps_forced(const GList *imgids);
void dt_control_delete_images();
void dt_control_delete_image(int32_t imgid);
void dt_control_duplicate_images(gboolean virgin);
/** Apply an orientation change to every image acted on, as a background job. */
void dt_control_flip_images(const dt_image_transform_t transform);
void dt_control_monochrome_images(const int32_t mode);
gboolean dt_control_remove_images();
void dt_control_move_images();
void dt_control_copy_images();
void dt_control_set_local_copy_images();
void dt_control_reset_local_copy_images();
/** What an export is asked to do, resolved by the caller when it dispatches the export. The size: with
 *  scale_factor > 0 each image is reduced by that factor (capped at 1), otherwise it fits in
 *  max_width x max_height, 0 x 0 meaning full size. The strings are copied, the caller keeps them. */
typedef struct dt_control_export_request_t
{
  int max_width;
  int max_height;
  double scale_factor;
  int format_index;
  int storage_index;
  gboolean export_masks;
  const char *style;
  dt_colorspaces_color_profile_type_t icc_type;
  const gchar *icc_filename;
  dt_iop_color_intent_t icc_intent;
  const gchar *metadata_export;
} dt_control_export_request_t;

/** Export @p imgid_list as @p request says. The job reads none of it from the configuration. */
void dt_control_export(GList *imgid_list, const dt_control_export_request_t *request);
/** What a merge does with the images a raw was written from, once it is written. */
typedef enum dt_control_merge_sources_t
{
  DT_MERGE_SOURCES_KEEP,   // nothing
  DT_MERGE_SOURCES_REMOVE, // remove them from the library, their files staying on disk
  DT_MERGE_SOURCES_TRASH,  // remove them and move their files to the trash
  DT_MERGE_SOURCES_DELETE, // remove them and erase their files from disk
} dt_control_merge_sources_t;
/** Merge raw exposures of one scene into one raw of a wider dynamic range.
 * @param imgs the exposures; the job takes the list
 * @param sources what becomes of them */
void dt_control_merge_hdr(GList *imgs, const dt_control_merge_sources_t sources);
/** Merge raw shots lit by a single red, green or blue light, three by three in the order they were taken,
 * each three into one raw whose every photosite comes from the shot of its own colour. The colour each
 * image supplies is found from the image.
 * @param imgs the shots, three per frame; the job takes the list
 * @param sources what becomes of the shots of each frame written */
void dt_control_merge_rgb(GList *imgs, const dt_control_merge_sources_t sources);
/** Merge the three shots of one frame of a capture, as dt_control_merge_rgb() does, into a raw written at
 * @p destination and not imported: the folder survey watching it imports it, with the session's styles.
 * @param imgs the three shots; the job takes the list
 * @param sources what becomes of them once the raw is written
 * @param destination the path of the raw, copied */
void dt_control_merge_rgb_capture(GList *imgs, const dt_control_merge_sources_t sources, const char *destination);

/** Correct the crosstalk between the LEDs of a red, green and blue film scanning light, on images
 * already in the library: each image gets a channel mixer instance named "LED" right after its
 * input color profile, computed from @p calibration_paths -- three raws of the bare light, one per
 * LED -- and from the image's own input profile and white balance.
 *
 * The work needs the pixel pipeline and the raw decoders, which sit above this layer: it is
 * installed at startup with dt_control_set_led_correction_handler() (imageio/imageio_trichrome.c).
 * Until then the call frees its arguments and does nothing.
 * @param imgs              the images to correct; the call takes the list
 * @param calibration_paths three file paths, NULL-terminated; the call takes the vector (g_strfreev()) */
void dt_control_led_correction(GList *imgs, gchar **calibration_paths);

/** What dt_control_led_correction() runs. Takes both arguments, as it does. */
typedef void (*dt_control_led_correction_handler_t)(GList *imgs, gchar **calibration_paths);

/** Install the LED correction, or NULL to remove it. Called once, at startup. */
void dt_control_set_led_correction_handler(dt_control_led_correction_handler_t handler);

void dt_control_refresh_exif();


#ifdef __cplusplus
}
#endif

#endif // DT_CONTROL_JOBS_CONTROL_JOBS_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

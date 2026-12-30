/*
    This file is part of darktable,
    Copyright (C) 2010-2011 Henrik Andersson.
    Copyright (C) 2010 johannes hanika.
    Copyright (C) 2010-2011, 2013-2017 Tobias Ellinghaus.
    Copyright (C) 2011 Moritz Lipp.
    Copyright (C) 2012 Jérémy Rosen.
    Copyright (C) 2012 Richard Wonka.
    Copyright (C) 2013 Antony Dovgal.
    Copyright (C) 2013, 2020 Pascal Obry.
    Copyright (C) 2013 Simon Spannagel.
    Copyright (C) 2015 Bruce Guenter.
    Copyright (C) 2015-2016 Roman Lebedev.
    Copyright (C) 2019, 2021 Philippe Weyland.
    Copyright (C) 2020 Alexis Mousset.
    Copyright (C) 2020 hatsunearu.
    Copyright (C) 2020 Ralf Brown.
    Copyright (C) 2021 Benjamin Grimm-Lebsanft.
    Copyright (C) 2021 Hanno Schwalm.
    Copyright (C) 2021 Marco Carrarini.
    Copyright (C) 2021 RSL.
    Copyright (C) 2022 Martin Bařinka.
    Copyright (C) 2022 Nicolas Auffray.
    Copyright (C) 2024 Aurélien PIERRE.
    Copyright (C) 2024-2026 Guillaume Stutin.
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

#ifndef DT_COMMON_UTILITY_H
#define DT_COMMON_UTILITY_H

#include <gtk/gtk.h>
#include <string.h>
#include <stdio.h>
#include <librsvg/rsvg.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief check if the string is empty or NULL before calling strlen()
 * 
 * @param str 
 * @return size_t length of the string
 */
size_t safe_strlen(const char *str);

/**
 * @brief Compare the remaining bytes of two borrowed binary streams.
 *
 * Reads bounded chunks until a mismatch or EOF, without closing either stream.
 * The caller retains ownership and decides whether equality permits deletion.
 * @return 1 for identical streams, 0 for different content, -1 on allocation or read failure.
 */
int dt_util_streams_equal(FILE *first, FILE *second);

/** dynamically allocate and concatenate string */
gchar *dt_util_dstrcat(gchar *str, const gchar *format, ...) __attribute__((format(printf, 2, 3)));

/** replace all occurrences of pattern by substitute. the returned value has to be freed after use. */
gchar *dt_util_str_replace(const gchar *string, const gchar *pattern, const gchar *substitute);
/** count the number of occurrences of needle in haystack */
guint dt_util_str_occurence(const gchar *haystack, const gchar *needle);
/** generate a string from the elements of the list, separated by separator. the result has to be freed. */
gchar *dt_util_glist_to_str(const gchar *separator, GList *items);
/** generate a GList from the elements of a string, separated by separator. the result has to be freed. */
GList *dt_util_str_to_glist(const gchar *separator, const gchar *text);
/** take a list of strings and remove all duplicates. the result will be sorted. */
GList *dt_util_glist_uniq(GList *items);
/** fixes the given path by replacing a possible tilde with the correct home directory */
gchar *dt_util_fix_path(const gchar *path);
size_t dt_utf8_strlcpy(char *dest, const char *src, size_t n);
/** returns true if a file is regular, has read access and a filesize > 0 */
gboolean dt_util_test_image_file(const char *filename);
/** returns true if the path represents a directory with write access */
gboolean dt_util_test_writable_dir(const char *path);
/** returns true if the path represents directories */
gboolean dt_util_dir_exist(const char *dir);
/** returns true if dirname is empty */
gboolean dt_util_is_dir_empty(const char *dirname);
/** returns a valid UTF-8 string for the given char array. has to be freed with g_free(). */
gchar *dt_util_foo_to_utf8(const char *string);
/** returns the number of occurence of character in a text. */
guint dt_util_string_count_char(const char *text, const char needle);
/* helper function to convert en float numbers to local based numbers for scanf */
void dt_util_str_to_loc_numbers_format(char *data);

typedef enum dt_logo_season_t
{
  DT_LOGO_SEASON_NONE = 0,
  DT_LOGO_SEASON_HALLOWEEN = 1,
  DT_LOGO_SEASON_XMAS = 2,
  DT_LOGO_SEASON_EASTER = 3
} dt_logo_season_t;

/** returns the dt logo season to use right now */
dt_logo_season_t dt_util_get_logo_season(void);

cairo_surface_t *dt_util_get_logo(const float size);
cairo_surface_t *dt_util_get_logo_text(const float size);

gchar *dt_util_latitude_str(float latitude);
gchar *dt_util_longitude_str(float longitude);
gchar *dt_util_elevation_str(float elevation);
double dt_util_gps_string_to_number(const gchar *input);
gboolean dt_util_gps_rationale_to_number(const double r0_1, const double r0_2, const double r1_1,
                                         const double r1_2, const double r2_1, const double r2_2, char sign,
                                         double *result);
gboolean dt_util_gps_elevation_to_number(const double r_1, const double r_2, char sign, double *result);

// make paths absolute and try to normalize on Windows. also deal with character encoding on Windows.
gchar *dt_util_normalize_path(const gchar *input);

#ifdef WIN32
// returns TRUE if the path is a Windows UNC (\\server\share\...\file)
const gboolean dt_util_path_is_UNC(const gchar *filename);
#endif

// gets the directory components of a file name, like g_path_get_dirname(), but works also with Windows networks paths (\\hostname\share\file)
gchar *dt_util_path_get_dirname(const gchar *filename);

/** Where to write @p name, a file's base name or a path whose base name is taken, in @p folder without
 * replacing a file: `folder/name`, or when taken `folder/stem_1.ext`, `folder/stem_2.ext`... Newly
 * allocated. */
gchar *dt_util_unused_path(const char *folder, const char *name);

// format exposure time string
gchar *dt_util_format_exposure(const float exposuretime);

// read the contents of the given file into a malloc'ed buffer
// returns NULL if unable to read file or alloc memory; sets filesize to the number of bytes returned
char *dt_read_file(const char *filename, size_t *filesize);

// copy the contents of the given file to a new file
void dt_copy_file(const char *src, const char *dst);

// copy the contents of a file in dt's data directory to a new file
void dt_copy_resource_file(const char *src, const char *dst);

// returns the RsvgDimensionData of a supplied RsvgHandle
RsvgDimensionData dt_get_svg_dimension(RsvgHandle *svg);

// renders svg data
void dt_render_svg(RsvgHandle *svg, cairo_t *cr, double width, double height, double offset_x, double offset_y);

/**
 * @brief Locate a normal filename extension in a path basename.
 *
 * Both '/' and '\\' delimit the basename on every platform. The final '.' qualifies
 * only when it is not the basename's first byte and at least one byte follows it.
 * Thus extensionless names, single-component dotfiles, empty basenames, and trailing
 * dots have no extension; `.profile.jpg` has extension `jpg`.
 *
 * @param path Caller-owned, NUL-terminated path. The public caller contract requires
 *             a non-NULL pointer.
 * @return A borrowed pointer to the first byte after the qualifying '.', or NULL when
 *         no extension exists. The pointer remains valid only while @p path is valid
 *         and must never be freed or modified through this return value.
 */
const char *dt_util_path_get_extension(const char *path);

/**
 * @brief Test whether two paths are byte-identical before their normal extensions.
 *
 * @return TRUE only when both paths have extensions under dt_util_path_get_extension()
 *         and their complete prefixes through the dot position are identical; FALSE
 *         for a NULL input, a missing extension, or a different prefix.
 */
gboolean dt_has_same_path_basename(const char *filename1, const char *filename2);

/**
 * @brief Replace filename1's normal extension with filename2's normal extension.
 *
 * @return A newly allocated string owned by the caller and released with dt_free(), or
 *         NULL when either input is NULL, either input has no normal extension, or
 *         allocation fails.
 */
char *dt_copy_filename_extension(const char *filename1, const char *filename2);

// replaces all occurences of a substring in a string
gchar *dt_str_replace(const char *string, const char *search, const char *replace);

// Checks for the opposite separator in a string and replace it by the needed one by the current OS
gchar *dt_cleanup_separators(gchar *string);

gchar *dt_util_remove_whitespace(const gchar *path);

// Get the datetime of modification for a given file, identified by its full path
GDateTime *dt_util_get_file_datetime(const char *const path);

#ifdef __cplusplus
}
#endif

#endif // DT_COMMON_UTILITY_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

/*
    This file is part of darktable,
    Copyright (C) 2009-2014 johannes hanika.
    Copyright (C) 2010 Bruce Guenter.
    Copyright (C) 2010-2011 Henrik Andersson.
    Copyright (C) 2011 Robert Bieber.
    Copyright (C) 2011 Rostyslav Pidgornyi.
    Copyright (C) 2012-2014, 2020-2021 Aldric Renaudin.
    Copyright (C) 2012, 2016, 2019-2021 Pascal Obry.
    Copyright (C) 2012 Richard Wonka.
    Copyright (C) 2012-2016, 2019 Tobias Ellinghaus.
    Copyright (C) 2012, 2014, 2016-2017, 2019 Ulrich Pegelow.
    Copyright (C) 2014-2015 Pedro Côrte-Real.
    Copyright (C) 2014-2016, 2020 Roman Lebedev.
    Copyright (C) 2016 Alexander V. Smal.
    Copyright (C) 2017-2019 Edgardo Hoszowski.
    Copyright (C) 2017, 2019, 2021 luzpaz.
    Copyright (C) 2019-2020, 2022-2026 Aurélien PIERRE.
    Copyright (C) 2020-2021 Chris Elston.
    Copyright (C) 2020 Dan Torop.
    Copyright (C) 2020-2021 Diederik Ter Rahe.
    Copyright (C) 2020 GrahamByrnes.
    Copyright (C) 2020-2022 Hanno Schwalm.
    Copyright (C) 2020 Harold le Clément de Saint-Marcq.
    Copyright (C) 2020-2021 Ralf Brown.
    Copyright (C) 2021 Sakari Kapanen.
    Copyright (C) 2022 Martin Bařinka.
    Copyright (C) 2023, 2025 Alynx Zhou.
    Copyright (C) 2023 Luca Zulberti.
    Copyright (C) 2025-2026 Guillaume Stutin.
    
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

#ifndef DT_DEVELOP_DEVELOP_H
#define DT_DEVELOP_DEVELOP_H

#include <cairo.h>
#include <glib.h>
#include <inttypes.h>
#include <stddef.h>
#include <stdint.h>

#include "system/atomic.h"
#include "common/debug.h"
#include "common/logging.h"
#include "system/dtpthread.h"
#include "common/image.h"
#include "develop/imageop.h"
#include "develop/pixelpipe_hb.h"
#include "develop/dev_geometry.h"
#include "develop/dev_viewport.h"
#include "develop/dev_roi_request.h"
#include "develop/dev_history.h"
#include "develop/dev_pixelpipe.h"


struct dt_iop_module_t;
struct dt_iop_color_picker_t;
struct dt_colorpicker_sample_t;
struct dt_lib_module_t;
struct dt_dev_pixelpipe_iop_t;

typedef enum dt_dev_overexposed_colorscheme_t
{
  DT_DEV_OVEREXPOSED_BLACKWHITE = 0,
  DT_DEV_OVEREXPOSED_REDBLUE = 1,
  DT_DEV_OVEREXPOSED_PURPLEGREEN = 2
} dt_dev_overexposed_colorscheme_t;

typedef enum dt_dev_overlay_colors_t
{
  DT_DEV_OVERLAY_GRAY = 0,
  DT_DEV_OVERLAY_RED = 1,
  DT_DEV_OVERLAY_GREEN = 2,
  DT_DEV_OVERLAY_YELLOW = 3,
  DT_DEV_OVERLAY_CYAN = 4,
  DT_DEV_OVERLAY_MAGENTA = 5
} dt_dev_overlay_colors_t;

typedef enum dt_dev_rawoverexposed_mode_t {
  DT_DEV_RAWOVEREXPOSED_MODE_MARK_CFA = 0,
  DT_DEV_RAWOVEREXPOSED_MODE_MARK_SOLID = 1,
  DT_DEV_RAWOVEREXPOSED_MODE_FALSECOLOR = 2,
} dt_dev_rawoverexposed_mode_t;

typedef enum dt_dev_rawoverexposed_colorscheme_t {
  DT_DEV_RAWOVEREXPOSED_RED = 0,
  DT_DEV_RAWOVEREXPOSED_GREEN = 1,
  DT_DEV_RAWOVEREXPOSED_BLUE = 2,
  DT_DEV_RAWOVEREXPOSED_BLACK = 3
} dt_dev_rawoverexposed_colorscheme_t;

typedef enum dt_dev_transform_direction_t
{
  DT_DEV_TRANSFORM_DIR_ALL = 0,
  DT_DEV_TRANSFORM_DIR_FORW_INCL = 1,
  DT_DEV_TRANSFORM_DIR_FORW_EXCL = 2,
  DT_DEV_TRANSFORM_DIR_BACK_INCL = 3,
  DT_DEV_TRANSFORM_DIR_BACK_EXCL = 4
} dt_dev_transform_direction_t;

typedef enum dt_dev_roi_space_t
{
  DT_DEV_ROI_PIPELINE = 0,
  DT_DEV_ROI_GUI_LOGICAL = 1
} dt_dev_roi_space_t;

typedef enum dt_dev_pixelpipe_display_mask_t
{
  DT_DEV_PIXELPIPE_DISPLAY_NONE = 0,
  DT_DEV_PIXELPIPE_DISPLAY_MASK = 1 << 0,
  DT_DEV_PIXELPIPE_DISPLAY_CHANNEL = 1 << 1,
  DT_DEV_PIXELPIPE_DISPLAY_OUTPUT = 1 << 2,
  DT_DEV_PIXELPIPE_DISPLAY_L = 1 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_a = 2 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_b = 3 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_R = 4 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_G = 5 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_B = 6 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_GRAY = 7 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_LCH_C = 8 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_LCH_h = 9 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_HSL_H = 10 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_HSL_S = 11 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_HSL_l = 12 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_JzCzhz_Jz = 13 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_JzCzhz_Cz = 14 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_JzCzhz_hz = 15 << 3,
  DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU = 16 << 3, // show module's output without processing by later iops
  DT_DEV_PIXELPIPE_DISPLAY_PASSTHRU_MONO = 17 << 3, // same as above but specific for pre-demosaic to stay monochrome
  DT_DEV_PIXELPIPE_DISPLAY_ANY = 0xff << 2,
  DT_DEV_PIXELPIPE_DISPLAY_STICKY = 1 << 16
} dt_dev_pixelpipe_display_mask_t;

typedef enum dt_develop_detail_mask_t
{
  DT_DEV_DETAIL_MASK_NONE = 0,
  DT_DEV_DETAIL_MASK_ENABLED = 1
} dt_develop_detail_mask_t;

typedef enum dt_clipping_preview_mode_t
{
  DT_CLIPPING_PREVIEW_GAMUT = 0,
  DT_CLIPPING_PREVIEW_ANYRGB = 1,
  DT_CLIPPING_PREVIEW_LUMINANCE = 2,
  DT_CLIPPING_PREVIEW_SATURATION = 3
} dt_clipping_preview_mode_t;

struct dt_dev_pixelpipe_t;

typedef struct dt_develop_t
{
  // != 0 if the gui should be notified of changes in hist stack and modules should be
  // gui_init'ed.
  int32_t gui_attached; 

  int exit; // set to 1 to close background darkroom pipeline threads
  struct dt_iop_module_t *gui_module; // this module claims gui expose/event callbacks.

  /**
   * @brief Revision of the global mask-preview appearance.
   *
   * @details
   * Toolbar settings are not module parameters and therefore do not alter the
   * history hash. The main pipe hashes this revision at the module currently
   * requesting a mask preview so that this module and its successors are
   * recomputed when the preview colors, checker size or greyscale mode change.
   */
  dt_atomic_int mask_preview_settings_revision;

  /**
   * @brief Objective geometry of the image being worked on: the raw dimensions and the
   * full-resolution processed dimensions.
   *
   * @details Not GUI state -- every dev has it, headless ones included, and reading it
   * through dt_dev_geometry_get*() is what makes the pair coherent for the pipeline
   * threads that consume it. See develop/dev_geometry.h.
   */
  dt_dev_geometry_store_t geometry;

  /**
   * @brief The darkroom view's window onto the image: widget allocation, borders, zoom, pan.
   *
   * @details Allocated only for a gui_attached dev and NULL otherwise -- its absence IS
   * "this dev has no viewport", replacing roi.gui_inited. Read it through
   * dt_dev_viewport_get(), which yields the neutral state for a dev that has none, so a
   * headless caller needs no special case. See develop/dev_viewport.h.
   */
  dt_dev_viewport_t *viewport;

  /**
   * @brief What the darkroom pipes plan their ROI from: the viewport and the geometry,
   * combined and derived once, published as one coherent record.
   *
   * @details Every dev has one; a dev with no viewport simply publishes the neutral inputs.
   * See develop/dev_roi_request.h.
   */
  dt_dev_roi_request_store_t roi_request;


  // image processing pipeline with caching
  struct dt_dev_pixelpipe_t *pipe, *preview_pipe;
  // Virtual preview-like pipeline used for geometry/ROI computations on the GUI thread.
  // It mirrors preview_pipe history/nodes but never processes pixels.
  // It is meant for fast access from the GUI mainthread without waiting for threads to return.

  // image under consideration, which
  // is copied each time an image is changed. this means we have some information
  // always cached (might be out of sync, so stars are not reliable), but for the iops
  // it's quite a convenience to access trivial stuff which is constant anyways without
  // calling into the cache explicitly. this should never be accessed directly, but
  // by the iop through the copy their respective pixelpipe holds, for thread-safety.
  dt_image_t image_storage;

  /* Protect read & write to dev->history and dev->forms
   * and other related stuff like history_end, hashes, etc.
   *
   * The fields below deliberately carry NO GUARDED_BY. It cannot work for a lock that is a
   * struct member in C: clang never rebinds the member name to the accessed object, so the
   * requirement stays an unresolved identifier that no REQUIRES can satisfy, and every
   * access warns forever. Measured, not assumed -- see external/ThreadSafetyAnalysis.h.
   *
   * What DOES check is REQUIRES/REQUIRES_SHARED on the functions themselves, against the
   * ACQUIRE/RELEASE annotations on the dt_pthread_rwlock_t wrappers: a function that runs
   * with the lock already held by its caller declares it, and clang then verifies the lock
   * is actually held on every path that reaches it, and released on every path out. That
   * catches the unbalanced and unheld-on-some-path cases, which is most of what goes wrong
   * here. It does not catch a stray dev->history read in a function that declares nothing --
   * that gap is the price of the C limitation above, not an oversight.
   *
   * Put those contracts on the DEFINITION, not the declaration: dev_history.h only
   * forward-declares dt_develop_t, and an attribute naming dev->history_mutex needs the
   * complete type; completing it there would mean including this header, which includes
   * dev_history.h back. The cycle is not worth the annotation. */
  dt_pthread_rwlock_t history_mutex;

  // We don't always apply the full history to modules,
  // this is the cursor where we stop the list.
  // Note: history_end = number of history items,
  // since we consider the 0th element to be the RAW image
  // (no IOP, no history entry, no item on the GList). 
  // So the index of the history
  // entry matching history_end is history_end - 1,
  int32_t history_end;

  // history stack
  GList *history;

  // Set to 1 while a dt_dev_write_history() background job is queued or running for this
  // dev, 0 otherwise. Lets dt_dev_write_history() skip queuing a redundant full history+masks
  // rewrite when one is already in flight -- the pending job reads dev->history live when it
  // runs, so it always picks up whatever was last committed. See dev_history.c.
  dt_atomic_int history_write_pending;

  // operations pipeline
  int32_t iop_instance;
  GList *iop;
  // iop's to be deleted
  GList *alliop;

  // iop order
  int iop_order_version;
  GList *iop_order_list;

  // Undo tracking for history changes. This is managed by dt_dev_undo_start_record()
  // / dt_dev_undo_end_record() and stores "before" snapshots until the outermost
  // change completes.
  int undo_history_depth;
  GList *undo_history_before_snapshot;
  int undo_history_before_end;
  GList *undo_history_before_iop_order_list;

  // Out-of-history transient param channel. Lets the focused module (e.g. drawlayer realtime stroke,
  // ashift/crop edit mode) push a thread-safe snapshot of its in-progress params to the pipeline for
  // rendering, WITHOUT writing permanent history (so undo is not polluted and the database is not
  // touched per frame). The pipe reads these from its own thread under the mutex and feeds them to
  // commit_params(), so the transient state reaches the cache through the normal piece->global_hash
  // mechanism. Only one module (the focused gui_module) is ever active. See dev_transient API in
  // dev_history.{c,h}.
  struct
  {
    struct dt_iop_module_t *module; // owning module, NULL when inactive
    void *params;                   // malloc'd copy of the module's transient params
    int32_t params_size;
    void *blend_params;             // malloc'd copy of transient blend params, or NULL
    int32_t blend_size;
    uint64_t serial;                // bumped on every publish, for change detection
    gboolean key_by_serial;         // the serial is part of the render's cache identity
  } transient_params;
  dt_pthread_mutex_t transient_params_mutex;

  // list of forms iop can use for masks or whatever
  GList *forms;

  // integrity hash of forms
  uint64_t forms_hash;
  // forms have been added or removed or changed and need to be committed to history
  gboolean forms_changed;
  struct dt_masks_form_gui_t *form_gui;
  // all forms to be linked here for cleanup:
  GList *allforms;

  // Mutex lock protecting masks, shapes, etc.
  // aka dev->forms and dev->all_forms
  dt_pthread_rwlock_t masks_mutex;

  dt_backbuf_t raw_histogram;     // preview raw-stage histogram, currently sampled from initialscale output
  dt_backbuf_t output_histogram;  // backbuf to prepare the display-agnostic output histogram (in the middle of colorout)
  dt_backbuf_t display_histogram; // backbuf to prepare the display-referred output histogram (at the far end of the pipe)
  
  // Track history changes from C.
  // This is updated when history is changed, read or written.
  dt_atomic_uint64 history_hash;

  // Darkroom pipelines are running fulltime in background until leaving darkroom.
  // Set that to TRUE once they get shutdown.
  gboolean pipelines_started;

  /**
   * @brief Authoritative darkroom color-picker state.
   *
   * @details
   * Picker ownership used to be split between `dt_lib_get_global()->proxy.colorpicker`, the preview pipe,
   * and the module widgets. That made it difficult to tell whether a picker move should:
   * - dirtify the preview pipe,
   * - resample a cached buffer directly,
   * - keep an intermediate cacheline alive on CPU/OpenCL,
   * - or emit the deferred picker callback once the sample became available.
   *
   * The picker state now lives under `dt_develop_t` because the develop module is the only subsystem
   * that simultaneously knows:
   * - which GUI module currently captures the picker,
   * - which preview pipe and cacheline should be sampled,
   * - which histogram live samples must be refreshed on every preview update,
   * - and which sampled state must be published when fresh picker data are available.
   *
   * Ownership rules:
   * - `module`, `picker`, and `widget` describe the currently active module picker.
   * - `primary_sample` is the editable picker drawn in darkroom for that active picker.
   * - `samples` are the histogram live samples refreshed from the preview backbuffer.
   * - `piece_hash` remembers which immutable preview-piece contract produced the current picker values.
   * - `pending_module`, `pending_pipe`, and `piece_hash` hold the ready-to-consume sample locator between
   *   cache sampling and `DT_SIGNAL_CONTROL_PICKERDATA_READY`.
 *
   * We intentionally do not keep a `dt_dev_pixelpipe_iop_t *` across that signal boundary. Piece objects
   * belong to one concrete pipe graph instance and may disappear when the preview pipe is resynchronized
   * or rebuilt. The stable locator is therefore the sealed `piece->global_hash`, which lets signal
   * subscribers reopen the current piece from the current pipe graph when they consume the ready state.
   *
   * This state is GUI-only. Export/headless code paths never own or mutate it.
   */
  struct
  {
    struct dt_iop_module_t *module;
    struct dt_iop_color_picker_t *picker;
    GtkWidget *widget;
    int kind;
    int picker_cst;
    gboolean enabled;
    gboolean update_pending;
    guint refresh_idle_source;

    struct dt_colorpicker_sample_t *primary_sample;
    GSList *samples;
    struct dt_colorpicker_sample_t *selected_sample;
    gboolean display_samples;
    gboolean live_samples_enabled;
    gboolean restrict_histogram;
    /* draw the crosses on the pixels holding the extremes the active picker reads or shows */
    gboolean display_extremes;
    struct dt_lib_module_t *histogram_module;
    gboolean (*refresh_global_picker)(struct dt_lib_module_t *self);

    uint64_t piece_hash;
    uint64_t wait_input_hash;
    uint64_t wait_output_hash;
    dt_dev_pixelpipe_cache_wait_t input_wait;
    dt_dev_pixelpipe_cache_wait_t output_wait;

    struct dt_iop_module_t *pending_module;
    struct dt_dev_pixelpipe_t *pending_pipe;

    /* Raw-norm positions of the module-input pixels holding each RGB channel's minimum
     * (`extreme_points[0]`) and maximum (`extreme_points[1]`) over the last input sample of
     * `extremes_picker` -- for the global picker, the scope stage's pixels holding the statistic
     * it shows. `extremes_valid` holds the dt_iop_color_picker_extremes_t flags located;
     * `extremes_channel` is the channel whose extreme decided the module's value, -1 when unknown.
     * `extreme_pixels` holds all the channels of those pixels, as the module or the scope read them. */
    float extreme_points[2][3][2];
    float extreme_pixels[2][3][4];
    int extremes_valid;
    int extremes_channel;
    const struct dt_iop_color_picker_t *extremes_picker;

    /* The button gesture in progress on the image, for the picker that is on. A press decides
     * nothing for a picker that takes a point or an area: `phase` (a
     * dt_iop_color_picker_pointer_t) stays PENDING until the pointer leaves `slop` around
     * `anchor`, which makes it an area, or the button comes up, which makes it a point. While
     * an area is stretched, `anchor` is its fixed corner. Image-normalised, like the events. */
    struct
    {
      int phase;
      float anchor[2];
      float slop[2];
    } pointer;

    /* The picker was turned on by the picking modifier rather than by its button, so the
     * modifier coming up turns it off again. `gesture_ending` records that the modifier DID
     * come up while that could not be done yet -- the button was still down, or the sample had
     * not come back -- so whichever happens last does it. From then on the picker is only
     * waiting for its sample: it no longer shows on the image nor takes its clicks. */
    gboolean gesture_armed;
    gboolean gesture_ending;
    /* The gesture was begun by the focused module, which claims every click on the image and
     * named its picker itself, rather than by the view. Such a module draws its own cursor and
     * goes on drawing it while the picker owns the image. */
    gboolean gesture_by_module;
    /* Bounds the wait for that sample: a sample that never comes back must not leave the
     * picker on for good. */
    guint gesture_timeout_source;
  } color_picker;

  /* proxy for communication between plugins and develop/darkroom */
  struct
  {
    // snapshots plugin hooks
    struct
    {
      // this flag is set by snapshot plugin to signal that expose of darkroom
      // should store cairo surface as snapshot to disk using filename.
      gboolean request;
      const gchar *filename;
    } snapshot;

    // masks plugin hooks
    struct
    {
      struct dt_lib_module_t *module;
      /* treview list refresh */
      void (*list_change)(struct dt_lib_module_t *self);
      void (*list_remove)(struct dt_lib_module_t *self, int formid, int parentid);
      void (*list_update)(struct dt_lib_module_t *self);
      /* selected forms change */
      void (*selection_change)(struct dt_lib_module_t *self, struct dt_iop_module_t *module, const int selectid, const int throw_event);
      /* is the shape manager's window on screen? The darkroom draws the mask overlays while the
         user is looking at it, the way it used to while its panel section was expanded. */
      gboolean (*is_visible)(struct dt_lib_module_t *self);
    } masks;

    // what is the ID of the module currently doing pipeline chromatic adaptation ?
    // this is to prevent multiple modules/instances from doing white balance globally.
    // only used to display warnings in GUI of modules that should probably not be doing white balance
    struct dt_iop_module_t *chroma_adaptation;

    // is the WB module using D65 illuminant and not doing full chromatic adaptation ?
    gboolean wb_is_D65;
    dt_aligned_pixel_t wb_coeffs;

  } proxy;

  // for the overexposure indicator
  struct
  {
    GtkWidget *floating_window, *button; // yes, having gtk stuff in here is ugly. live with it.

    gboolean enabled;
    dt_dev_overexposed_colorscheme_t colorscheme;
    float lower;
    float upper;
    dt_clipping_preview_mode_t mode;
  } overexposed;

  // for the raw overexposure indicator
  struct
  {
    GtkWidget *floating_window, *button; // yes, having gtk stuff in here is ugly. live with it.

    gboolean enabled;
    dt_dev_rawoverexposed_mode_t mode;
    dt_dev_rawoverexposed_colorscheme_t colorscheme;
    float threshold;
  } rawoverexposed;

  struct
  {
    GtkWidget *floating_window, *button; // 10 years later, still ugly

    float brightness;
    int border;
  } display;

  // ISO 12646-compliant colour assessment conditions
  struct
  {
    GtkWidget *button; // yes, ugliness is the norm. what did you expect ?
    gboolean enabled;
  } iso_12646;

  // the display profile related things (softproof, gamut check, profiles ...)
  struct
  {
    GtkWidget *floating_window, *softproof_button, *gamut_button;
  } profile;

  // progress bar
  struct 
  {
    int total, completed;
  } progress;

  gboolean darkroom_skip_mouse_events; // skip mouse events for masks
  gboolean mask_lock;

  cairo_surface_t *image_surface;

  /* Composed geometry, GUI thread only: where the GUI gets sizes and coordinates from.
   * Appended at the end of this struct deliberately -- IOP plugins are compiled against this
   * layout, so a field inserted anywhere else silently shifts what they read. See
   * develop/geometry/geometry.h and doc/geometry-service.md. NULL on non-gui devs. */
  struct dt_geometry_chain_t *geometry_chain;
} dt_develop_t;

static inline uint64_t dt_dev_get_history_hash(const dt_develop_t *dev)
{
  return dt_atomic_get_uint64(&dev->history_hash);
}

static inline void dt_dev_set_history_hash(dt_develop_t *dev, const uint64_t history_hash)
{
  dt_atomic_set_uint64(&dev->history_hash, history_hash);
}

#ifdef __cplusplus
extern "C" {
#endif

void dt_dev_init(dt_develop_t *dev, int32_t gui_attached);
void dt_dev_cleanup(dt_develop_t *dev);
GList *dt_dev_load_modules(dt_develop_t *dev);

typedef enum dt_dev_image_storage_t
{
  DT_DEV_IMAGE_STORAGE_OK = 0,
  DT_DEV_IMAGE_STORAGE_MIPMAP_NOT_FOUND = 1,
  DT_DEV_IMAGE_STORAGE_DB_NOT_READ = 2,
} dt_dev_image_storage_t;

// Optionally prefetch `DT_MIPMAP_FULL`, then refresh dev->image_storage from the image cache.
// Returns a status code to differentiate missing source image data from DB/cache failures.
// @p read_status, when not NULL, receives why the full-size read failed (`CACHE_FULL`, the loader's
// reason...), DT_IMAGEIO_OK once it succeeded; it is not written when that read did not run.
dt_dev_image_storage_t dt_dev_ensure_image_storage(dt_develop_t *dev, const int32_t imgid,
                                                   dt_imageio_retval_t *read_status);

// Start background pipeline threads. They run fulltime until we close darkroom,
// so no need to recall that
void dt_dev_start_all_pipelines(dt_develop_t *dev);

// Load the image and read its history. On failure nothing is read, not even dev->image_storage:
// a pipe must not run on that dev. @p read_status as for dt_dev_ensure_image_storage().
dt_dev_image_storage_t dt_dev_load_image(dt_develop_t *dev, const int32_t imgid, dt_imageio_retval_t *read_status);
/** checks if provided imgid is the image currently in develop */
int dt_dev_is_current_image(dt_develop_t *dev, int32_t imgid);

void dt_dev_get_processed_size(const dt_develop_t *dev, int *procw, int *proch);

float dt_dev_get_zoom_scale(const dt_develop_t *dev, gboolean preview);

// Set all the params of a backbuffer at once
void dt_dev_set_backbuf(dt_backbuf_t *backbuf, const int width, const int height, const size_t bpp, 
                        const int64_t hash, const int64_t history_hash);

/**
 * @brief Coordinate conversion helpers between widget, normalized image, and absolute image spaces.
 * 
 * Widget space is assumed to be the darkroom center view and doesn't account for borders, zooming, panning, etc.
 * RAW space is the full-resolution input fed to the pipeline.
 * Image space is the output image resulting from applying a full history over the full-resolution input.
 * Preview space is the downscaled output image preview as displayed in darkroom.
 * 
 * @param dev develop instance
 * @param points pointer to num_points coordinate pairs stored as {x, y}; data is modified in place.
 * @param num_points number of coordinate pairs referenced by points.
 */
void dt_dev_coordinates_widget_to_image_norm(dt_develop_t *dev, float *points, size_t num_points);
/**
 * @brief Convert a widget-space distance to processed-image pixels.
 *
 * @details
 * Mouse drags and GUI handle sizes are expressed in darkroom logical pixels.
 * Interactive modules compare them against image data, so this helper applies
 * the current widget zoom once in the develop API instead of duplicating the
 * same division in every callback.
 *
 * @param dev the develop instance
 * @param points pointer to num_points delta pairs stored as {dx, dy}; data is modified in place.
 * @param num_points number of delta pairs referenced by points.
 */
void dt_dev_coordinates_widget_delta_to_image_delta(dt_develop_t *dev, float *points, size_t num_points);
void dt_dev_coordinates_image_norm_to_widget(dt_develop_t *dev, float *points, size_t num_points);
void dt_dev_coordinates_image_norm_to_image_abs(dt_develop_t *dev, float *points, size_t num_points);
void dt_dev_coordinates_image_abs_to_image_norm(dt_develop_t *dev, float *points, size_t num_points);
void dt_dev_coordinates_raw_abs_to_raw_norm(dt_develop_t *dev, float *points, size_t num_points);
void dt_dev_coordinates_raw_norm_to_raw_abs(dt_develop_t *dev, float *points, size_t num_points);
void dt_dev_coordinates_image_norm_to_raw_norm(dt_develop_t *dev, float *points, size_t num_points);
void dt_dev_coordinates_raw_norm_to_image_norm(dt_develop_t *dev, float *points, size_t num_points);
void dt_dev_coordinates_image_norm_to_preview_abs(dt_develop_t *dev, float *points, size_t num_points);
void dt_dev_coordinates_preview_abs_to_image_norm(dt_develop_t *dev, float *points, size_t num_points);
void dt_dev_coordinates_image_abs_to_raw_norm(dt_develop_t *dev, float *points, size_t num_points);

/**
 * @brief Get a point position from widget space to preview buffer space [0..1].
 * 
 * NOTE: The input point coordinates are without border subtraction.
 * 
 * @param dev the develop instance
 * @param px the x point coordinate in widget space, with no border subtraction.
 * @param py the y point coordinate in widget space, with no border subtraction.
 * @param mouse_x the returned x point coordinate relative to processed image [0..1].
 * @param mouse_y the returned y point coordinate relative to processed image [0..1].
 */
void dt_dev_retrieve_full_pos(dt_develop_t *dev, const int px, const int py, float *mouse_x, float *mouse_y);

void dt_dev_configure_real(dt_develop_t *dev, int wd, int ht);
#define dt_dev_configure(dev, wd, ht) DT_DEBUG_TRACE_WRAPPER(DT_DEBUG_DEV, dt_dev_configure_real, (dev), (wd), (ht))

/**
 * @brief Ensure that the current ROI position is within allowed bounds .
 * 
 * @param dev the develop instance
 * @param dev_x the normalized x position of ROI
 * @param dev_y the normalized y position of ROI
 * @param box_w the width of navigation's box
 * @param box_h the height of navigation's box
 */
void dt_dev_check_zoom_pos_bounds(dt_develop_t *dev, float *dev_x, float *dev_y, float *box_w, float *box_h);

/** Clamp the viewport centre against the box visible at the current zoom. Returns TRUE when
 *  the centre moved. */
gboolean dt_dev_clamp_viewport_center(dt_develop_t *dev);

/*
 * modulegroups helpers
 */
/** request modulegroups to show the group of the given module */
void dt_dev_modulegroups_switch_tab(dt_develop_t *dev, struct dt_iop_module_t *module);
/** reorder the module list */
void dt_dev_signal_modules_moved(dt_develop_t *dev);

/** request snapshot */
void dt_dev_snapshot_request(dt_develop_t *dev, const char *filename);

/*
 * masks plugin hooks
 */
void dt_dev_masks_list_change(dt_develop_t *dev);
void dt_dev_masks_list_update(dt_develop_t *dev);
void dt_dev_masks_list_remove(dt_develop_t *dev, int formid, int parentid);
void dt_dev_masks_selection_change(dt_develop_t *dev, struct dt_iop_module_t *module, const int selectid, const int throw_event);
/* FALSE when no shape manager is registered, which is also the answer when its window is closed */
gboolean dt_dev_masks_manager_is_visible(dt_develop_t *dev);

/** integrity hash of the forms/shapes stack */
void dt_dev_masks_update_hash(dt_develop_t *dev);

/*
 * multi instances
 */
/** duplicate a existent module */
struct dt_iop_module_t *dt_dev_module_duplicate(dt_develop_t *dev, struct dt_iop_module_t *base);
/** remove an existent module */
void dt_dev_module_remove(dt_develop_t *dev, struct dt_iop_module_t *module);
/** same, but for all modules */
void dt_dev_modules_update_multishow(dt_develop_t *dev);

/** generates item multi-instance name without mnemonics */
gchar *dt_dev_get_multi_name(const struct dt_iop_module_t *module);
/** Get the module multi name, or the module name if no multi name is provided */
gchar *dt_history_item_get_name(const struct dt_iop_module_t *module);
gchar *dt_history_item_get_name_html(const struct dt_iop_module_t *module);

/** generate item multi-instance name with mnemonics, for Gtk labels */
gchar *dt_history_item_get_label(const struct dt_iop_module_t *module);


/*
 * distort functions
 */
/** apply all transforms to the specified points (in virtual preview-pipe space) */
int dt_dev_coordinates_raw_abs_to_image_abs(dt_develop_t *dev, float *points, size_t points_count);
/** reverse apply all transforms to the specified points (in virtual preview-pipe space) */
int dt_dev_coordinates_image_abs_to_raw_abs(dt_develop_t *dev, float *points, size_t points_count);
/** reverse apply all transforms to the specified points (in virtual preview-pipe space), but we can specify iop with priority between pmin and pmax. in/out as `dt_dev_coordinates_raw_abs_to_image_abs` */
int dt_dev_distort_transform_plus(const struct dt_dev_pixelpipe_t *pipe, const double iop_order, const int transf_direction,
                                  float *points, size_t points_count);
/** same fct, but can only be called from a distort_transform function called by dt_dev_distort_transform_plus */
int dt_dev_distort_transform_locked(const struct dt_dev_pixelpipe_t *pipe, const double iop_order,
                                    const int transf_direction, float *points, size_t points_count);
/** same fct as `dt_dev_coordinates_image_abs_to_raw_abs`, but we can specify iop with priority between pmin and pmax.*/
int dt_dev_distort_backtransform_plus(const struct dt_dev_pixelpipe_t *pipe, const double iop_order, const int transf_direction,
                                      float *points, size_t points_count);

/**
 * @brief GUI-side bounded transform folds. Ask the geometry service, fall back to the pixel-less
 * pipe. Same iop_order bound and direction modes as dt_dev_distort_transform_plus().
 *
 * The only way a GUI asks for a composed transform.
 */
int dt_dev_distort_transform_gui(struct dt_develop_t *dev, const double iop_order,
                                 const int transf_direction, float *points, size_t points_count);
int dt_dev_distort_backtransform_gui(struct dt_develop_t *dev, const double iop_order,
                                     const int transf_direction, float *points, size_t points_count);

/**
 * @brief One module's own input and output rectangles at full resolution, from the geometry
 * service.
 *
 * Replaces resolving a piece and reading piece->buf_in / piece->buf_out. Returns FALSE when the
 * service has none, leaving the out-params untouched -- a disabled or absent module has no
 * rectangles, and a caller that draws anyway draws somewhere arbitrary.
 */
gboolean dt_dev_module_geometry_gui(struct dt_develop_t *dev, struct dt_iop_module_t *module,
                                    dt_iop_roi_t *in, dt_iop_roi_t *out);

/**
 * @brief The developed image's full-resolution size for a GUI caller: the geometry service,
 * then the published record, in that order of freshness. FALSE when neither has one.
 */
gboolean dt_dev_processed_size_gui(struct dt_develop_t *dev, int *width, int *height);

/** get the iop_pixelpipe instance corresponding to the iop in the given pipe */
struct dt_dev_pixelpipe_iop_t *dt_dev_distort_get_iop_pipe(struct dt_dev_pixelpipe_t *pipe,
                                                           struct dt_iop_module_t *module);

/*
 *   history undo support helpers for darkroom
 */

/* all history change must be enclosed into a start / end call */
void dt_dev_undo_start_record(dt_develop_t *dev);
void dt_dev_undo_end_record(dt_develop_t *dev);

// Getter and setter for global mask lock (GUI)
// Can be overriden by key accels

gboolean dt_masks_get_lock_mode(dt_develop_t *dev);
void dt_masks_set_lock_mode(dt_develop_t *dev, gboolean mode);

// Count all the mask forms used x history entries, up to a certain threshold.
// Stop counting when the threshold is reached, for performance.
guint dt_dev_mask_history_overload(GList *dev_history, guint threshold);

// Write the `darktable|changed` tag on the current picture upon history modification
void dt_dev_append_changed_tag(const int32_t imgid);

// This needs to run after `dt_dev_pixelpipe_get_roi_out()` so `pipe->processed_width`
// and `pipe->processed_height` are defined.
// Natural scale is the rescaling factor such that the full-res pipeline output
// (real or virtual) fits within darkroom widget area (minus borders/margins)
float dt_dev_get_natural_scale(dt_develop_t *dev);

// Get the final size of the main thumbnail that fits within darkroom central widget
// Needs to be recomputed when module parameters change (for modules changing ROI)
// or when the widget is resized.
int dt_dev_get_thumbnail_size(dt_develop_t *dev);

/**
 * @brief Tell whether a GUI-attached pipe currently targets the darkroom preview-sized output.
 *
 * @details
 * GUI modules must no longer assume that `dev->preview_pipe` is the only pipe producing the
 * full-image downsampled preview. When the main pipe renders the same geometry, it must follow
 * the same heuristics.
 *
 * Pass `roi` when the caller already knows the current output ROI for this processing run.
 * Pass `NULL` to fall back to the pipe backbuffer size from the last completed run.
 */
gboolean dt_dev_pixelpipe_has_preview_output(const dt_develop_t *dev, const struct dt_dev_pixelpipe_t *pipe,
                                             const struct dt_iop_roi_t *roi);

/**
 * @brief Tell whether the darkroom main and preview pipes currently target the same GUI output.
 *
 * @details
 * When both pipes would render the same geometry, preview must run first so the main pipe can
 * reuse its backbuffer instead of recomputing the same image concurrently.
 */
gboolean dt_dev_pipelines_share_preview_output(dt_develop_t *dev);

/**
 * @brief Get the overlay scale factor in GUI logical coordinates.
 *
 * @details This is the GUI-space scale used to draw preview overlays from the
 * raster backbuffer dimensions stored in the pipeline ROI.
 *
 * @param dev the develop instance
 * @return float :the overlay scale factor
 */
float dt_dev_get_overlay_scale(dt_develop_t *dev);

/**
 * @brief Convert a darkroom scaling factor to GUI logical zoom.
 *
 * @details
 * Pipeline zoom is tracked in raster-space units. Gtk callbacks and overlay
 * drawing operate in logical widget coordinates, so the ppd correction belongs
 * here rather than at every interactive call site.
 *
 * @param dev the develop instance
 * @param scaling the darkroom scaling factor to evaluate
 * @return float : the GUI logical zoom
 */
float dt_dev_get_widget_zoom_scale(const dt_develop_t *dev, float scaling);

/**
 * @brief Get the center of the darkroom widget in logical coordinates.
 *
 * @param dev the develop instance
 * @param point returned widget center stored as {x, y}
 */
void dt_dev_get_widget_center(const dt_develop_t *dev, float *point);

/**
 * @brief Get the displayed image rectangle in darkroom widget coordinates.
 *
 * @details
 * Input callbacks often need to know whether the pointer is inside the image
 * or in the margin area. This exposes the current displayed backbuffer
 * footprint in logical coordinates, including the ppd conversion.
 *
 * @param dev the develop instance
 * @param width the current darkroom widget width
 * @param height the current darkroom widget height
 * @param box returned image box stored as {x, y, width, height}
 */
void dt_dev_get_image_box_in_widget(const dt_develop_t *dev, int32_t width, int32_t height, float *box);

/**
 * @brief Get the scale factor that maps preview-buffer pixels to GUI coordinates.
 *
 * @details The pipeline ROI is stored in raster pixels. GUI drawing still
 * happens in Gtk logical coordinates, so this helper exposes the explicit
 * raster-to-GUI conversion used by overlays.
 *
 * @param dev the develop instance
 * @return float : the fit scale factor
 */
float dt_dev_get_fit_scale(dt_develop_t *dev);

// Get the current pipeline zoom factor in image-space units ( scaling * natural_scale ).
float dt_dev_get_zoom_level(const dt_develop_t *dev);

// Reset darkroom ROI scaling and position
void dt_dev_reset_roi(dt_develop_t *dev);

/**
 * @brief Convert a full ROI object between pipeline raster coordinates and GUI logical coordinates.
 *
 * @details The pipeline stores ROI geometry in real buffer pixels while Gtk events and drawing
 * use logical coordinates. x/y/width/height cross that boundary through the ppd factor, while
 * roi->scale remains the same because it expresses image-space sampling, not GUI density.
 *
 * @param dev the develop instance carrying the ppd factor
 * @param roi_in the source ROI
 * @param roi_out the converted ROI
 * @param from the source coordinate space
 * @param to the destination coordinate space
 */
void dt_dev_convert_roi(const dt_develop_t *dev, const dt_iop_roi_t *roi_in, dt_iop_roi_t *roi_out,
                        const dt_dev_roi_space_t from, const dt_dev_roi_space_t to);

/**
 * @brief Clip the view to the ROI.
 * WARNING: this must be done before any translation.
 * 
 * @param dev the develop instance
 * @param cr the cairo context to clip on
 * @param width the view width
 * @param height the view height
 * @return gboolean TRUE if the image dimension are 0x0
 */
gboolean dt_dev_clip_roi(dt_develop_t *dev, cairo_t *cr, int32_t width, int32_t height);

/**
 * @brief Scale the ROI to fit within given width/height, centered.
 * 
 * @param dev the develop instance
 * @param cr the cairo context to draw on
 * @param width the widget width
 * @param height the widget height
 * @return gboolean TRUE if the image dimension are 0x0
 */
gboolean dt_dev_rescale_roi(dt_develop_t *dev, cairo_t *cr, int32_t width, int32_t height);

/**
 * @brief Scale the ROI to fit the input size within given width/height, centered.
 * 
 * @param dev the develop instance
 * @param cr the cairo context to draw on
 * @param width the widget width
 * @param height the widget height
 * @return gboolean TRUE if the image dimension are 0x0
 */
gboolean dt_dev_rescale_roi_to_input(dt_develop_t *dev, cairo_t *cr, int32_t width, int32_t height);

/**
 * @brief Ensure that the current zoom level is within allowed bounds (for scrolling).
 * 
 * @param dev the develop instance
 * @return gboolean TRUE if the zoom level was adjusted, FALSE otherwise
 */
gboolean dt_dev_check_zoom_scale_bounds(dt_develop_t *dev);

/**
 * @brief Convert absolute output-image coordinates to input image space by
 * calling `dt_dev_coordinates_image_abs_to_raw_abs()` directly, then normalize with
 * `dt_dev_coordinates_raw_abs_to_raw_norm()` when normalized raw coordinates
 * are required.
 */

// Update the mouse bounding box size according to current zoom level, dpp and DPI.
void dt_dev_update_mouse_effect_radius(dt_develop_t *dev);

/** The darkroom's current dt_develop_t, owned by the application orchestrator.
 * Declared here rather than reached through `darktable.develop` so that modules and
 * libraries do not have to include darktable.h -- and therefore the whole
 * application -- just to find the image being edited. Implemented in
 * darktable.c. Returns NULL outside darkroom. */
struct dt_develop_t *dt_dev_get_global(void);

/** Publish `dev` as the live darkroom develop. Only the views that own that lifetime
 * call this: darkroom's enter(), and studio_capture's enter()/leave() swap. Pass NULL
 * to clear. Does NOT take ownership. */
void dt_dev_set_global(struct dt_develop_t *dev);

#ifdef __cplusplus
}
#endif

#endif // DT_DEVELOP_DEVELOP_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

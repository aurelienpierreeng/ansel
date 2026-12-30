/*
    This file is part of darktable,
    Copyright (C) 2009-2013 johannes hanika.
    Copyright (C) 2010-2012 Henrik Andersson.
    Copyright (C) 2011 Edouard Gomez.
    Copyright (C) 2011-2012 Jérémy Rosen.
    Copyright (C) 2011 Robert Bieber.
    Copyright (C) 2011 Rostyslav Pidgornyi.
    Copyright (C) 2011-2014, 2016, 2018-2019 Tobias Ellinghaus.
    Copyright (C) 2011-2017 Ulrich Pegelow.
    Copyright (C) 2012-2013, 2019-2021 Aldric Renaudin.
    Copyright (C) 2012 Richard Wonka.
    Copyright (C) 2013, 2018-2022 Pascal Obry.
    Copyright (C) 2013-2016 Roman Lebedev.
    Copyright (C) 2013 Simon Spannagel.
    Copyright (C) 2014, 2021 Dan Torop.
    Copyright (C) 2014 Mikhail Trishchenkov.
    Copyright (C) 2016 Pedro Côrte-Real.
    Copyright (C) 2017-2019 Edgardo Hoszowski.
    Copyright (C) 2019-2020 Heiko Bauke.
    Copyright (C) 2020, 2022-2026 Aurélien PIERRE.
    Copyright (C) 2020, 2022 Chris Elston.
    Copyright (C) 2020-2022 Diederik Ter Rahe.
    Copyright (C) 2020 Harold le Clément de Saint-Marcq.
    Copyright (C) 2020 Philippe Weyland.
    Copyright (C) 2020-2021 Ralf Brown.
    Copyright (C) 2021-2022 Hanno Schwalm.
    Copyright (C) 2021 Marco.
    Copyright (C) 2021 Mark-64.
    Copyright (C) 2021 Paolo DePetrillo.
    Copyright (C) 2021 Sakari Kapanen.
    Copyright (C) 2022 luzpaz.
    Copyright (C) 2022 Martin Bařinka.
    Copyright (C) 2022 Philipp Lutz.
    Copyright (C) 2023 Luca Zulberti.
    Copyright (C) 2024-2025 Alynx Zhou.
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

#ifndef DT_DEVELOP_IMAGEOP_H
#define DT_DEVELOP_IMAGEOP_H

#include <gmodule.h>
#include <gtk/gtk.h>
#include <sched.h>
#include <stddef.h>
#include <stdint.h>

#include "system/dtpthread.h"
#include "common/logging.h"
#include "system/mem_alloc.h"
#include "system/simd.h"

#include "common/introspection.h"
#include "common/gui_module_api.h"
#include "common/opencl.h"

#include "history/history.h"   // dt_dev_operation_t, both structs' `op` member
#include "pixel/format.h"
#include "develop/pixelpipe_hb.h"

#ifdef __cplusplus
extern "C" {
#endif

struct dt_develop_t;
struct dt_dev_pixelpipe_t;
struct dt_dev_pixelpipe_iop_t;
struct dt_develop_blend_params_t;
struct dt_develop_tiling_t;
struct dt_iop_color_picker_t;
/* develop/geometry/geometry.h -- named by the geometry_record() vtable entry. Declared HERE,
 * not only in iop_api.h: that header's forward declarations live inside its FULL_API_H block,
 * which the struct-body expansion of the X-macro does not compile, so the first mention would
 * otherwise be inside a function prototype -- C scopes that to the prototype and the resulting
 * type is distinct from every other declaration of the same name. */
struct dt_geometry_record_t;

typedef enum dt_iop_module_header_icons_t
{
  IOP_MODULE_SWITCH = 0,
  IOP_MODULE_ICON,
  IOP_MODULE_LABEL,
  IOP_MODULE_MASK,
  IOP_MODULE_INSTANCE,
  IOP_MODULE_RESET,
  IOP_MODULE_PRESETS,
  IOP_MODULE_LAST
} dt_iop_module_header_icons_t;

/**
 * @brief Get the size of one current-grid pixel in full-resolution image pixels.
 *
 * @details `pipe->iscale` tracks how much the pipeline input was already
 * downsampled when the mipmap cache selected the source buffer. `roi_in->scale`
 * then applies the per-module raster scaling on top of that buffer. Modules
 * that author radii or frequencies in original-image pixels should derive
 * their current working scale from this ratio and clamp it locally only when
 * they explicitly want to avoid magnifying the effect above 100%.
 *
 * @param pipe current pixelpipe input contract.
 * @param roi_in input ROI currently processed by the module.
 *
 * @return float current-grid pixel footprint expressed in full-resolution image
 * pixels.
 */
float dt_dev_get_module_scale(const struct dt_dev_pixelpipe_t *pipe, const dt_iop_roi_t *roi_in);

/**
 * @brief Get this piece's raw CFA filters descriptor, phase-corrected for its current crop.
 *
 * @details `piece->dsc_in.filters`/`xtrans` only carries the fixed sensor border trim
 * (baked in once by rawprepare from the immutable image descriptor) — never the dynamic
 * offset a downstream geometry module (lens.cc's `scale`, crop, ashift...) may impose on
 * this piece's `roi_in` through backward ROI planning. That offset cannot be folded into
 * `dsc_in`/`dsc_out` once and for all: those are settled by a single pipe-wide pass that
 * runs before/independently of per-tile ROI refinement, so a value baked in there would be
 * correct for at most one tile and silently wrong for every other tile once the piece is
 * large enough to get tiled. It must instead be recomputed fresh, from this call's own
 * `roi_in`, every time a "tile-local" pixel algorithm needs it — one that indexes the CFA
 * by plain row/col with no ROI awareness of its own (RCD, LMMSE, PPG, AMaZE, the Bayer
 * downsample path, highlights' laplacian/harmonic Bayer reconstruction...).
 *
 * Do NOT call this for "self-correcting" algorithms that already take `roi_in`/an explicit
 * x,y and add it themselves at each lookup (VNG, Markesteijn/FDC, passthrough-color, the
 * X-Trans downsample path, green-equilibration, FCxtrans-based code in general) — they must
 * keep reading `piece->dsc_in.filters`/`xtrans` directly, or the offset gets applied twice.
 *
 * @param piece the pipeline piece currently processing (its `dsc_in.filters` is the
 * fixed-trim-only source table).
 * @param roi_in this call's own input ROI — the tile's, when tiled, not the untiled request.
 *
 * @return uint32_t the dcraw-style Bayer filter word, rotated for `roi_in->x/y`. Passed
 * through unchanged (X-Trans sentinel `9u` is a no-op input) when the sensor is X-Trans;
 * read `piece->dsc_in.xtrans` directly in that case, already phase-correct via `roi_in`.
 */
uint32_t dt_dev_get_roi_filters(const struct dt_dev_pixelpipe_iop_t *piece, const dt_iop_roi_t *roi_in);

/** module group */
typedef enum dt_iop_group_t
{
  IOP_GROUP_NONE = 0,
  IOP_GROUP_TONES = 1,
  IOP_GROUP_FILM = 2,
  IOP_GROUP_COLOR = 3,
  IOP_GROUP_REPAIR = 4,
  IOP_GROUP_SHARPNESS = 5,
  IOP_GROUP_EFFECTS = 6,
  IOP_GROUP_TECHNICAL= 7,
  IOP_GROUP_LAST
} dt_iop_group_t;

/** module tags */
typedef enum dt_iop_tags_t
{
  IOP_TAG_NONE = 0,
  IOP_TAG_DISTORT = 1 << 0,
  IOP_TAG_DECORATION = 1 << 1,
  IOP_TAG_CLIPPING = 1 << 2,

  // might be some other filters togglable by user?
  // IOP_TAG_SLOW       = 1<<3,
  // IOP_TAG_DETAIL_FIX = 1<<3,
} dt_iop_tags_t;

/** module tags */
typedef enum dt_iop_flags_t
{
  IOP_FLAGS_NONE = 0,

  /** Flag for the iop module to be enabled/included by default when creating a style */
  IOP_FLAGS_INCLUDE_IN_STYLES = 1 << 0,
  IOP_FLAGS_SUPPORTS_BLENDING = 1 << 1, // Does provide blending modes
  IOP_FLAGS_DEPRECATED = 1 << 2,
  IOP_FLAGS_ALLOW_TILING = 1 << 3, // Does allow tile-wise processing (valid for CPU and GPU processing)
  IOP_FLAGS_HIDDEN = 1 << 4,       // Hide the iop from userinterface
  IOP_FLAGS_TILING_FULL_ROI = 1 << 5, // Tiling code has to expect arbitrary roi's for this module (incl. flipping, mirroring etc.)
  IOP_FLAGS_ONE_INSTANCE = 1 << 6,       // The module doesn't support multiple instances
  IOP_FLAGS_PREVIEW_NON_OPENCL = 1 << 7, // Preview pixelpipe of this module must not run on GPU but always on CPU
  IOP_FLAGS_NO_HISTORY_STACK = 1 << 8,   // This iop will never show up in the history stack
  IOP_FLAGS_NO_MASKS = 1 << 9,           // The module doesn't support masks (used with SUPPORT_BLENDING)
  IOP_FLAGS_TAKE_NO_INPUT = 1 << 10,     // The module doesn't use input
  IOP_FLAGS_UNSAFE_COPY = 1 << 11,       // Unsafe to copy as part of history
  IOP_FLAGS_GUIDES_SPECIAL_DRAW = 1 << 12, // handle the grid drawing directly
  // The module draws shapes in the mask group of its blend params for itself, whether it blends or not: they are
  // committed to history unconditionally, and copied, deleted and hashed with it as a blending module's are.
  IOP_FLAGS_INTERNAL_MASKS = 1 << 13,
  IOP_FLAGS_CPU_WRITES_OPENCL = 1 << 14  // Special case where the process() CPU path inits OpenCL vRAM output cache too
} dt_iop_flags_t;

typedef struct dt_iop_gui_data_t
{
  // "base type" for all dt_iop_XXXX_gui_data_t types used by iops
  // to avoid compiler error about different sizes of empty structs between C and C++, we need at least one member
  int dummy;
} dt_iop_gui_data_t;

typedef void dt_iop_data_t;
typedef void dt_iop_global_data_t;

/** color picker request */
typedef enum dt_dev_request_colorpick_flags_t
{
  DT_REQUEST_COLORPICK_OFF = 0,   // off
  DT_REQUEST_COLORPICK_MODULE = 1 // requested by module (should take precedence)
} dt_dev_request_colorpick_flags_t;

/* dt_iop_colorspace_type_t moved to pixel/format.h: it tags a pixel buffer's colour
 * space, which is a layer-2 concept, and colorprofiles/iop_profile.h needs it. */


/** The per-operation half of a module: everything that exists once, whatever the image.
 *  Modules are linked into lib_ansel and bound at startup by dt_iop_load_modules_so();
 *  there is no dlopen handle to cache any more. See doc/static-iop.md. */
typedef struct dt_iop_module_so_t
{
  // Needs to stay on top for casting
  dt_gui_module_t common_fields;

#define INCLUDE_API_FROM_MODULE_H
#include "iop/iop_api.h"

  /** string identifying this operation. */
  dt_dev_operation_t op;
  /** other stuff that may be needed by the module, not only in gui mode. inited only once, has to be
   * read-only then. */
  dt_iop_global_data_t *data;
  /** gui is also only inited once at startup. */
//  dt_iop_gui_data_t *gui_data;
  /** which results in this widget here, too. */

  int (*process_plain)(struct dt_iop_module_t *self, const struct dt_dev_pixelpipe_t *pipe,
                       const struct dt_dev_pixelpipe_iop_t *piece, const void *const i, void *const o);

  // introspection related data
  gboolean have_introspection;
} dt_iop_module_so_t;

typedef struct dt_iop_module_t
{
  // Needs to stay on top for casting
  dt_gui_module_t common_fields;

#define INCLUDE_API_FROM_MODULE_H
#include "iop/iop_api.h"

  /** string identifying this operation. */
  dt_dev_operation_t op;
  /** Identifies the FAMILY this module belongs to: a module and every extra instance
   * duplicated from it share one value, and it is what the history stack matches on.
   * Assigned once per base module at load time from dt_develop_t::iop_instance.
   * Distinct from multi_priority, which orders the members WITHIN a family. Two different
   * base modules sharing this value collide in history -- see dt_dev_module_duplicate(),
   * which derives the next multi_priority by scanning for `mod->instance == base->instance`. */
  int32_t instance;
  /** order of the module on the pipe. the pipe will be sorted by iop_order. */
  int iop_order;
  /** module sets this if the enable checkbox should be hidden. */
  int32_t hide_enable_button;
  /** set to DT_REQUEST_COLORPICK_MODULE if you want an input color picked during next eval. gui mode only. */
  dt_dev_request_colorpick_flags_t request_color_pick;
  /** (bitwise) set if you want an histogram generated during next eval */
  dt_dev_request_flags_t request_histogram;
  /** set to 1 if you want the mask to be transferred into alpha channel during next eval. gui mode only. */
  int request_mask_display;
  /** set to 1 if the pipeline cache needs to be bypassed for downstream modules starting from this module*/
  gboolean bypass_cache;
  /** opaque, module-owned value folded into the pipeline hash next to bypass_cache. bypass_cache
   *  is a single shared boolean, so switching between several GUI-only preview states that all
   *  keep it TRUE (e.g. retouch's mask/wavelet-scale/suppress toggles) leaves the hash unchanged
   *  and the displayed frame stale even though different pixels were just recomputed underneath.
   *  Set via dt_iop_set_cache_bypass_variant() to disambiguate those states; meaningless to
   *  generic pipeline code otherwise. */
  int bypass_cache_variant;
  /** place to store the picked color of module input. */
  dt_aligned_pixel_t picked_color, picked_color_min, picked_color_max;
  /** place to store the picked color of module output (before blending). */
  dt_aligned_pixel_t picked_output_color, picked_output_color_min, picked_output_color_max;
  /** pointer to pre-module histogram data; if available: histogram_bins_count bins with 4 channels each */
  uint32_t *histogram;
  /** stats of captured histogram */
  dt_dev_histogram_stats_t histogram_stats;
  /** maximum levels in histogram, one per channel */
  uint32_t histogram_max[4];
  /** requested colorspace for the histogram, valid options are:
   * IOP_CS_NONE: module colorspace
   * IOP_CS_LCH: for Lab modules
   */
  dt_iop_colorspace_type_t histogram_cst;
  /** scale the histogram so the middle grey is at .5 */
  int histogram_middle_grey;
  /** the module is used in this develop module. */
  // FIXME: this should disappear from there.
  // To access the develop object from backend (pipeline threads), we already have pipe->dev 
  // referenced in the pipeline object.
  // To access the develop object from frontend (GUI), we have the global darktable.develop reference.
  // Splitting like this between frontend/backend makes things clear and legible.
  // This internal reference can be either, and used for writes and reads alike, 
  // which is impossible to track across the program.
  struct dt_develop_t *dev;
  /** non zero if this node should be processed. */
  gboolean enabled;
  /** Legacy default-enabled modules that left no history if user didn't changed params, prior to Darktable 3.0
   * These modules will be forced enabled even for existing histories, when initing new histories.
   * Disabling them (if allowed) will require another history step.
  */
  gboolean default_enabled;

  gboolean workflow_enabled;
  /** Live parameters for the operation, and the module's defaults.
   *
   * @warning These belong to the GUI THREAD and are NOT thread-safe. The pixel pipeline
   * must never read or write them: the only thread-safe interface between the pipeline and
   * a module is HISTORY, guarded by dev->history_mutex. Pipeline code commits from the
   * history snapshot (hist->params), never from here -- see dt_iop_commit_params(). To push
   * live, uncommitted state to the pipe, either write it through history under that mutex
   * or use dt_dev_transient_params_{set,clear,get,active}() in develop/dev_history.h.
   *
   * Both blocks are @ref params_size bytes and are owned by the module; they are allocated
   * by dt_iop_load_module_by_so() and released by dt_iop_cleanup_module(). Replaced
   * wholesale on a history revert, so a pointer INTO them does not survive one. */
  dt_iop_params_t *params, *default_params;
  /** size of individual params struct. */
  int32_t params_size;
  /** other stuff that may be needed by the module, not only in gui mode. */
  dt_iop_global_data_t *global_data;

  /**
   * The module's interactive half: every widget pointer, the per-module GUI data blob and
   * its lock, the blending panel state. Allocated by dt_iop_gui_init(), freed by
   * dt_iop_gui_cleanup_module(), and NULL for every headless module -- "does this module
   * have a GUI" is this pointer, asked once, instead of fifteen widget NULL-checks.
   * Defined in develop/imageop_gui.h; this header carries only the name.
   */
  struct dt_iop_module_gui_t *gui;

  /** blending params */
  struct dt_develop_blend_params_t *blend_params, *default_blendop_params;
  struct {
    struct {
      /** if this module generates a mask, is it used later on? needed to decide if the mask should be stored.
          maps dt_iop_module_t* -> id
      */
      /** Owned by this module and freed by dt_iop_cleanup_module(). Keys are borrowed
       * dt_iop_module_t pointers into dev->iop, so an entry outliving its consumer
       * dangles -- consumers must remove themselves. */
      GHashTable *users;
      /** the masks this module has to offer. maps id -> name.
       * So for there is only one mask per module and its id is always 0.
      */
      GHashTable *masks;
    } source;
    struct {
      /** the module that provides the raster mask (if any). keep in sync with blend_params! */
      struct dt_iop_module_t *source;
      int id;
    } sink;
  } raster_mask;


  /** The shared object this instance was created from: the dlopen()ed plugin's function
   * table and its process-wide global data. BORROWED -- owned by the module-so list, shared
   * by every instance of this operation, and outliving all of them. Never free it through
   * an instance. */
  dt_iop_module_so_t *so;

  /** Position of this instance within its @ref instance family. 0 is the base module;
   * duplicates get increasing values. Several places treat `multi_priority == 0` as "this
   * is the base module" -- e.g. libs/modulegroups.c shows an extra instance only once it is
   * in history, while the base is always shown. */
  int multi_priority; // user may change this

  /** User-visible suffix distinguishing instances of one family, empty for the default
   * name. Fixed-size, not a pointer: nothing to free, and it is written with g_strlcpy().
   * Cleared when the rename entry loses focus while empty. */
  char multi_name[128]; // user may change this name


  int (*process_plain)(struct dt_iop_module_t *self, const struct dt_dev_pixelpipe_t *pipe,
                       const struct dt_dev_pixelpipe_iop_t *piece, const void *const i, void *const o);

  // introspection related data
  gboolean have_introspection;

  // parameters hash
  uint64_t hash;

  // blendop hash
  // Ideally, this would be added to struct dt_develop_blend_params_t *blendop
  // but since blendops are dumped to DB as a memory blob, we can't change their length
  // without updating version (aka breaking backwards compatibility), and this minor
  // stuff is not worth it.
  uint64_t blendop_hash;

} dt_iop_module_t;

/**
 * @brief One IOP module built into this binary, and the generated function that binds it.
 *
 * @details IOP modules are linked in, not dlopen'd. The table below is generated from
 * src/iop/CMakeLists.txt by tools/generate_iop_static.py -- the same list develop/iop_order.c
 * and develop/geometry/geometry.c are written against, so the three cannot drift the way a
 * directory scan could. @p fill_so lives in the module's own translation unit, which is the
 * only place its entry points are reachable by their plain names.
 */
typedef struct dt_iop_module_static_entry_t
{
  const char *op;                                 /**< operation name, e.g. "exposure" */
  void (*fill_so)(dt_iop_module_so_t *module);    /**< generated; binds this module's API */
} dt_iop_module_static_entry_t;

extern const dt_iop_module_static_entry_t dt_iop_static_modules[];
extern const int dt_iop_static_modules_count;

/** loads and inits every module in dt_iop_static_modules. */
void dt_iop_load_modules_so(void);
/** tears down the module descriptors built by dt_iop_load_modules_so(). */
void dt_iop_unload_modules_so(void);
/** load a module for a given .so */
int dt_iop_load_module_by_so(dt_iop_module_t *module, dt_iop_module_so_t *so, struct dt_develop_t *dev);
int dt_iop_load_module(dt_iop_module_t *module, dt_iop_module_so_t *module_so, struct dt_develop_t *dev);
/** calls module->cleanup and closes the dl connection. */
void dt_iop_cleanup_module(dt_iop_module_t *module);
/** initialize pipe. */
void dt_iop_init_pipe(struct dt_iop_module_t *module, struct dt_dev_pixelpipe_t *pipe,
                      struct dt_dev_pixelpipe_iop_t *piece);
void dt_iop_cleanup_pipe(struct dt_iop_module_t *module, struct dt_dev_pixelpipe_t *pipe,
                      struct dt_dev_pixelpipe_iop_t *piece);
/** checks if iop do have an ui */
gboolean dt_iop_so_is_hidden(dt_iop_module_so_t *module);
gboolean dt_iop_is_hidden(dt_iop_module_t *module);

/** Whether this instance conceptually exists yet.
 *
 * An extra instance is created by a history item, so one whose item sits past the current
 * history end is only a disabled pipeline node referenced by an entry the user has not reached:
 * it exists in dev->iop but not, as far as anything the user can act on is concerned. A base
 * instance (multi_priority 0) always exists. */
gboolean dt_iop_module_instance_exists(dt_iop_module_t *iop);

/** Whether the module is part of the pipeline the user sees -- the rule the "Pipeline" tab of
 *  the module groups panel lists modules by, so that a list of pipeline modules built anywhere
 *  else agrees with what that tab shows. Includes disabled modules that carry history. */
gboolean dt_iop_module_is_in_pipeline(dt_iop_module_t *iop);

/** Whether the module can carry a drawn mask, i.e. whether offering it one means anything.
 *  Supports blending, and is not one of the modules that opt out of masks specifically. */
gboolean dt_iop_module_supports_drawn_mask(dt_iop_module_t *iop);

/** Check if the module is currently visible in GUI */
gboolean dt_iop_is_visible(dt_iop_module_t *module);

/** enter/leave a GUI critical section by acquiring gui->gui_lock. Implemented in
 * imageop_gui.c; tolerate headless callers (no GUI, no GUI data to protect), so
 * common/iop-autoset.c and friends can call them without seeing the gui struct. */
/**
 * @brief Take the module's GUI lock, serialising access to its dt_iop_gui_data_t.
 *
 * @warning A NO-OP when module->gui is NULL, which is every headless module -- export,
 * thumbnail generation, ansel-cli. It therefore protects GUI data only; it must not be used
 * to serialise anything a non-GUI pipe also touches, because there it locks nothing and
 * silently provides no mutual exclusion at all.
 *
 * Must be paired with dt_iop_gui_leave_critical_section() on every path. The pair uses the
 * BAD_ lock variants because the acquire and release routinely sit in different functions,
 * which the thread-safety analyser cannot model.
 */
void dt_iop_gui_enter_critical_section(dt_iop_module_t *const module);

/** @brief Release what dt_iop_gui_enter_critical_section() took. Also a no-op headless. */
void dt_iop_gui_leave_critical_section(dt_iop_module_t *const module);

/** widget-identity helpers for gui/ callers that must not see the gui struct through this
 * header's forward declaration (the struct lives in imageop_gui.h, layer-wise above them
 * until the T6 re-stratification). Implemented in imageop_gui.c; all NULL-safe. */
GtkWidget *dt_iop_gui_get_off(dt_iop_module_t *module);
gboolean dt_iop_gui_owns_widget(const dt_iop_module_t *module, const GtkWidget *target);

/** cleans up gui of module and of blendops */
void dt_iop_gui_cleanup_module(dt_iop_module_t *module);
/** updates the enable button state. (take into account module->enabled and module->hide_enable_button  */
void dt_iop_gui_set_enable_button(dt_iop_module_t *module);
/** updates the gui params and the enabled switch. */
void dt_iop_gui_update(dt_iop_module_t *module);
/** reset the ui to its defaults */
void dt_iop_gui_reset(dt_iop_module_t *module);
/** set expanded state of iop */
void dt_iop_gui_set_expanded(dt_iop_module_t *module, gboolean expanded, gboolean collapse_others);
/** refresh iop according to set expanded state */
void dt_iop_gui_update_expanded(dt_iop_module_t *module);
/* duplicate module and return new instance */
/**
 * @brief Create another instance of @p base, insert it into dev->iop and give it a GUI.
 *
 * @param base the module to duplicate.
 * @param copy_params TRUE to carry over @p base's current parameters and blending.
 *
 * @return the new module, or NULL when loading it failed (dt_iop_load_module()); there is
 * no cap on instances per family. **Borrowed**: owned by dev->iop, never freed by the
 * caller.
 *
 * @note Commits the new instance to history and FLUSHES the pending-commit queue before
 * returning, because the panel decides whether to show an extra instance from a g_idle that
 * runs on the next main-loop turn and reads whether it is in history -- see the comment at
 * the flush. Any future path that creates an instance owes history the same synchronous
 * commit.
 */
dt_iop_module_t *dt_iop_gui_duplicate(dt_iop_module_t *base, gboolean copy_params);

void dt_iop_gui_update_header(dt_iop_module_t *module);

/**
 * @brief Debug helper to trace a module's input-format-driven decisions on the `-d pipe`
 * channel (DT_DEBUG_PIPE). Use it at every spot where a module branches on the image or
 * buffer type — self enable/disable, code-path selection, descriptor choice — so the
 * heuristics are readable from logs instead of having to be reverse-engineered from pixel
 * outputs. The first argument is the module (dt_iop_module_t* or dt_iop_module_so_t*, both
 * expose `op`); the rest is a printf format and its arguments. A trailing newline is added.
 *
 * Example:
 *   dt_iop_fmt_log(self, "enable=%d needs_demosaic=%d filters=%u",
 *                  enabled, dt_image_needs_demosaic(img), img->dsc.filters);
 */
#define dt_iop_fmt_log(module, fmt, ...) \
  dt_print(DT_DEBUG_PIPE, "[iop-fmt] %-14s " fmt "\n", (module)->op, ##__VA_ARGS__)

/** commits params and updates piece hash. */
/**
 * @brief Copy @p params into the pipeline piece, so the next render uses them.
 *
 * @warning Pass the HISTORY SNAPSHOT's params (hist->params), never module->params, from
 * anything running on the pipeline thread. dt_iop_module_t::params is GUI-thread state and
 * reading it from the pipeline is a data race -- history is the only thread-safe interface
 * between the two. This is the single most commonly broken rule in this header.
 *
 * @param module the module whose commit_params() callback is invoked.
 * @param params the parameter block to commit; copied, not retained.
 * @param piece the pipeline piece to configure. Must already be initialised for this pipe.
 */
void dt_iop_commit_params(dt_iop_module_t *module, dt_iop_params_t *params,
                          struct dt_develop_blend_params_t *blendop_params, struct dt_dev_pixelpipe_t *pipe,
                          struct dt_dev_pixelpipe_iop_t *piece);
/**
 * @brief Key @p piece for @p params and @p blendop_params against the forms the pipe is synced to
 * (dt_dev_pixelpipe_t.forms), without calling the module's commit_params(): the second half of
 * dt_iop_commit_params(). A resync that replaced those forms re-keys with it a piece committed
 * earlier, whose params did not change but whose drawn shapes may have.
 *
 * @param params the params the piece was committed with: the history snapshot's, never
 * module->params (see dt_iop_commit_params()).
 */
void dt_iop_commit_piece_hash(dt_iop_module_t *iop, const dt_iop_params_t *params,
                              const struct dt_develop_blend_params_t *blendop_params,
                              struct dt_dev_pixelpipe_t *pipe, struct dt_dev_pixelpipe_iop_t *piece);
void dt_iop_commit_blend_params(dt_iop_module_t *module, const struct dt_develop_blend_params_t *blendop_params);
/** make sure the raster mask is advertised if available */
void dt_iop_set_mask_mode(dt_iop_module_t *module, int mask_mode);
/** creates a label widget for the expander, with callback to enable/disable this module. */
void dt_iop_gui_set_expander(dt_iop_module_t *module);
/** get the widget of plugin ui in expander */
GtkWidget *dt_iop_gui_get_widget(dt_iop_module_t *module);
/** get the eventbox of plugin ui in expander */
GtkWidget *dt_iop_gui_get_pluginui(dt_iop_module_t *module);

/** requests the focus for this plugin (to draw overlays over the center image)
 * NOTE: this sets the current module expander as the scroll reference,
 * which is handled when the parent panel changes size, which happens when
 * uncollapsing the module. So dt_iop_request_focus() needs to be called
 * before expanding modules (dt_iop_set_expanded) for auto-scroll to work properly.
 */
/**
 * @brief Move darkroom focus to @p module, or clear it with NULL.
 *
 * @details Not a passive setter. It calls the outgoing module's gui_focus(FALSE) and the
 * incoming one's gui_focus(TRUE) -- which modules use to enter and leave edit modes -- asks
 * the panel to scroll the module into view, and triggers a module-visibility refresh that
 * runs later, on the GTK main loop. Callers that change other state in the same callback
 * should assume that refresh observes whatever is committed by the time control returns,
 * not what is true at the moment of this call.
 *
 * No-op when the module already has focus, or while widgets are suppressed.
 */
void dt_iop_request_focus(dt_iop_module_t *module);
/** allocate and load default settings from introspection. */
void dt_iop_default_init(dt_iop_module_t *module);
/** loads default settings from database. */
void dt_iop_load_default_params(dt_iop_module_t *module);
/** creates the module's gui widget */
void dt_iop_gui_init(dt_iop_module_t *module);
/** reloads certain gui/param defaults when the image was switched. */
void dt_iop_reload_defaults(dt_iop_module_t *module);

/** allow plugins to relinquish CPU and go to sleep for some time */
void dt_iop_nap(int32_t usec);

/** get module by name and colorout, works only with a dev mode */
dt_iop_module_t *dt_iop_get_colorout_module(void);
/* returns the iop-module found in list with the given name */
dt_iop_module_t *dt_iop_get_module_from_list(GList *iop_list, const char *op);
dt_iop_module_t *dt_iop_get_module(const char *op);
/** returns module with op + multi_priority or NULL if not found on the list,
    if multi_priority == -1 do not check for it */
dt_iop_module_t *dt_iop_get_module_by_op_priority(GList *modules, const char *operation, const int multi_priority);
/** returns module with op + multi_name or NULL if not found on the list,
    if IS_NULL_PTR(multi_name) do not check for it */
dt_iop_module_t *dt_iop_get_module_by_instance_name(GList *modules, const char *operation, const char *multi_name);

/** returns true if module is the first instance of this operation in the pipe */
gboolean dt_iop_is_first_instance(GList *modules, dt_iop_module_t *module);


/** get module flags, works in dev and lt mode */
int dt_iop_get_module_flags(const char *op);

/** returns the localized plugin name for a given op name. must not be freed. */
const gchar *dt_iop_get_localized_name(const gchar *op);
const gchar *dt_iop_get_localized_aliases(const gchar *op);

/** set multi_priority and update raster mask links */
void dt_iop_update_multi_priority(dt_iop_module_t *module, int new_priority);

/** returns TRUE if module consumes a raster mask */
gboolean dt_iop_module_has_raster_mask(const dt_iop_module_t *module);
/** returns TRUE if module needs masks committed to history */
gboolean dt_iop_module_needs_mask_history(const dt_iop_module_t *module);
/** returns TRUE if module needs masks committed to history plus each flag is set accordingly */
gboolean dt_iop_module_needs_mask_history_ext(const dt_iop_module_t *module, gboolean *raster, gboolean *drawn, gboolean *parametric);

/** iterates over the users hash table and checks if a specific mask is being used */
gboolean dt_iop_is_raster_mask_used(dt_iop_module_t *module, int id);

/** returns the previous visible module on the module list */
dt_iop_module_t *dt_iop_gui_get_previous_visible_module(dt_iop_module_t *module);
/** returns the next visible module on the module list */
dt_iop_module_t *dt_iop_gui_get_next_visible_module(dt_iop_module_t *module);
/** check if current module is visible **/
gboolean dt_iop_gui_module_is_visible(dt_iop_module_t *module);
/**
 * @brief Move a module before another one and commit the GUI-side effects.
 *
 * This is the GUI boundary for module reordering: @ref dt_ioppr_move_iop_before
 * only mutates the pipeline list and order list, while this function is
 * responsible for updating visible headers, rebuilding the pipes, recording the
 * history step and notifying GUI listeners.
 *
 * @param module Module being moved.
 * @param module_next Module that should end up immediately after @p module.
 * @param reason Debug string used in IOP-order checks.
 * @return TRUE if the move was applied, FALSE otherwise.
 */
gboolean dt_iop_gui_move_module_before(dt_iop_module_t *module, dt_iop_module_t *module_next,
                                       const char *reason);
/**
 * @brief Commit the GUI-side consequences of an IOP-order change.
 *
 * Order changes may come from drag-and-drop, context-menu move commands or
 * preset application. The low-level order code only mutates @ref dt_develop_t::iop
 * and the serialized order list; this function updates module headers, rebuilds
 * the pipes, stores the history item when requested and broadcasts the GUI
 * change signal.
 *
 * @param dev Develop instance owning the reordered modules.
 * @param module Module to record in history, or NULL for whole-pipeline changes.
 * @param enable History enable state passed to @ref dt_dev_add_history_item.
 * @param write_history TRUE to record a history item, FALSE to skip it.
 * @param reason Debug string used in IOP-order checks.
 * @return TRUE when the GUI refresh completed, FALSE if @p dev was NULL.
 */
gboolean dt_iop_gui_commit_iop_order_change(struct dt_develop_t *dev, dt_iop_module_t *module,
                                            gboolean enable, gboolean write_history, const char *reason);
/**
 * @brief Move a module after another one and commit the GUI-side effects.
 *
 * This is the GUI boundary for module reordering: @ref dt_ioppr_move_iop_after
 * only mutates the pipeline list and order list, while this function is
 * responsible for updating visible headers, rebuilding the pipes, recording the
 * history step and notifying GUI listeners.
 *
 * @param module Module being moved.
 * @param module_prev Module that should end up immediately before @p module.
 * @param reason Debug string used in IOP-order checks.
 * @return TRUE if the move was applied, FALSE otherwise.
 */
gboolean dt_iop_gui_move_module_after(dt_iop_module_t *module, dt_iop_module_t *module_prev,
                                      const char *reason);

// initializes memory.darktable_iop_names
void dt_iop_set_darktable_iop_table();

/** add/remove mask indicator to iop module header */
void dt_iop_add_remove_mask_indicator(dt_iop_module_t *module);

// format modules description going in tooltips
const char **dt_iop_set_description(dt_iop_module_t *module, const char *main_text,
                                    const char *purpose, const char *input,
                                    const char *process, const char *output);

/* _iop_gui_alloc and IOP_GUI_ALLOC/IOP_GUI_FREE live in imageop_gui.h, with the
 * dt_iop_module_gui_t they operate on. */

/* bring up module rename dialog */
void dt_iop_gui_rename_module(dt_iop_module_t *module);

/* dispatch post-value-changed GUI events within module and commit changes to history */
void dt_iop_gui_changed(dt_iop_module_t *module, GtkWidget *widget, gpointer data);

// update all bauhaus widgets in an iop module from their params fields
void dt_bauhaus_update_module(dt_iop_module_t *self);

// default callback to connect to value-changed signal for bauhaus widgets
// it will automatically call dt_iop_changed for the right module.
void dt_bauhaus_value_changed_default_callback(GtkWidget *widget);


/** Uniform way of getting the full state hash of user-defined parameters, including masks and blending.
 * Writes the value in module->hash, also writes the module->blendop_hash for masking and blending.
 * Hashes module->params and module->blend_params, which the GUI thread owns: the pipe's
 * dt_iop_commit_params() keys a piece from the params it commits instead.
 *
 * WARNING: doesn't take into account parameters dynamically set at runtime.
 *
 * WARNING: if computing module hash in HISTORY order, there is no guaranty that
 * previous modules in PIPELINE are also previous modules in HISTORY,
 * so their blendops & masks may not be inited yet, meaning the blendop_hash we compute here
 * will be garbage. In particular, (legacy) history compression algo can mess with history order,
 * such that history entries of raster mask providers can end up after history entries of raster mask consumers.
 * Our current history compression does a pipeline snapshot in pipeline order, for user-changed modules.
 * (Raster masks providers and consumers will all be user-changed modules).
 *
 * IF COMPUTING HASHES FOR PIPE CACHE INVALIDATION, that means we need to redo blendop/module hash recomputation
 * at commit_params time, when pushing history to pipeline (but mandatorily in pipeline order).
 *
 * IF COMPUTING HASHES FOR HISTORY CONSISTENCY (auto-saving when needed), since all we care is user params,
 * it doesn't matter.
 *
*/
void dt_iop_compute_module_hash(dt_iop_module_t *module, GList *masks);

// Use module fingerprints to determine if two instances are actually the same
gboolean dt_iop_check_modules_equal(dt_iop_module_t *mod_1, dt_iop_module_t *mod_2);


/** Set bypass to TRUE if the pipeline cache should be bypassed temporarily for
 * this module and the next, for example doing interactive GUI operations.
 *
 * Pipeline cache consistency is ensured by hashing the internal module params
 * and comparing that hash with the previously-known one from the cache line.
 * If something outside the module is making the cache temporarily invalid,
 * this is the way to go. The previous module's output may be fetched from cache
 * if available, which is faster than simply disabling cache at all.
 *
 * This is designed for mask previews, which have a special handling, in pipeline,
 * where modules between the mask preview requesting module and the gamma.c
 * module are bypassed, so the alpha channel is passed-through to be rendered by
 * gamma.c without processing intermediate modules. This doesn't work if cache is
 * enabled.
 *
 * The pixelpipe code will propagate the bypass state to downstream pipe->pieces,
 * so all modules coming later than this one in the pipeline will also have their
 * cache disabled. That's how mask preview can work, because the pipeline is called
 * in a recursive way, starting from the end.
 *
 * Only one module from dev->iop list (modules tied to GUI) is allowed to bypass
 * the cache at a time, other modules will lose their bypass flag if set.
*/
gboolean dt_iop_get_cache_bypass(dt_iop_module_t *module);
void dt_iop_set_cache_bypass(dt_iop_module_t *module, gboolean state);

/** Set the opaque per-module hash disambiguator described on dt_iop_module_t.bypass_cache_variant.
 * Call alongside dt_iop_set_cache_bypass() whenever a module can be bypassing the cache for more
 * than one mutually-independent GUI reason at once, so toggling one of them still changes the
 * pipeline hash even while bypass_cache itself stays TRUE. */
void dt_iop_set_cache_bypass_variant(dt_iop_module_t *module, int variant);

/** The list of loaded iop module shared objects (dt_iop_module_so_t*), built once at
 * startup by dt_iop_load_modules_so() in develop/imageop.c, which owns it. Readers use
 * this accessor instead of reaching into the application struct, so they need neither
 * darktable.h nor knowledge of where the list is stored. */
GList *dt_iop_get_modules_so(void);


/* Defaults an IOP's input_format()/output_format()/blend_colorspace() callbacks can delegate
 * to. Defined in develop/format.c. They were declared in pixel/format.h, which is layer 2 and
 * had to forward-declare dt_iop_module_t and dt_dev_pixelpipe_t just to say this -- so they
 * moved here, to the module API every caller already includes. */
void default_input_format(struct dt_iop_module_t *self, struct dt_dev_pixelpipe_t *pipe,
                          struct dt_dev_pixelpipe_iop_t *piece, struct dt_iop_buffer_dsc_t *dsc);

void default_output_format(struct dt_iop_module_t *self, struct dt_dev_pixelpipe_t *pipe,
                           struct dt_dev_pixelpipe_iop_t *piece, struct dt_iop_buffer_dsc_t *dsc);

int default_blend_colorspace(struct dt_iop_module_t *self, struct dt_dev_pixelpipe_t *pipe,
                             const struct dt_dev_pixelpipe_iop_t *piece);

#ifdef __cplusplus
}
#endif


#endif // DT_DEVELOP_IMAGEOP_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

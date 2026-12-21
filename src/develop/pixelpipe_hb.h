/*
    This file is part of darktable,
    Copyright (C) 2009-2013 johannes hanika.
    Copyright (C) 2011 Henrik Andersson.
    Copyright (C) 2011-2014, 2017 Ulrich Pegelow.
    Copyright (C) 2012 Richard Wonka.
    Copyright (C) 2013 Simon Spannagel.
    Copyright (C) 2014-2016 Roman Lebedev.
    Copyright (C) 2014, 2016-2017, 2019 Tobias Ellinghaus.
    Copyright (C) 2016 Pedro Côrte-Real.
    Copyright (C) 2018-2019 Edgardo Hoszowski.
    Copyright (C) 2020, 2022-2026 Aurélien PIERRE.
    Copyright (C) 2020-2021 Pascal Obry.
    Copyright (C) 2020 Ralf Brown.
    Copyright (C) 2021-2022 Hanno Schwalm.
    Copyright (C) 2022 Martin Bařinka.
    Copyright (C) 2026 Guillaume Stutin.
    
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

#ifndef DT_DEVELOP_PIXELPIPE_HB_H
#define DT_DEVELOP_PIXELPIPE_HB_H

#include "system/atomic.h"
#include "imageio/imageio_core.h"
#include "develop/iop_order.h"
/* develop/imageop.h is deliberately NOT included: it includes this header back.
 * dt_iop_module_t is only ever used through a pointer here (tag-declared below);
 * the concrete types needed by value (dt_iop_roi_t, dt_iop_buffer_dsc_t) live in
 * develop/format.h. */
#include "pixel/format.h"
#include "develop/dev_roi_request.h"
#include "develop/pixelpipe.h"
#include "caches/pixelpipe_cache.h"


/**
 * struct used by iop modules to connect to pixelpipe.
 * data can be used to store whatever private data and
 * will be freed at the end.
 */
struct dt_iop_module_t;
struct dt_dev_raster_mask_t;
struct dt_iop_order_iccprofile_info_t;
struct dt_develop_t;

typedef struct dt_dev_pixelpipe_raster_mask_t
{
  int id; // 0 is reserved for the reusable masks written in blend.c
  float *mask;
} dt_dev_pixelpipe_raster_mask_t;

/**
 * Runtime representation of one history item instantiated inside a pixelpipe node.
 *
 * A piece is the sealed processing contract for one module on one pipe. It is
 * authored during history -> pipe synchronization and then consumed by the
 * recursive runtime without recomputing its format contract.
 *
 * Contract sealing order:
 * - the upstream descriptor is copied into #dsc_in,
 * - module `input_format()` may overwrite the fields it requires on #dsc_in,
 * - the resulting hard storage contract is sanitized against the actual
 *   upstream storage format; only bit depth, channel count, and RAW filter
 *   layout must match,
 * - #dsc_out is initialized from #dsc_in,
 * - `commit_params()` may update value-domain metadata that depends on module
 *   parameters, such as `processed_maximum` or RAW normalization coefficients,
 * - module `output_format()` may finally overwrite the output storage contract.
 *
 * After synchronization:
 * - #dsc_in and #dsc_out are authoritative and immutable during
 *   `process()`, `process_cl()`, `process_tiling()`, and blending,
 * - runtime code may compare the previous piece output descriptor with #dsc_in
 *   to decide whether a colorspace conversion is needed, but it must not
 *   rewrite the contract,
 * - ROI callbacks (`modify_roi_in()` / `modify_roi_out()`) are still allowed
 *   to mutate the piece because ROI planning happens before processing starts
 *   and some modules derive descriptor details from the planned crop,
 * - cache entries published by this piece inherit the descriptor of the
 *   pixels produced by this stage, namely #dsc_out.
 *
 * Mutable lifecycle summary:
 * - `commit_params()`, `input_format()`, `output_format()`, and ROI planning
 *   are the only places allowed to author the contract,
 * - processing code treats the piece as read-only,
 * - the cache-related fields only track output ownership/reuse hints and do
 *   not participate in the pixel format contract itself.
 */
typedef struct dt_dev_pixelpipe_iop_t
{
  struct dt_iop_module_t *module;  // the module in the dev operation stack
  void *data;                      // to be used by the module to store stuff per pipe piece

  // Memory size of *data upon which we will compute integrity hashes.
  // This needs to be the size of the constant part of the data structure.
  // It can even be 0 if nothing relevant to cache integrity hashes is held there.
  // If the data struct contains pointers, they should go at the end of the struct,
  // and the size here should be adjusted to only include constant bits, starting at the address of *data.
  // "Constant" means identical between 2 pipeline nodes init,
  // because the lifecycle of a pixelpipe cache is longer than that of a pixelpipe itself.
  // See an example in colorbalancergb.c
  size_t data_size;

  void *blendop_data;              // to be used by the module to store blendop per pipe piece
  gboolean enabled; // used to disable parts of the pipe for export, independent on module itself.
  gboolean detail_mask; // TRUE when the piece blend parameters request detail-mask refinement.

  dt_dev_request_flags_t request_histogram;              // (bitwise) set if you want an histogram captured
  dt_dev_histogram_collection_params_t histogram_params; // set histogram generation params

  int iwidth, iheight; // width and height of input buffer

  // Hash representing the current state of the params, blend params and enabled state of this individual module
  uint64_t hash;
  uint64_t blendop_hash;

  // Cumulative hash representing the current module hash and all the upstream modules from the pipeline,
  // for the current ROI.
  uint64_t global_hash;

  // Same as global hash but for raster masks
  uint64_t global_mask_hash;

  /* Cumulative hash of the PARAMETERS of every enabled module upstream of this one: their
   * history state, and neither their ROI nor anything of this module's own. It identifies the
   * transformation chain above the node, which is what a drawn shape's rasterisation depends on
   * -- every mask is rasterised in sensor coordinates and back-transformed through that chain,
   * so it moves with an upstream parameter and not with the viewport. A module memoising such a
   * result (see `iop/retouch.c`) keys it on this plus whatever of its own state the result
   * depends on, and gets a memo that survives an edit of the parameter being dragged, which
   * `global_hash` cannot offer.
   *
   * Deliberately ROI-free, because it is read from `modify_roi_in()`, which runs BEFORE
   * `dt_pixelpipe_get_global_hash()` publishes the plan being built: what a consumer reads
   * there still describes the previous plan's ROI, and would be a lie if the ROI were in it. It
   * never describes the previous plan's PARAMETERS, since every commit path runs the hash pass
   * before any planning. DT_PIXELPIPE_CACHE_HASH_INVALID until that pass has run at all. */
  uint64_t upstream_hash;

  int bpc;             // bits per channel, 32 means float
  dt_iop_roi_t buf_in, buf_out; // theoretical full buffer regions of interest, as passed through modify_roi_out
  dt_iop_roi_t roi_in, roi_out; // planned runtime regions of interest after backward ROI propagation
  int process_cl_ready;       // set this to 0 in commit_params to temporarily disable the use of process_cl
  int process_tiling_ready;   // set this to 0 in commit_params to temporarily disable tiling

  // Sealed descriptor contract for this module instance.
  // dsc_in is the module input contract after input_format() sanitized against
  // the actual upstream storage format.
  // dsc_out is the authored module output contract after commit_params() and
  // output_format().
  // dsc_mask carries the mask-side storage contract when masks are produced.
  dt_iop_buffer_dsc_t dsc_in, dsc_out, dsc_mask;

  // bypass the cache for this module
  gboolean bypass_cache;

  // Snapshot of the last reusable output cacheline metadata.
  // This is intentionally NOT used for bypass_cache / no_cache / reentry modes:
  // - disposable outputs are flagged auto-destroy and must not be rekeyed,
  // - realtime outputs and GPU-transient outputs can safely reuse their cacheline.
  // The reused line is rekeyed while still write-locked, and it is destroyed if processing later
  // fails before producing a valid output for the new hash.
  dt_pixel_cache_entry_t cache_entry;

  /** The cacheline written the run BEFORE `cache_entry`, offered as a second reuse candidate.
   *
   * It exists for one case: an output a consumer holds across frames, i.e. the backbuffer. Such
   * an entry is refused by the rekey guard while it is on screen, and with a single hint the
   * producer then had nothing to fall back on and allocated a new cacheline every frame --
   * measured, 122 distinct host buffers over 122 frames, each re-pinning 12.2 MB for OpenCL.
   * Two slots let it alternate: the one from two runs ago has been released by then, so the
   * frame being displayed is republished rather than overwritten and both keep their payload.
   *
   * It costs nothing for every other module. `cache_entry` is tried first and, with nothing
   * holding it, succeeds -- so this slot is never consulted and no second cacheline is kept
   * alive on its account. */
  dt_pixel_cache_entry_t cache_entry_prev;

  // Set to TRUE for modules that should mandatorily cache their output to RAM
  // even when running on OpenCL. This is a processing-policy flag authored
  // during synchronization and then consumed by one recursion step; it does not
  // change the descriptor contract.
  gboolean cache_output_on_ram;
} dt_dev_pixelpipe_iop_t;

typedef enum dt_dev_pixelpipe_change_t
{
  DT_DEV_PIPE_UNCHANGED = 0,        // no event
  DT_DEV_PIPE_TOP_CHANGED = 1 << 0, // only params of top element changed
  DT_DEV_PIPE_REMOVE = 1 << 1,      // possibly elements of the pipe have to be removed
  DT_DEV_PIPE_SYNCH
  = 1 << 2, // all nodes up to end need to be synched, but no removal of module pieces is necessary
  DT_DEV_PIPE_ZOOMED = 1 << 3, // zoom event, preview pipe does not need changes
  DT_DEV_PIPE_CACHE_REQUEST = 1 << 4, // GUI requested one cacheline to be materialized on host
  DT_DEV_PIPE_REENTRY = 1 << 5, // retry runtime side-band generation without rebuilding nodes
  DT_DEV_PIPE_SWITCHED = 1 << 6 // history switched to another state (module toggled, undo, history jump,
                                // an edit after a pause): keep the outputs it replaces, see
                                // dt_dev_pixelpipe_t.keep_outputs
} dt_dev_pixelpipe_change_t;

typedef enum dt_dev_pixelpipe_cache_request_t
{
  DT_DEV_PIXELPIPE_CACHE_REQUEST_NONE = 0,
  DT_DEV_PIXELPIPE_CACHE_REQUEST_BACKBUF = 1,
  DT_DEV_PIXELPIPE_CACHE_REQUEST_MODULE = 2
} dt_dev_pixelpipe_cache_request_t;

/**
 * this encapsulates the pixelpipe.
 * a develop module will need several of these:
 * for previews and full blits to cairo and for
 * the export function.
 */
/**
 * @brief What the pipeline last published: which cacheline, and what shape its pixels are in.
 *
 * @details These five fields are ONE fact and must be read as one. `hash' names a cacheline and
 * `width'/`height' say what shape the pixels in it are -- a cacheline records how many BYTES it
 * holds and nothing about their layout, so a consumer that pairs a hash from one publication with
 * dimensions from the next has no way to notice. It computes a cairo stride from the wrong width
 * and paints the diagonal striping of a stride error, or writes a mis-shaped thumbnail into the
 * mipmap cache. The published entry is routinely LARGER than width x height x bpp (aligned
 * allocation, pool reuse), so a size check does not catch it either.
 *
 * That was reachable: `hash' was atomic and the dimensions were plain fields, so a GUI thread
 * could read the hash, resolve its entry, and then read dimensions the worker had republished in
 * between. It needs a publication whose SHAPE changes to become visible, which is why entering a
 * clipping module's edit mode -- where the crop is neutralised and the frame jumps to the full
 * transformed image -- is where it was reported.
 *
 * So the record carries a seqlock, exactly as dt_dev_geometry_store_t does (develop/dev_geometry.h),
 * and ::dt_dev_backbuf_snapshot is how a consumer reads it. Do not read the fields directly to
 * pair them with pixels; a bare read is fine only for something that pairs with nothing.
 *
 * WRITERS ARE SERIALISED BY CONVENTION, not by a lock: each backbuffer belongs to one pipe and is
 * published by the thread that runs it, with the view's leave() joining that thread before it
 * touches anything. A second concurrent publisher needs a real lock, not a second odd counter.
 */
typedef struct dt_backbuf_t
{
  size_t bpp;            // bits per pixel
  size_t width;          // pixel size of image
  size_t height;         // pixel size of image
  dt_atomic_uint64 hash;         // data checksum/integrity hash, for example to connect to a cacheline
  dt_atomic_uint64 history_hash; // arbitrary state hash

  /** Odd while a publication is in flight, even once it has settled. See ::dt_dev_backbuf_snapshot. */
  dt_atomic_uint64 generation;

  /** The ONE cache reference that keeps the published cacheline alive, held by pointer.
   *
   * Private to whoever publishes this backbuffer -- never read by a consumer, and deliberately
   * NOT part of ::dt_backbuf_state_t, which is the coherent snapshot consumers take. It is a
   * pointer rather than the hash it used to be released by, because rekey reuse moves a live
   * entry to a new hash in place: released by the hash it was taken at, the reference would
   * never be found again and never dropped. Managed only through
   * ::dt_dev_backbuf_take_keepalive and ::dt_dev_backbuf_release_keepalive. */
  struct dt_pixel_cache_entry_t *keepalive;
} dt_backbuf_t;

/** @brief Take the keepalive reference on @p entry, releasing whatever this backbuffer held.
 *  Idempotent for the same entry, so a republication that resolves to the same cacheline does
 *  not stack references. */
void dt_dev_backbuf_take_keepalive(dt_backbuf_t *backbuf, struct dt_pixel_cache_entry_t *entry);

/** @brief Release this backbuffer's keepalive reference, if it holds one. Safe to call twice. */
void dt_dev_backbuf_release_keepalive(dt_backbuf_t *backbuf);

/** @brief One coherent publication, by value. */
typedef struct dt_backbuf_state_t
{
  size_t bpp;
  size_t width;
  size_t height;
  uint64_t hash;
  uint64_t history_hash;
} dt_backbuf_state_t;

static inline void dt_dev_backbuf_publish_begin(dt_backbuf_t *backbuf)
{
  dt_atomic_set_uint64(&backbuf->generation, dt_atomic_get_uint64(&backbuf->generation) + 1);
}

static inline void dt_dev_backbuf_publish_end(dt_backbuf_t *backbuf)
{
  dt_atomic_set_uint64(&backbuf->generation, dt_atomic_get_uint64(&backbuf->generation) + 1);
}

/**
 * @brief Read the whole record as one publication.
 *
 * @details Retries until a settled generation is read twice with no write in between. A
 * publication is five stores between two counter bumps, so this converges immediately unless a
 * writer is running right now; there is no waiting and no lock to order against anything.
 */
static inline dt_backbuf_state_t dt_dev_backbuf_snapshot(const dt_backbuf_t *backbuf)
{
  dt_backbuf_state_t state = { 0, 0, 0, DT_PIXELPIPE_CACHE_HASH_INVALID, DT_PIXELPIPE_CACHE_HASH_INVALID };
  if(IS_NULL_PTR(backbuf)) return state;

  for(;;)
  {
    const uint64_t before = dt_atomic_get_uint64(&backbuf->generation);
    if(before & 1) continue;   // publication in flight

    state.bpp = backbuf->bpp;
    state.width = backbuf->width;
    state.height = backbuf->height;
    state.hash = dt_atomic_get_uint64(&backbuf->hash);
    state.history_hash = dt_atomic_get_uint64(&backbuf->history_hash);

    const uint64_t after = dt_atomic_get_uint64(&backbuf->generation);
    if(before == after) break;
  }

  return state;
}

static inline uint64_t dt_dev_backbuf_get_hash(const dt_backbuf_t *backbuf)
{
  return dt_atomic_get_uint64(&backbuf->hash);
}

static inline void dt_dev_backbuf_set_hash(dt_backbuf_t *backbuf, const uint64_t hash)
{
  dt_dev_backbuf_publish_begin(backbuf);
  dt_atomic_set_uint64(&backbuf->hash, hash);
  dt_dev_backbuf_publish_end(backbuf);
}

static inline uint64_t dt_dev_backbuf_get_history_hash(const dt_backbuf_t *backbuf)
{
  return dt_atomic_get_uint64(&backbuf->history_hash);
}

static inline void dt_dev_backbuf_set_history_hash(dt_backbuf_t *backbuf, const uint64_t history_hash)
{
  dt_dev_backbuf_publish_begin(backbuf);
  dt_atomic_set_uint64(&backbuf->history_hash, history_hash);
  dt_dev_backbuf_publish_end(backbuf);
}

typedef struct dt_dev_pixelpipe_t
{
  // The development to which this pipeline is attached
  struct dt_develop_t *dev;

  // input image. Will be fetched directly from mipmap cache
  int32_t imgid;
  dt_mipmap_size_t size;

  // width and height of full-resolution input buffer
  int iwidth, iheight;

  // Input scaling between full-resolution source image and
  // actual pipeline mipmap input. 
  // = 1.f, unless we take downscaled RAW for thumbnail export.
  float iscale;

  // dimensions of processed buffer assuming we take full-resolution input
  int processed_width, processed_height;

  /** work profile info of the image */
  struct dt_iop_order_iccprofile_info_t *work_profile_info;
  /** input profile info **/
  struct dt_iop_order_iccprofile_info_t *input_profile_info;
  /* Storage for an input profile DERIVED FROM THIS IMAGE, which cannot be shared.
   *
   * The types DT_COLORSPACE_EMBEDDED_ICC..DT_COLORSPACE_ALTERNATE_MATRIX are not
   * registered in the profile list, so nothing can resolve them by identity: their
   * matrices come from the image's own camera data, via colorin. They were being kept in
   * the (type, filename) memo, where filename is "" -- so every image sharing a
   * camera-matrix type shared one entry and overwrote its matrix in place. That was
   * survivable only because the memo is per-dev and a dev is one image.
   *
   * This is per-pipe and owned by the pipe. `input_profile_info` above points either here
   * or at a genuinely shared memo entry, and is never freed through that pointer. */
  struct dt_iop_order_iccprofile_info_t *owned_input_profile_info;
  /** output profile info **/
  struct dt_iop_order_iccprofile_info_t *output_profile_info;

  // instances of pixelpipe, stored in GList of dt_dev_pixelpipe_iop_t
  GList *nodes;
  // event flag
  dt_atomic_int changed;

  // backbuffer (output)
  dt_backbuf_t backbuf;

  // Validity checksum of whole pipeline, 
  // taken as the global hash of the last pipe node (module),
  // after the last synchronization between dev history and pipe nodes completed.
  // This is computed in dt_dev_pixelpipe_get_global_hash
  // ahead of processing image.
  dt_atomic_uint64 hash;

  /* Folded into the seed of every cache key this pipe computes (_default_pipe_hash()), 0 leaving
   * it as it is. dt_dev_pixelpipe_reset_all() bumps it: its flush spares the lines somebody
   * holds, the frame on screen first, and a rerun at unchanged keys would find them and
   * recompute nothing. See doc/pipeline-cache.md, "Clearing the darkroom caches". */
  dt_atomic_uint64 cache_generation;

  // Lock this while a pipeline is working.
  // This is meant to prevent pipeline destruction/cleanup while it is working.
  // It should __NEVER__ be used from the GUI thread, the GUI thread interacts
  // with pipelines __ONLY__ through the pipeline cache.
  dt_pthread_mutex_t busy_mutex;

  // The hidden detailmask module publishes the full-resolution detail mask in
  // the global pixelpipe cache under a salted hash derived from its
  // piece->global_hash. The pipeline keeps only that cache key plus the source
  // ROI of the published mask so zoom/pan updates can reuse the same payload
  // exactly like raster masks do.
  uint64_t rawdetail_mask_hash;
  struct dt_iop_roi_t rawdetail_mask_roi;
  int want_detail_mask;

  // References held on the dedicated global raster-mask cachelines required by
  // the current graph. Keeping them at pipe level prevents LRU eviction between
  // provider publication and downstream consumption or mask export. They go with
  // the graph: dt_dev_pixelpipe_cleanup_nodes() releases them, as it releases
  // rawdetail_mask_hash.
  GArray *raster_mask_hashes;

  int output_imgid;
  /**
   * @brief The viewport snapshot this run was planned from.
   *
   * @details Latched once per darkroom worker iteration, before any resync, and read by
   * everything that runs on the pipeline thread for the rest of that run -- so a module
   * callback and the ROI planner cannot disagree about the zoom, however many times the GUI
   * thread republishes while the frame is being computed.
   *
   * A pipe nobody latches (export, thumbnail, snapshot) keeps the neutral seed
   * dt_dev_pixelpipe_init_cached() gives it: scaling 1, natural_scale -1, which is what those
   * pipes have always read off a headless dev. See develop/dev_roi_request.h.
   */
  dt_dev_roi_request_store_t roi_request;

  // processing is true when actual pixel computations are ongoing
  int processing;
  // g_get_monotonic_time() when processing last became true. Written by the darkroom worker, read
  // by the GUI thread to tell how long the run in flight has been going.
  dt_atomic_uint64 processing_since;
  // running is true when the pipe thread is running, computing or idle.
  // Written by the darkroom worker thread, polled by the GUI thread (view
  // leave()) to wait for that thread to actually stop before tearing down
  // pipe nodes/dev->iop/dev->history -- must be atomic.
  dt_atomic_int running;
  // shutting down?
  dt_atomic_int shutdown;
  /* Optional caller-owned kill switch used by background thumbnail/surface jobs.
   * The pipe keeps its own shutdown flag for local teardown, but long-running
   * non-GUI jobs also need a way to stop as soon as their output target changed
   * size. Callers own the storage and may flip it from another thread. */
  dt_atomic_int *shutdown_ext;
  // Best-effort processing mode. When TRUE, the processing path bypasses the
  // early-abort shutdown kill-switch checks that normally stop a stale pipeline
  // as soon as parameters changed. This allows long-running interactive
  // pipelines to keep producing "good enough" output until the flag is cleared.
  // Cleanup/teardown shutdown semantics are unchanged.
  dt_atomic_int realtime;
  // opencl enabled for this pixelpipe?
  int opencl_enabled;
  // opencl error detected?
  int opencl_error;
  // running in a tiling context?
  int tiling;
  // should this pixelpipe display a mask in the end?
  int mask_display;
  // should this pixelpipe completely suppressed the blendif module?
  int bypass_blendif;
  // input data based on this timestamp:
  int input_timestamp;
  dt_dev_pixelpipe_type_t type;
  // This pipe feeds GUI-side observables such as global histograms and picker
  // sampling. The processing core reacts to this property instead of branching
  // on pipeline type.
  gboolean gui_observable_source;

  /**
   * @brief Rasterisation step for drawn masks, in image pixels. Always >= 1.
   *
   * @details Brush and polygon subdivide their outline until consecutive samples land within
   * this many pixels, then paint one radial spoke per sample. At 1 the outline is followed to
   * pixel accuracy. Above 1 the samples spread out and the spokes leave gaps between them --
   * invisible when the result is shown well below 1:1, a diagonal hatch across the stroke when
   * it is not (#1116).
   *
   * IT IS SET UPSTREAM AND ONLY READ HERE. Every mask type used to re-derive its own answer
   * from `dt_dev_pixelpipe_has_preview_output(...) || type == THUMBNAIL' -- six copies across
   * brush.c and polygon.c, some passing the module's roi and some NULL, so one pipe could be
   * classified two ways inside a single frame, and an export could be classified as a preview.
   * How finely a pipe must rasterise is a property OF THE PIPE, decided by whoever configures
   * it: pipe init, or the darkroom GUI from the zoom level.
   *
   * The default is 1 and every init sets it, so a pipe nobody configures -- every headless
   * export, thumbnail and snapshot -- is pixel-accurate by construction rather than by a
   * predicate that has to get the answer right.
   *
   * It feeds the module hash (dt_pixelpipe_get_global_hash), because two runs at different
   * steps produce different pixels and must not share a cache line.
   */
  int mask_rasterization_step;
  // the final output pixel format this pixelpipe will be converted to
  dt_imageio_levels_t levels;
  // opencl device that has been locked for this pipe.
  int devid;
  // last opencl device this pipe ran on, kept after `devid` is reset to -1 at
  // the end of dt_dev_pixelpipe_process(). Used by dt_dev_pixelpipe_cleanup()
  // to release only this pipe's own cl_mem cache payloads. -1 if this pipe
  // never ran on OpenCL.
  int last_devid;
  // the user might choose to overwrite the output color space and rendering intent.
  dt_colorspaces_color_profile_type_t icc_type;
  gchar *icc_filename;
  dt_iop_color_intent_t icc_intent;
  // snapshot of modules iop_order
  GList *iop_order_list;
  // The forms the pipe is synced to: a refcounted snapshot of dev->forms, replaced by every resync
  // that commits pieces (dt_dev_pixelpipe_change(), dt_dev_pixelpipe_synch_all()) and held until the
  // next one. The pieces are keyed against it (dt_iop_commit_params()) and the runs render from it,
  // so a cacheline never holds the pixels of shapes other than those of its key.
  GList *forms;
  // Publish every provider mask in the global pixelpipe cache, including masks
  // which have no downstream consumer but may be requested by export.
  gboolean store_all_raster_masks;

  // hash of the last history item synchronized with pipeline
  // that's because the sync_top option can't assume only one history
  // item was added since the last synchronization.
  uint64_t last_history_hash;
  // pointer identity of the last synchronized history item.
  // This complements `last_history_hash` for in-place top-entry updates where
  // the same history node is reused and its hash changes.
  //
  // The pipe HOLDS A REFERENCE on whatever this points at (dt_dev_history_item_ref), and
  // it is exchanged atomically (_pipe_set_last_history_item / dt_dev_history_cow_touch).
  // The resync runs against a snapshot outside history_mutex, so the item it last synced
  // may since have left dev->history; the reference keeps it alive, which is what makes an
  // identity compare on it safe -- a freed address could be reused by a NEW item and match.
  // The exchange is what lets the worker (writing its last-synced item) and the GUI thread
  // (cow_touch re-pointing it at a clone) race on the slot without leaking or double-freeing.
  dt_atomic_ptr last_history_item;

  // hash of the whole history stack at the time of synchonization
  // between pipe and history. This is a local copy of 
  // dev_history_get_hash()
  dt_atomic_uint64 history_hash;
  // GUI readers can request one extra host-visible cacheline without pretending
  // history changed. BACKBUF targets the final pipe output, MODULE targets the
  // output of cache_request_module.
  dt_atomic_int cache_request;
  dt_atomic_ptr cache_request_module;
  // Modules can set this to TRUE internally so the pipeline will
  // restart right away, in the same thread.
  // The reentry flag can only be reset (to FALSE) by the same object that captured it.
  // DO NOT SET THAT DIRECTLY, use the setter/getter functions
  gboolean reentry;

  // Unique identifier of the object capturing the reentry flag.
  // This can be a mask or module hash, or anything that stays constant
  // across 2 pipeline runs from a same thread (aka as long as we don't reinit).
  // DO NOT SET THAT DIRECTLY, use the setter/getter functions
  uint64_t reentry_hash;

  // Can be set arbitrarily by pixelpipe modules at runtime
  // to invalidate downstream module cache lines.
  // This always gets reset to FALSE when a pipeline finishes,
  // whether on success or on error.
  gboolean flush_cache;

  // TRUE if at least one module is bypassing the cache
  gboolean bypass_cache;

  // If TRUE, do not keep any pixelpipe cache lines around for reuse.
  // This is intended for one-shot pipelines such as exports and thumbnails where caching is pure
  // overhead and can lead to memory pressure (RAM buffers + OpenCL pinned/device buffers).
  // Lines other pipes hold are still reused: dt_dev_pixelpipe_cache_get_writable() hands them back
  // as exact hits, and only what this pipe computes is dropped once consumed.
  gboolean no_cache;

  /* When TRUE, a module writes its output into a new cacheline instead of rekeying the one it
   * wrote last time, so the outputs of the state just left stay cached for a switch back. Raised
   * by DT_DEV_PIPE_SWITCHED, lowered once a run completes. */
  gboolean keep_outputs;

  // Temporarily pause the infinite loop of pipeline.
  // Written by drawlayer from BOTH the GUI thread and its paint worker, polled by the
  // darkroom loop -- so it is atomic, like `running`, `shutdown` and `realtime` beside it.
  // The pause path happened to be fenced by the `shutdown` store that followed it; the
  // RESUME path had no atomic after it at all.
  dt_atomic_int pause;

  // Run a self-setting pipeline that will update history for each module
  // depending on its input if it implements the autoset() method
  gboolean autoset;

} dt_dev_pixelpipe_t;

static inline uint64_t dt_dev_pixelpipe_get_hash(const dt_dev_pixelpipe_t *pipe)
{
  return dt_atomic_get_uint64(&pipe->hash);
}

static inline void dt_dev_pixelpipe_set_hash(dt_dev_pixelpipe_t *pipe, const uint64_t hash)
{
  dt_atomic_set_uint64(&pipe->hash, hash);
}

static inline uint64_t dt_dev_pixelpipe_get_history_hash(const dt_dev_pixelpipe_t *pipe)
{
  return dt_atomic_get_uint64(&pipe->history_hash);
}

static inline void dt_dev_pixelpipe_set_history_hash(dt_dev_pixelpipe_t *pipe, const uint64_t history_hash)
{
  dt_atomic_set_uint64(&pipe->history_hash, history_hash);
}

static inline dt_dev_pixelpipe_change_t dt_dev_pixelpipe_get_changed(const dt_dev_pixelpipe_t *pipe)
{
  return (dt_dev_pixelpipe_change_t)dt_atomic_get_int((dt_atomic_int *)&pipe->changed);
}

static inline void dt_dev_pixelpipe_set_changed(dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_change_t v)
{
  dt_atomic_set_int((dt_atomic_int *)&pipe->changed, (int)v);
}

static inline void dt_dev_pixelpipe_or_changed(dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_change_t flags)
{
  dt_atomic_or_int((dt_atomic_int *)&pipe->changed, (int)flags);
}

static inline dt_dev_pixelpipe_cache_request_t dt_dev_pixelpipe_get_cache_request(const dt_dev_pixelpipe_t *pipe)
{
  return pipe ? (dt_dev_pixelpipe_cache_request_t)dt_atomic_get_int((dt_atomic_int *)&pipe->cache_request)
              : DT_DEV_PIXELPIPE_CACHE_REQUEST_NONE;
}

static inline const struct dt_iop_module_t *dt_dev_pixelpipe_get_cache_request_module(const dt_dev_pixelpipe_t *pipe)
{
  return pipe ? (const struct dt_iop_module_t *)dt_atomic_get_ptr(&pipe->cache_request_module) : NULL;
}

static inline void dt_dev_pixelpipe_set_cache_request(dt_dev_pixelpipe_t *pipe,
                                                      const dt_dev_pixelpipe_cache_request_t request,
                                                      const struct dt_iop_module_t *module)
{
  if(IS_NULL_PTR(pipe)) return;
  dt_atomic_set_ptr(&pipe->cache_request_module, (void *)module);
  dt_atomic_set_int((dt_atomic_int *)&pipe->cache_request, (int)request);
}

static inline void dt_dev_pixelpipe_reset_cache_request(dt_dev_pixelpipe_t *pipe)
{
  if(IS_NULL_PTR(pipe)) return;
  dt_atomic_set_int((dt_atomic_int *)&pipe->cache_request, DT_DEV_PIXELPIPE_CACHE_REQUEST_NONE);
  dt_atomic_set_ptr(&pipe->cache_request_module, NULL);
}

struct dt_develop_t;

#ifdef __cplusplus
extern "C" {
#endif

char *dt_pixelpipe_get_pipe_name(dt_dev_pixelpipe_type_t pipe_type);

// inits the pixelpipe with plain passthrough input/output and empty input and default caching settings.
int dt_dev_pixelpipe_init(dt_dev_pixelpipe_t *pipe, struct dt_develop_t *dev);

/** @brief Set the drawn-mask rasterisation step for the next frame, in image pixels (clamped
 *  to >= 1). @see dt_dev_pixelpipe_t::mask_rasterization_step. */
void dt_dev_pixelpipe_set_mask_rasterization_step(struct dt_dev_pixelpipe_t *pipe, const int step);

// inits the preview pixelpipe with plain passthrough input/output and empty input and default caching
// settings.
int dt_dev_pixelpipe_init_preview(dt_dev_pixelpipe_t *pipe, struct dt_develop_t *dev);
// inits the pixelpipe with settings optimized for full-image export (no history stack cache)
int dt_dev_pixelpipe_init_export(dt_dev_pixelpipe_t *pipe, struct dt_develop_t *dev, int levels, gboolean store_masks);
// inits the pixelpipe with settings optimized for thumbnail export (no history stack cache)
int dt_dev_pixelpipe_init_thumbnail(dt_dev_pixelpipe_t *pipe, struct dt_develop_t *dev);
// inits all but the pixel caches, so you can't actually process an image (just get dimensions and
// distortions)
int dt_dev_pixelpipe_init_dummy(dt_dev_pixelpipe_t *pipe, struct dt_develop_t *dev);
// inits the pixelpipe
int dt_dev_pixelpipe_init_cached(dt_dev_pixelpipe_t *pipe);
// enable/disable best-effort processing mode, bypassing the usual early-abort
// shutdown checks while the flag stays enabled.
void dt_dev_pixelpipe_set_realtime(dt_dev_pixelpipe_t *pipe, gboolean state);
// return whether best-effort processing mode is currently enabled.
gboolean dt_dev_pixelpipe_get_realtime(const dt_dev_pixelpipe_t *pipe);
static inline gboolean dt_dev_pixelpipe_has_shutdown(const dt_dev_pixelpipe_t *pipe)
{
  return pipe && (dt_atomic_get_int((dt_atomic_int *)&pipe->shutdown)
                  || (pipe->shutdown_ext && dt_atomic_get_int(pipe->shutdown_ext)));
}
// constructs a new input buffer from given RGB float array.
void dt_dev_pixelpipe_set_input(dt_dev_pixelpipe_t *pipe, int32_t imgid, int width,
                                int height, float iscale, dt_mipmap_size_t size);
// set some metadata for colorout to avoid race conditions.
void dt_dev_pixelpipe_set_icc(dt_dev_pixelpipe_t *pipe, dt_colorspaces_color_profile_type_t icc_type,
                              const gchar *icc_filename, dt_iop_color_intent_t icc_intent);
// destroys all allocated data.
void dt_dev_pixelpipe_cleanup(dt_dev_pixelpipe_t *pipe);
// cleanup all nodes except clean input/output, and release the side-band masks they referenced
void dt_dev_pixelpipe_cleanup_nodes(dt_dev_pixelpipe_t *pipe);
// sync with develop_t history stack from scratch (new node added, have to pop old ones)
// this should be called with dev->history_mutex locked in read mode
void dt_dev_pixelpipe_create_nodes(dt_dev_pixelpipe_t *pipe);
// sync with develop_t history stack by just copying the top item params (same op, new params on top)
void dt_dev_pixelpipe_synch_all_real(dt_dev_pixelpipe_t *pipe, const char *caller_func);
#define dt_dev_pixelpipe_synch_all(pipe) dt_dev_pixelpipe_synch_all_real(pipe, __FUNCTION__)
// adjust output node according to history stack (history pop event)
void dt_dev_pixelpipe_synch_top(dt_dev_pixelpipe_t *pipe);

// process region of interest of pixels. returns 1 if pipe was altered during processing.
int dt_dev_pixelpipe_process(dt_dev_pixelpipe_t *pipe, dt_iop_roi_t roi);

// Refresh GUI samplers from the cachelines already published by a darkroom pipe.

// disable given op and all that comes after it in the pipe:
void dt_dev_pixelpipe_disable_after(dt_dev_pixelpipe_t *pipe, const char *op);
// disable given op and all that comes before it in the pipe:
void dt_dev_pixelpipe_disable_before(dt_dev_pixelpipe_t *pipe, const char *op);

/**
 * @brief Retrieve a provider mask from the global cache and transform it to a consumer.
 *
 * @details The returned buffer is always a caller-owned working copy. If an
 * expected cache entry was evicted, `*error` is set to 1 so interactive
 * pipelines can perform one targeted provider retry. `error` may be NULL for
 * export/thumbnail callers.
 */
float *dt_dev_get_raster_mask(dt_dev_pixelpipe_t *pipe, const struct dt_iop_module_t *raster_mask_source,
                              const int raster_mask_id, const struct dt_iop_module_t *target_module,
                              int *error);

// helper function writing the pipe-processed ctmask data to dest
float *dt_dev_distort_detail_mask(const dt_dev_pixelpipe_t *pipe, float *src, const struct dt_iop_module_t *target_module);
float *dt_dev_retrieve_rawdetail_mask(const dt_dev_pixelpipe_t *pipe, const struct dt_iop_module_t *target_module);

/**
 * @brief Whether a cached output of @p piece may stand for it, called before that output is looked up.
 *
 * @details
 * The hidden `detailmask` stage publishes two cachelines: its output, a copy of its input, and the
 * detail mask, under a hash of its own. Either can be evicted without the other, and the output
 * alone cannot rebuild the mask: a consumer finding none skips the detail refinement, and its
 * output is cached under the hash of a refined one. So a cached output stands for the stage only
 * while its mask is there too. When it is, the pipe takes the mask now, as the stage's process()
 * would; when it is not, the output is invalidated so that the stage runs and publishes the mask
 * again. Any other piece's output stands as it is.
 *
 * @param pipe The pipe about to look up the output.
 * @param piece The piece the output belongs to.
 * @param output_hash The output's cache key.
 * @return TRUE when the output may stand for the piece, FALSE when it was invalidated.
 */
gboolean dt_dev_pixelpipe_rawdetail_mask_check_hit(dt_dev_pixelpipe_t *pipe, const dt_dev_pixelpipe_iop_t *piece,
                                                   const uint64_t output_hash);


/**
 * @brief Set the re-entry pipeline flag, only if no object is already capturing it.
 *
 * @details Re-entered pipelines bypass normal exact hits for one processing
 * pass. Raster-mask consumers use this after the dedicated side-band cacheline
 * was evicted while the provider image remained cached: provider and downstream
 * image states are invalidated immediately before the retry, while upstream
 * states and the synchronized node graph remain intact.
 *
 * It can be used for any case where a full pipeline recompute is needed once,
 * based on runtime module requirements, but a full cache flush would be overkill.
 *
 * NOTE: in main darkroom pipe, the coordinates of the ROI can change between
 * runs from the same thread.
 *
 * @param pipe
 * @param hash Unique ID of the object attempting capture the re-entry flag.
 * This should stay constant between 2 pipeline runs from the same thread.
 * @return gboolean TRUE if the object could capture the flag
 */
gboolean dt_dev_pixelpipe_set_reentry(dt_dev_pixelpipe_t *pipe, uint64_t hash);

/**
 * @brief Remove the re-entry pipeline flag, only if the object identifier is the one that set it.
 * See `dt_dev_pixelpipe_set_reentry`.
 *
 * @param pipe
 * @param hash Unique ID of the object attempting capture the re-entry flag.
 * This should stay constant between 2 pipeline runs from the same thread.
 * @return gboolean TRUE if the object could capture the flag
 */
gboolean dt_dev_pixelpipe_unset_reentry(dt_dev_pixelpipe_t *pipe, uint64_t hash);

// check if pipeline should re-entry after it completes
gboolean dt_dev_pixelpipe_has_reentry(dt_dev_pixelpipe_t *pipe);

// Force-reset pipeline re-entry flag, for example if we lost the unique ID of the object
// in a re-entry loop.
void dt_dev_pixelpipe_reset_reentry(dt_dev_pixelpipe_t *pipe);

#ifdef __cplusplus
}
#endif

#endif // DT_DEVELOP_PIXELPIPE_HB_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

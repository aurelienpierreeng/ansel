/*
    This file is part of the Ansel project.
    Copyright (C) 2026 Aurélien PIERRE.
    Copyright (C) 2026 Guillaume Stutin.
    
    Ansel is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.
    
    Ansel is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.
    
    You should have received a copy of the GNU General Public License
    along with Ansel.  If not, see <http://www.gnu.org/licenses/>.
*/
#ifndef DT_DEVELOP_DEV_PIXELPIPE_H
#define DT_DEVELOP_DEV_PIXELPIPE_H

#include "caches/pixelpipe_cache_wait.h"
#include <inttypes.h>
#include <stdint.h>
#include <glib.h>

#include "develop/pixelpipe_hb.h"

#ifdef __cplusplus
extern "C" {
#endif


void dt_dev_pixelpipe_rebuild_all_real(struct dt_develop_t *dev);
// Force a full rebuild of the pipe, needed when module order is changed.
// Resync the full history, which may be expensive.
// Pixelpipe cache will need to be flushed too when this is called,
// for raster masks to work properly.
#define dt_dev_pixelpipe_rebuild_all(dev) DT_DEBUG_TRACE_WRAPPER(DT_DEBUG_DEV, dt_dev_pixelpipe_rebuild_all_real, (dev))

void dt_dev_pixelpipe_update_history_main_real(struct dt_develop_t *dev);
// Invalidate the main image preview in darkroom, resync only the last history item(s)
// with pipeline nodes.
// This is the most common usecase when interacting with modules and masks.
#define dt_dev_pixelpipe_update_history_main(dev) DT_DEBUG_TRACE_WRAPPER(DT_DEBUG_DEV, dt_dev_pixelpipe_update_history_main_real, (dev))

void dt_dev_pixelpipe_update_history_preview_real(struct dt_develop_t *dev);
// Invalidate the thumbnail preview in darkroom, resync only the last history item.
#define dt_dev_pixelpipe_update_history_preview(dev) DT_DEBUG_TRACE_WRAPPER(DT_DEBUG_DEV, dt_dev_pixelpipe_update_history_preview_real, (dev))

void dt_dev_pixelpipe_update_history_all_real(struct dt_develop_t *dev);
// Invalidate the main image and the thumbnail in darkroom, resync only the last history item.
#define dt_dev_pixelpipe_update_history_all(dev) DT_DEBUG_TRACE_WRAPPER(DT_DEBUG_DEV, dt_dev_pixelpipe_update_history_all_real, (dev))

void dt_dev_pixelpipe_update_zoom_main_real(struct dt_develop_t *dev);
// Invalidate the main image preview in darkroom.
// This doesn't resync history at all, only update the coordinates of the region of interest (ROI).
#define dt_dev_pixelpipe_update_zoom_main(dev) DT_DEBUG_TRACE_WRAPPER(DT_DEBUG_DEV, dt_dev_pixelpipe_update_zoom_main_real, (dev))

void dt_dev_pixelpipe_update_zoom_preview_real(struct dt_develop_t *dev);
// Invalidate the preview in darkroom.
// This doesn't resync history at all, only update the coordinates of the region of interest (ROI).
#define dt_dev_pixelpipe_update_zoom_preview(dev) DT_DEBUG_TRACE_WRAPPER(DT_DEBUG_DEV, dt_dev_pixelpipe_update_zoom_preview_real, (dev))

void dt_dev_pixelpipe_resync_history_all_real(struct dt_develop_t *dev);
// Invalidate the main image and the thumbnail in darkroom.
// Resync the whole history with the pipeline nodes, which may be expensive.
#define dt_dev_pixelpipe_resync_history_all(dev) DT_DEBUG_TRACE_WRAPPER(DT_DEBUG_DEV, dt_dev_pixelpipe_resync_history_all_real, (dev))

void dt_dev_pixelpipe_resync_history_main_real(struct dt_develop_t *dev);
// Invalidate the main image in darkroom.
// Resync the whole history with the pipeline nodes, which may be expensive.
#define dt_dev_pixelpipe_resync_history_main(dev) DT_DEBUG_TRACE_WRAPPER(DT_DEBUG_DEV, dt_dev_pixelpipe_resync_history_main_real, (dev))

void dt_dev_pixelpipe_resync_history_preview_real(struct dt_develop_t *dev);
// Invalidate the thumbnail in darkroom.
// Resync the whole history with the pipeline nodes, which may be expensive.
#define dt_dev_pixelpipe_resync_history_preview(dev) DT_DEBUG_TRACE_WRAPPER(DT_DEBUG_DEV, dt_dev_pixelpipe_resync_history_preview_real, (dev))

// Flush caches of dev pipes and force a full recompute
void dt_dev_pixelpipe_reset_all(struct dt_develop_t *dev);

// Queue a pipeline ROI change and reprocess the main image pipeline.
void dt_dev_pixelpipe_change_zoom_main(struct dt_develop_t *dev);

// returns the dimensions of a virtual image of size (width_in, height_in) image after processing
// all modules of the pipe. This chains calls to module's modify_roi_out() methods in pipeline order.
// Doesn't actually compute pixels.
// NOTE: pipe must have nodes; NULL pipes are not supported anymore.
void dt_dev_pixelpipe_get_roi_out(struct dt_dev_pixelpipe_t *pipe, const int width_in,
                                  const int height_in, int *width, int *height);
                                
// Compute and save into each piece->roi_out/in the proper module-wise ROI to achieve
// the desired sizes from roi_out, from end to start. This chains calls to module's modify_roi_in() methods
// in pipeline reverse order.
// Doesn't actually compute pixels.
// NOTE: pipe must have nodes; NULL pipes are not supported anymore.
void dt_dev_pixelpipe_get_roi_in(struct dt_dev_pixelpipe_t *pipe, const struct dt_iop_roi_t roi_out);

// Check if current_module is performing operations that dev->gui_module (active GUI module)
// wants disabled. Use that to disable some features of current_module.
// This is used mostly with distortion operations when the active GUI module
// needs a full-ROI/undistorted input for its own editing mode,
// like moving the framing on the full image.
// WARNING: this doesn't check WHAT particular operations are performed and
// and what operations should be cancelled (nor if they should all be cancelled).
// So far, all the code uses that to prevent distortions on module output, masks and roi_out changes (cropping).
// Meaning ANY of these operations will disable ALL of these operations.
gboolean dt_dev_pixelpipe_activemodule_disables_currentmodule(struct dt_develop_t *dev,
                                                              struct dt_iop_module_t *current_module);

// wrapper for cleanup_nodes, create_nodes, synch_all and synch_top, decides upon changed event which one to
// take on. also locks dev->history_mutex.
void dt_dev_pixelpipe_change(struct dt_dev_pixelpipe_t *pipe);



// Get the global hash of a pipe node (piece), or a fallback if none.
uint64_t dt_dev_pixelpipe_node_hash(struct dt_dev_pixelpipe_t *pipe, 
                                    const struct dt_dev_pixelpipe_iop_t *piece, 
                                    const struct dt_iop_roi_t, const int pos);

/**
 * @brief Return the enabled piece owned by @p module in @p pipe.
 *
 * @details
 * GUI-side cache readers must resolve the current live piece from the current
 * pipe graph every time they sample. Piece pointers are not stable across
 * history resyncs or pipe rebuilds, so callers should never persist them.
 *
 * @param pipe Current pipe graph.
 * @param module Module instance to look up.
 *
 * @return The enabled piece matching @p module, or NULL if none exists in the
 * current pipe graph.
 */
const struct dt_dev_pixelpipe_iop_t *dt_dev_pixelpipe_get_module_piece(const struct dt_dev_pixelpipe_t *pipe,
                                                                       const struct dt_iop_module_t *module);

/**
 * @brief Return the closest enabled piece located immediately before @p piece in @p pipe.
 *
 * @details
 * Cache readers that need the input buffer of one module must reopen the previous enabled module output,
 * not simply the previous list node, because disabled pieces keep their place in `pipe->nodes` while not
 * producing any cacheline. This utility keeps that rule centralized at the pixelpipe level.
 *
 * @param pipe Current pipe graph.
 * @param piece Reference piece inside @p pipe.
 *
 * @return The previous enabled piece, or NULL if @p piece is the first enabled node or if either input is invalid.
 */
const struct dt_dev_pixelpipe_iop_t *dt_dev_pixelpipe_get_prev_enabled_piece(const struct dt_dev_pixelpipe_t *pipe,
                                                                             const struct dt_dev_pixelpipe_iop_t *piece);

/* The wait queue itself is cache state and lives in caches/pixelpipe_cache_wait.{h,c}. These
 * two names stay because ~12 files across views/, libs/, iop/ and gui/ use them, and renaming
 * them would be churn with no reader benefit: what matters is that the queue moved, not what
 * its record is spelled. */
typedef dt_pixelpipe_cache_ready_callback_t dt_dev_pixelpipe_cache_ready_callback_t;
typedef dt_pixelpipe_cache_wait_t dt_dev_pixelpipe_cache_wait_t;

/**
 * @brief Cancel one pending GUI cache wait request and clear its runtime state.
 *
 * @details
 * This removes @p wait from the shared pending queue (if connected), emits a
 * lifecycle debug log and resets the wait object to an inert state.
 * Callers should pass a short static @p reason string to make cancellations
 * traceable in logs.
 *
 * @param wait Caller-owned wait object.
 * @param reason Short static cancellation context label for debug traces.
 */
void dt_dev_pixelpipe_cache_wait_cleanup(dt_dev_pixelpipe_cache_wait_t *wait, const char *reason);

/**
 * @brief Dump pending GUI cache wait requests for lifecycle debugging.
 *
 * @details
 * This reports the current queue of not-yet-served cache wait requests, with
 * ownership tags, request ids and target hashes. Callers should use it right
 * before teardown phases (view leave / app shutdown) to identify abandoned
 * waits that never received a cacheline-ready event.
 *
 * @param reason Short caller-provided context label for the log entry.
 */
void dt_dev_pixelpipe_cache_wait_dump_pending(const char *reason);

/**
 * @brief Attach debug ownership metadata to one cache wait request.
 *
 * The cache wait manager tracks heterogeneous GUI consumers (pickers,
 * histograms, autoset, darkroom surfaces) in a shared pending queue.
 * This setter lets each caller stamp the wait object with:
 * - a stable textual tag ( @p owner_tag) used in logs,
 * - the originating runtime object pointer ( @p owner_object) used to
 *   correlate repeated requests from the same caller.
 *
 * Ownership metadata does not affect scheduling or locking decisions.
 * It only improves traceability when diagnosing missed/served requests
 * and UI/pipeline desynchronization.
 *
 * @param wait Caller-owned wait object to annotate.
 * @param owner_tag Short static owner label for debug traces.
 * @param owner_object Caller instance pointer associated with the request.
 */
void dt_dev_pixelpipe_cache_wait_set_owner(dt_dev_pixelpipe_cache_wait_t *wait,
                                           const char *owner_tag,
                                           gpointer owner_object);

/**
 * @brief Reopen one GUI-visible host cacheline, or queue the minimal pipe recompute needed to publish it.
 *
 * @details
 * GUI samplers only consume host-visible buffers. This wrapper first tries to reopen the requested cacheline:
 * - @p piece output if @p piece is not NULL,
 * - the pipe final backbuffer cacheline if @p piece is NULL.
 *
 * If that cacheline does not exist yet, or only exists as a device-side OpenCL payload, the wrapper schedules one
 * dedicated pipe run:
 * - module requests stop recursion at that module and force one host cacheline there,
 * - NULL requests ask for the final pipe backbuffer.
 *
 * The request uses a dedicated pipe state instead of pretending history changed, so the worker can rerun just
 * enough of the current synchronized graph to satisfy the GUI reader.
 *
 * @param pipe Current live pipe.
 * @param piece Target module piece, or NULL for the final backbuffer.
 * @param data Returned host-visible pixel buffer on success.
 * @param cache_entry Returned cache entry owning @p data on success.
 * @param wait Optional one-shot cacheline-ready watcher owned by the caller.
 * @param restart Optional restart callback used with @p wait when the cacheline must be published asynchronously.
 * @param restart_data Opaque pointer forwarded to @p restart.
 *
 * @return TRUE when a host buffer is immediately available, FALSE when the caller must retry after the queued pipe
 * update completed.
 */
gboolean dt_dev_pixelpipe_cache_peek_gui(dt_dev_pixelpipe_t *pipe,
                                         const struct dt_dev_pixelpipe_iop_t *piece,
                                         void **data,
                                         struct dt_pixel_cache_entry_t **cache_entry,
                                         dt_dev_pixelpipe_cache_wait_t *wait,
                                         dt_dev_pixelpipe_cache_ready_callback_t restart,
                                         gpointer restart_data);

/**
 * @brief `dt_dev_pixelpipe_cache_peek_gui()`, but the cacheline comes back RETAINED.
 *
 * @details
 * Same lookup and same queue-on-miss behaviour; the difference is ownership. The plain form hands
 * back an unreferenced entry, which is correct only for a consumer covered by somebody else's
 * keepalive reference -- the darkroom surface, the navigation thumbnail and the global picker borrow
 * a published backbuffer whose publisher holds one for them.
 *
 * A consumer sampling an INTERMEDIATE module cacheline has no such cover: those entries sit at
 * refcount 0 between renders, so the pipeline may evict one at any moment. Taking the reference
 * after the lookup returned is too late -- the entry can be freed in between, and the sampling
 * pass then reads a dangling buffer. Here the lookup and the reference happen under one hold of
 * the cache lock. Use this one, and do NOT call `dt_dev_pixelpipe_cache_ref_count_entry(TRUE, ...)`
 * on top of it.
 *
 * On success the caller owns exactly one reference and must release it with
 * `dt_dev_pixelpipe_cache_ref_count_entry(FALSE, entry)` on every exit path. On failure nothing is
 * retained.
 */
gboolean dt_dev_pixelpipe_cache_peek_gui_retained(dt_dev_pixelpipe_t *pipe,
                                                  const struct dt_dev_pixelpipe_iop_t *piece,
                                                  void **data,
                                                  struct dt_pixel_cache_entry_t **cache_entry,
                                                  dt_dev_pixelpipe_cache_wait_t *wait,
                                                  dt_dev_pixelpipe_cache_ready_callback_t restart,
                                                  gpointer restart_data);

// Direction-independent forward pass that (re)establishes the per-node buffer-format contract
// (dsc_in/dsc_out) for the whole chain from the input image descriptor, and is the single place
// that disables a node whose input is incompatible with what the previous stage publishes.
// MUST run after history/params have been committed (synch_all / synch_top / realtime) and
// BEFORE dt_pixelpipe_get_global_hash(), because that hash is cumulative over enabled nodes.
// dt_dev_pixelpipe_change() calls it automatically; callers that drive a pipe directly
// (export, snapshots) must call it themselves after dt_dev_pixelpipe_synch_all().
void dt_dev_pixelpipe_propagate_formats(struct dt_dev_pixelpipe_t *pipe);

// Compute the sequential hash over the pipeline for each module.
// Need to run after dt_dev_pixelpipe_get_roi_in() has updated processed ROI in/out
void dt_pixelpipe_get_global_hash(struct dt_dev_pixelpipe_t *pipe);

// Return TRUE if the current backbuffer of the pipe is the render of the history the pipe is synced
// to. That history may be older than the current dev history stack: see is_pipeline_valid.
gboolean dt_dev_pixelpipe_is_backbufer_valid(struct dt_dev_pixelpipe_t *pipe);

// Return TRUE if the current pipeline (topology and node parameters) is in sync with current dev history stack.
gboolean dt_dev_pixelpipe_is_pipeline_valid(struct dt_dev_pixelpipe_t *pipe);


#ifdef __cplusplus
}
#endif
#endif // DT_DEVELOP_DEV_PIXELPIPE_H

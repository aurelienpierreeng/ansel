/*
    This file is part of the Ansel project.
    Copyright (C) 2025 Alynx Zhou.
    Copyright (C) 2025-2026 Aurélien PIERRE.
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
#include "system/atomic.h"
#include "history/history.h"
#include "develop/history_merge.h"

#include <glib.h>

#ifndef DT_DEVELOP_DEV_HISTORY_H
#define DT_DEVELOP_DEV_HISTORY_H

/**
 * @file develop/dev_history.h
 *
 * The `history/history.h` defines methods to handle histories from/to database.
 * They work out of any GUI or development stack, so they don't care about modules .so.
 * This file defines binders between that and the GUI/dev objects.
 *
 */

#ifdef __cplusplus
extern "C" {
#endif

#ifndef DT_IOP_PARAMS_T
#define DT_IOP_PARAMS_T
typedef void dt_iop_params_t;
#endif

struct dt_iop_module_t;
struct dt_develop_blend_params_t;
struct dt_develop_t;

typedef struct dt_dev_history_item_t
{
  struct dt_iop_module_t *module; // pointer to image operation module
  gboolean enabled;               // switched respective module on/off
  dt_iop_params_t *params;        // parameters for this operation
  int params_size;                // serialized params size
  int module_version;             // serialized module version
  struct dt_develop_blend_params_t *blend_params;
  int blendop_params_size;        // serialized blend params size
  int blendop_version;            // serialized blend version
  char op_name[32];
  int iop_order;
  int multi_priority;
  char multi_name[128];
  GList *forms; // snapshot of dt_develop_t->forms
  int num; // num of history on database

  uint64_t hash; // module params hash.

  // Refcount, mirroring dt_masks_form_t: dev->history holds one reference per element. See
  // dt_dev_history_cow_touch(): before mutating an item in place (the "reuse previous entry"
  // path), check refcount -- if shared with something else holding a reference, clone first
  // and mutate the clone instead.
  dt_atomic_int refcount;
} dt_dev_history_item_t;


/**
 * @brief Free the whole history list attached to dev->history.
 *
 * Frees each history item and clears the list pointer.
 *
 * @param dev Develop context.
 */
void dt_dev_history_free_history(struct dt_develop_t *dev);

/**
 * @brief Allocate a fresh, blank history item with refcount 1.
 *
 * The only correct way to create a new (not duplicated-from-an-existing-one) history item --
 * centralizes the calloc + refcount init so no caller pokes dt_dev_history_item_t::refcount
 * directly. Returns NULL on allocation failure.
 */
dt_dev_history_item_t *dt_dev_history_item_create(void);

/**
 * @brief Release a reference to a history item (used as GList free callback).
 *
 * Decrements refcount; only frees params/blend_params/forms and the item itself once the
 * last reference drops.
 *
 * @param data Pointer to @ref dt_dev_history_item_t.
 */
void dt_dev_free_history_item(gpointer data);

/**
 * @brief Take a reference on a history item. Pair with dt_dev_free_history_item().
 */
dt_dev_history_item_t *dt_dev_history_item_ref(dt_dev_history_item_t *item);

/**
 * @brief Copy-on-write gate for mutating a history item in place.
 *
 * If @p hist is exclusively owned by dev->history (refcount <= 1), returns it unchanged --
 * safe to mutate directly. If it's shared with an outstanding snapshot (a slow reader like a
 * pipe resync or the background DB-write job), clones it, splices the clone into dev->history
 * in place of the original (and re-points any pipe's last_history_item that referenced it),
 * releases the original reference, and returns the clone. Callers must mutate the *returned*
 * pointer, never the one passed in.
 */
dt_dev_history_item_t *dt_dev_history_cow_touch(struct dt_develop_t *dev, dt_dev_history_item_t *hist);

/**
 * @brief A reference-sharing snapshot of dev->history, for readers that outlive a lock.
 *
 * The pipe resync is O(nodes x history) and runs every module's commit_params(): tens of ms
 * routinely, over 200 ms under mask-heavy history. Holding history_mutex as reader for all of
 * it starves the GUI thread's writer for the same duration on every edit, and glibc's
 * writer-preferring policy then blocks every NEW reader too, so one slow resync stalls the
 * whole application on the next commit. A snapshot ends that: take the read lock, copy the
 * list and reference each item, capture history_end and the hash that were written together
 * with it, release the lock -- microseconds -- and resync against the snapshot instead.
 *
 * Nothing is deep-copied. dt_dev_history_cow_touch() is the writer's side of this contract:
 * an item whose refcount is above 1 is cloned before it is mutated in place, so a snapshot
 * never observes a half-rewritten item, and dt_history_duplicate() is not needed here.
 *
 * `history_end` and `history_hash` are captured under the same lock as the list because
 * dt_dev_set_history_end_ext() writes them together: the three describe one committed state.
 * Reading the hash after releasing the lock would let a commit land in between and mark the
 * pipe as synced to history it never resynced against.
 */
typedef struct dt_dev_history_snapshot_t
{
  GList *items;          // dt_dev_history_item_t*, one reference each, same order as dev->history
  int32_t history_end;   // dt_dev_get_history_end_ext() at snapshot time
  uint64_t history_hash; // dt_dev_get_history_hash() at snapshot time
} dt_dev_history_snapshot_t;

/**
 * @brief Take a snapshot of dev->history. Caller holds history_mutex (reader suffices).
 */
void dt_dev_history_snapshot_take(struct dt_develop_t *dev, dt_dev_history_snapshot_t *snapshot);

/**
 * @brief Release every reference a snapshot holds and reset it. Needs no lock.
 */
void dt_dev_history_snapshot_release(dt_dev_history_snapshot_t *snapshot);

/**
 * @brief Fill/refresh a history item from explicit params and apply them to the module.
 *
 * This helper exists to share code between regular history edits and history merge logic.
 * It will:
 * - allocate `hist->params` and `hist->blend_params` if needed,
 * - free and replace `hist->forms` with `forms` (ownership transferred),
 * - sync history metadata from `module` (op_name, multi_name, iop_order, multi_priority),
 * - copy params/blend_params into the history buffers (params size is clamped),
 * - apply params/blend_params to the module and recompute the hash.
 *
 * @param dev          develop context (currently unused, reserved for future).
 * @param hist         history item to update (must be non-NULL).
 * @param module       destination module instance (must be non-NULL).
 * @param enabled      enabled state to store/apply.
 * @param params       params buffer (if NULL, uses `module->params`).
 * @param params_size  size of @p params in bytes (ignored if params is NULL).
 * @param blend_params blend params buffer (if NULL, uses `module->blend_params`).
 * @param forms        mask forms snapshot for this history item (ownership transferred; may be NULL).
 * @return TRUE on success, FALSE on allocation failure/invalid args.
 */
/**
 * @brief Populate a history item from module parameters and recompute hashes.
 *
 * This allocates the history buffers if needed, copies params/blend params,
 * assigns module metadata (op name, instance data), applies the values back
 * to the module to keep hashes in sync, and computes the history hash using
 * the provided mask snapshot.
 *
 * @param dev Develop context (currently unused, reserved for future use).
 * @param hist History item to update.
 * @param module Destination module instance.
 * @param enabled Enabled state to store.
 * @param params Optional params buffer (NULL uses module->params).
 * @param params_size Size of @p params in bytes (ignored if params is NULL).
 * @param blend_params Optional blend params buffer (NULL uses module->blend_params).
 * @param forms Mask snapshot to attach (ownership transferred, may be NULL).
 * @return TRUE on success, FALSE on allocation/argument failure.
 */
gboolean dt_dev_history_item_update_from_params(struct dt_develop_t *dev, dt_dev_history_item_t *hist,
                                                struct dt_iop_module_t *module, gboolean enabled,
                                                const void *params, const int32_t params_size,
                                                const struct dt_develop_blend_params_t *blend_params, GList *forms);

/**
 * @brief Return the next available multi_priority for an operation.
 *
 * @param dev Develop context.
 * @param op Operation name.
 * @return Next available instance priority (>= 1).
 */
int dt_dev_next_multi_priority_for_op(struct dt_develop_t *dev, const char *op);

/**
 * @brief Find a module instance by op name and instance metadata.
 *
 * Tries multi_name first, then falls back to matching multi_priority.
 *
 * @param dev Develop context.
 * @param op Operation name.
 * @param multi_name Instance name (may be NULL/empty).
 * @param multi_priority Instance priority.
 * @return Matching module instance or NULL.
 */
struct dt_iop_module_t *dt_dev_get_module_instance(struct dt_develop_t *dev, const char *op, const char *multi_name,
                                                   const int multi_priority);

/**
 * @brief Create a new module instance from an existing base .so.
 *
 * @param dev Develop context.
 * @param op Operation name.
 * @param multi_name Instance name (may be NULL/empty).
 * @param multi_priority Instance priority.
 * @param use_next_priority If TRUE, auto-pick the next priority for this op.
 * @return New module instance or NULL on failure.
 */
struct dt_iop_module_t *dt_dev_create_module_instance(struct dt_develop_t *dev, const char *op, const char *multi_name,
                                                      const int multi_priority, gboolean use_next_priority);
/**
 * @brief Copy params/blend params from one module instance to another.
 *
 * Optionally copies the drawn masks used by @p mod_src from @p dev_src into
 * @p dev_dest (if @p dev_src is non-NULL).
 *
 * @param dev_dest Destination develop context.
 * @param dev_src Source develop context (may be NULL to skip mask copy).
 * @param mod_dest Destination module instance.
 * @param mod_src Source module instance.
 * @return 0 on success, non-zero on allocation failure.
 */
int dt_dev_copy_module_contents(struct dt_develop_t *dev_dest, struct dt_develop_t *dev_src,
                                struct dt_iop_module_t *mod_dest, const struct dt_iop_module_t *mod_src);

/**
 * @brief Create a history item from another history item, using a destination module.
 *
 * Copies params/blend params, updates module ordering metadata, and
 * snapshots masks if needed by the source module.
 *
 * @param dev_dest Destination develop context (receives masks).
 * @param dev_src Source develop context (provides masks).
 * @param hist_src Source history item.
 * @param mod_dest Destination module instance.
 * @param out_hist Output history item (allocated on success).
 * @return 0 on success, non-zero on allocation failure.
 */
int dt_dev_history_item_from_source_history_item(struct dt_develop_t *dev_dest, struct dt_develop_t *dev_src,
                                                 const struct dt_dev_history_item_t *hist_src,
                                                 struct dt_iop_module_t *mod_dest,
                                                 struct dt_dev_history_item_t **out_hist);

/**
 * @brief Merge a list of modules into a destination image history via dt_history_merge().
 *
 * @param dev_src Source develop context (provides module params).
 * @param dest_imgid Destination image id.
 * @param mod_list List of module instances to merge.
 * @param merge_iop_order Whether to merge pipeline order (TRUE) or preserve destination (FALSE).
 * @param mode Merge strategy for history entries.
 * @param paste_instances Whether to paste module instances.
 * @param source_label Optional source label for the merge report header.
 * @return 0 on success, non-zero on failure.
 */
int dt_dev_merge_history_into_image(struct dt_develop_t *dev_src, int32_t dest_imgid, const GList *mod_list,
                                    gboolean merge_iop_order, const dt_history_merge_strategy_t mode,
                                    const gboolean paste_instances, const char *source_label,
                                    dt_hm_batch_state_t *batch);
/**
 * @brief Replace an image history with the content of @p dev_src.
 *
 * Optionally reloads default modules before writing to DB. This is used
 * by history replace and style replace paths.
 *
 * @param dev_src Source develop context.
 * @param dest_imgid Destination image id.
 * @param reload_defaults Whether to reload default modules before writing.
 * @param msg Optional debug message.
 * @return 0 on success, non-zero on failure.
 */
int dt_dev_replace_history_on_image(struct dt_develop_t *dev_src, const int32_t dest_imgid,
                                    const gboolean reload_defaults, const char *msg);

/**
 * @brief Append or update a history item for a module.
 *
 * If the last history item matches the module and @p force_new_item is FALSE,
 * the existing item is reused. Otherwise a new entry is appended.
 * If history items exist after dev->history_end, they may be removed depending
 * on module rules (see dev_history.c).
 *
 * @param dev
 * @param module
 * @param enable
 * @param force_new_item
 * @return TRUE if the pipeline topology may need to be updated (new module node).
 */
gboolean dt_dev_add_history_item_ext(struct dt_develop_t *dev, struct dt_iop_module_t *module, gboolean enable,
                                     gboolean force_new_item);

/**
 * @brief Thread-safe wrapper around dt_dev_add_history_item_ext().
 *
 * Locks history mutex, invalidates pipelines, triggers recomputation and
 * saves history. This is the typical entry point for GUI actions.
 *
 * A step of a slider or curve gesture is not committed: the pipes render it from the transient
 * slot, and history is written once, when the gesture settles (see dev_history_gui.c).
 *
 * @param dev Develop context.
 * @param module Module instance.
 * @param enable Enable state.
 * @param redraw Whether to force a GUI redraw.
 */
void dt_dev_add_history_item_real(struct dt_develop_t *dev, struct dt_iop_module_t *module, gboolean enable, gboolean redraw);

// Debug helper to follow calls to `dt_dev_add_history_item_real()`, but mostly to follow useless pipe recomputations.
#define dt_dev_add_history_item(dev, module, enable, redraw) DT_DEBUG_TRACE_WRAPPER(DT_DEBUG_DEV, dt_dev_add_history_item_real, (dev), (module), (enable), (redraw))

/** g_object data key: set it to TRUE on a widget dragged to move a value, a curve's graph, so
 *  that dt_dev_add_history_item() takes its edits for the steps of a gesture, as it does those of
 *  a bauhaus slider. */
#define DT_DEV_HISTORY_GESTURE_WIDGET "dt-history-gesture"
/** The same, for the scroll events of the widget only: the darkroom's image, where the wheel
 *  moves a curve or a slider of the focused module (its scrolled()), and a click or a drag does
 *  not. */
#define DT_DEV_HISTORY_SCROLL_GESTURE_WIDGET "dt-history-scroll-gesture"

/**
 * @brief Commit now the edit of a slider or curve gesture that is still settling, if there is one.
 *
 * @details dt_dev_add_history_item() shows such an edit from the transient slot and commits it
 * once the gesture settles: when a mouse button comes up, or 0.5 s after its last step. Anything
 * else that changes the history must land after it, or an undo would undo the step before it:
 * dt_dev_undo_start_record() calls this, and so do dt_dev_history_flush_pending_commits() and
 * dt_iop_request_focus(). GUI thread only.
 *
 * @param dev the develop context, or NULL for any.
 */
void dt_dev_history_settle_pending_edit(struct dt_develop_t *dev);

/**
 * @brief Whether an edit of @p module can be shown from the transient slot until it is committed.
 *
 * @details The pipes render the slot through _sync_focused_in_place(), which needs the focused
 * module, the one the slot serves, and an enabled history item of its own, which gives the piece
 * its enable state: the first edit of a module, or one that enables it, changes the pipe's nodes.
 * The edit must also be one that lets the runs in flight finish (dt_dev_history_commit_item_now()):
 * no raster mask. The forms may have moved since the history recorded them: the resync of each step
 * keys every piece that draws a shape against the forms of that moment (dt_dev_pixelpipe_change()),
 * so a shape slider or the wheel on a shape is a gesture too. And the module must not move
 * pixels (IOP_TAG_DISTORT): the GUI's geometry chain is rebuilt from history, at the commit.
 * GUI thread only.
 */
gboolean dt_dev_history_can_defer_commit(struct dt_develop_t *dev, struct dt_iop_module_t *iop);

/**
 * @brief Run every history commit still queued for @p dev, now.
 *
 * dt_dev_add_history_item_real() queues its commit rather than running it, so that a slider
 * drag or a combobox scroll does not run one per step. A queued request IS the user's last
 * edit, so it is run here, not discarded. The edit of a gesture still settling is committed
 * first (dt_dev_history_settle_pending_edit()).
 *
 * Any code about to tear down @p dev's pipe nodes, iop list or history MUST call this while
 * @p dev is still whole -- it is the last moment at which committing is safe, and a request
 * draining after teardown is the darkroom race described in CLAUDE.md, which crashes far
 * from where it is caused.
 *
 * @param dev the develop context, or NULL to flush every pending request.
 */
void dt_dev_history_flush_pending_commits(struct dt_develop_t *dev);

/**
 * @brief Commit one history item from a GUI control now, after the commits queued before it.
 *
 * For an edit that must land before the next statement, where dt_dev_add_history_item() would
 * be wrong (it ends the shape creation session the edit belongs to): a shape tool setting, a
 * shape created or edited on the canvas. It flushes the pending commits, so the edits queued
 * before it keep their order, then commits with the `switched` rule of the queue: an edit made
 * from a user event at least the user's timeout after the previous one keeps the outputs of the
 * state it replaces (see dt_dev_history_commit_item_now()). GUI thread only.
 */
void dt_dev_history_commit_item_from_gui(struct dt_develop_t *dev, struct dt_iop_module_t *module,
                                         gboolean enable);

/**
 * @brief Discard every history commit still queued for @p dev, without running it.
 *
 * Last-resort counterpart to dt_dev_history_flush_pending_commits(), for a @p dev already
 * too far torn down to commit to. Prefer the flush wherever the edit can still be saved.
 *
 * @param dev the develop context, or NULL to drop every pending request.
 */
void dt_dev_history_drop_pending_commits(struct dt_develop_t *dev);


/**
 * @brief Write dev->history to DB and XMP for a given image id.
 *
 * This acquires the database lock in write mode.
 *
 * @param dev Develop context.
 * @param imgid Image id.
 */
void dt_dev_write_history_ext(struct dt_develop_t *dev, const int32_t imgid);

/**
 * @brief Thread-safe wrapper around dt_dev_write_history_ext() for dev->image_storage.id.
 *
 * @param dev Develop context.
 * @param async When TRUE, schedule the write in a background job. When FALSE,
 *              write immediately before returning.
 */
void dt_dev_write_history(struct dt_develop_t *dev, gboolean async);

/**
 * @brief Apply history-loaded params to module GUIs.
 *
 * Ensures module instances shown in the GUI match the history state.
 *
 * @param dev Develop context.
 */
/* Implemented in dev_history_gui.c: ends a shape creation session, attaches missing expanders
 * and refreshes every module widget after a backend history reload. Declared here because its
 * callers are the ones already driving the engine, and the signature carries no GTK type. */
void dt_dev_history_gui_update(struct dt_develop_t *dev);

/**
 * @brief Commit one history item immediately -- record undo, take history_mutex as
 * writer, write through, resync the pipes.
 *
 * @details The engine core behind dt_dev_add_history_item(): that entry (implemented in
 * dev_history_gui.c) coalesces slider-drag input through a GTK main-loop timer and drains
 * into this. Call it directly only where queueing would be wrong.
 *
 * @param switched TRUE for an edit the user is likely to take back next (one that replaces a
 * state left on screen, not a step of a drag): the pipes keep the outputs it replaces, as for a
 * module switched on or off.
 */
void dt_dev_history_commit_item_now(struct dt_develop_t *dev, struct dt_iop_module_t *module, gboolean enable,
                                    gboolean switched);

/**
 * @brief Restores the presentation half of an undo or redo step: the module widgets, and the
 * mask view recorded for the focused module.
 *
 * @details Undo records capture `mask_edit_mode` and `request_mask_display` alongside the
 * history snapshot, because undoing an edit should also undo what the user was LOOKING at.
 * The engine replaces the history, then calls this handler -- installed by
 * dt_dev_history_gui_init(), absent headless -- with the recorded values
 * (dt_masks_edit_mode_t and dt_dev_pixelpipe_display_mask_t, widened to int so this header
 * does not need their enums). It refreshes the widgets as dt_dev_history_gui_update() does,
 * but keeps a shape creation session armed.
 */
typedef void (*dt_dev_history_undo_restore_gui_handler_t)(struct dt_develop_t *dev,
                                                          int mask_edit_mode,
                                                          int request_mask_display);
void dt_dev_history_set_undo_restore_gui_handler(dt_dev_history_undo_restore_gui_handler_t handler);

/** @brief Post-commit presentation work: viewport-size refresh for geometry-changing
 *  modules, and the enable-toggle sync a param edit may have flipped. Installed by
 *  dt_dev_history_gui_init(); the engine calls it after each immediate commit. */
typedef void (*dt_dev_history_commit_gui_handler_t)(struct dt_develop_t *dev, struct dt_iop_module_t *module);
void dt_dev_history_set_commit_gui_handler(dt_dev_history_commit_gui_handler_t handler);

/**
 * @brief Rebuild or resync pixelpipes after backend history changes.
 *
 * @param dev Develop context.
 * @param rebuild TRUE to rebuild pipeline topology, FALSE to resync only.
 */
void dt_dev_history_pixelpipe_update(struct dt_develop_t *dev, gboolean rebuild);

/**
 * @brief Check whether any image of the list is the one currently loaded in the darkroom.
 *
 * @param imgs List of image ids (GINT_TO_POINTER).
 * @return TRUE if darktable.develop is attached to one of them.
 */
gboolean dt_dev_history_is_image_in_dev(GList *imgs);

/**
 * @brief Reload the current darkroom history and refresh every dependent GUI.
 *
 * @param dev Develop context attached to darkroom.
 */
void dt_apply_dev_history_update(struct dt_develop_t *dev);

/**
 * @brief Notify the rest of the app that history changes were written.
 *
 * Updates thumbnails and emits user-visible notices when needed.
 *
 * @param dev Develop context.
 * @param imgid Image id.
 */
void dt_dev_history_notify_change(struct dt_develop_t *dev, const int32_t imgid);

/**
 * @brief Start an undo record for history changes.
 *
 * Called by the develop undo framework.
 *
 * @param dev Develop context.
 */
void dt_dev_history_undo_start_record(struct dt_develop_t *dev);
/**
 * @brief Finish an undo record for history changes.
 *
 * @param dev Develop context.
 */
void dt_dev_history_undo_end_record(struct dt_develop_t *dev);
/**
 * @brief Start an undo record with history_mutex already locked.
 *
 * Caller must hold dev->history_mutex (read or write).
 *
 * @param dev Develop context.
 */
void dt_dev_history_undo_start_record_locked(struct dt_develop_t *dev);
/**
 * @brief Finish an undo record with history_mutex already locked.
 *
 * Caller must hold dev->history_mutex (read or write).
 *
 * @param dev Develop context.
 */
void dt_dev_history_undo_end_record_locked(struct dt_develop_t *dev);
/**
 * @brief Invalidate a module pointer inside undo snapshots.
 *
 * Used when module instances are destroyed or replaced.
 *
 * @param module Module to invalidate.
 */
void dt_dev_history_undo_invalidate_module(struct dt_iop_module_t *module);

/**
 * @brief Read history and masks from DB and populate dev->history.
 *
 * Also loads default modules and auto-presets when needed. This initializes
 * module internals with the full history and does not honor history_end.
 * Call dt_dev_pop_history_items_ext() afterwards to apply history_end.
 *
 * @param dev Develop context.
 * @param imgid Image id.
 * @return TRUE if this is a newly-initialized history, FALSE otherwise.
 */
gboolean dt_dev_read_history_ext(struct dt_develop_t *dev, const int32_t imgid);

/**
 * @brief Apply history items to module params up to dev->history_end.
 *
 * Does not update the GUI; see dt_dev_pop_history_items() for GUI-aware calls.
 *
 * @param dev Develop context.
 */
void dt_dev_pop_history_items_ext(struct dt_develop_t *dev);

/**
 * @brief Thread-safe wrapper around dt_dev_pop_history_items_ext(), then update GUI.
 *
 * @param dev Develop context.
 */
void dt_dev_pop_history_items(struct dt_develop_t *dev);


/**
 * @brief Reload history from DB and rebuild pipelines/GUI state.
 *
 * Frees existing history, re-reads from DB, applies to modules,
 * and updates GUI and pipelines. Locks history mutex.
 *
 * @param dev Develop context.
 * @param imgid Image id.
 * @return TRUE if this reload initialized a first-run history.
 */
gboolean dt_dev_reload_history_items(struct dt_develop_t *dev, const int32_t imgid);


/**
 * @brief Remove a module pointer from a history list.
 *
 * Used when modules are deleted or re-instantiated.
 *
 * @param list History list.
 * @param module Module to invalidate.
 */
void dt_dev_invalidate_history_module(GList *list, struct dt_iop_module_t *module);

/**
 * @brief Get the integrity checksum of the whole history stack.
 * This should be done ONLY when history is changed, read or written.
 *
 * @param dev
 * @return uint64_t
 */
uint64_t dt_dev_history_compute_hash(struct dt_develop_t *dev);

/**
 * @brief Get the current history end index (GUI perspective).
 *
 * The index is 1-based with 0 representing the raw input image. The value is
 * sanitized against the actual history length.
 *
 * @param dev Develop context.
 * @return History end index.
 */
int32_t dt_dev_get_history_end_ext(struct dt_develop_t *dev);

/**
 * @brief Set the history end index (GUI perspective).
 *
 * The index is 1-based with 0 representing the raw input image. The value is
 * sanitized against the actual history length.
 *
 * @param dev Develop context.
 * @param index New history end index.
 */
void dt_dev_set_history_end_ext(struct dt_develop_t *dev, const uint32_t index);

/**
 * @brief Determine whether a module should be skipped during history copy.
 *
 * Evaluates module flags such as deprecated/unsafe/hidden.
 *
 * @param flags Module flags.
 * @return TRUE if module should be skipped, FALSE otherwise.
 */
gboolean dt_history_module_skip_copy(const int flags);

/**
 * @brief Merge a single module instance into a destination history.
 *
 * Creates or reuses a destination module instance and copies its parameters.
 * This does not resync the pipeline or pop history; callers should batch
 * multiple merges and resync once.
 *
 * @param dev_dest Destination develop context.
 * @param dev_src Source develop context (may be NULL to skip mask copy).
 * @param mod_src Source module instance.
 * @return 1 on success, 0 on failure.
 */
int dt_history_merge_module_into_history(struct dt_develop_t *dev_dest, struct dt_develop_t *dev_src,
                                         struct dt_iop_module_t *mod_src);

/**
 * @brief Compress an history from a loaded pipeline,
 * aka simply take a snapshot of all modules parameters.
 * This assumes the history end is properly set, which always happens
 * after calling _pop_history_item.
 * @param dev
 */
void dt_dev_history_compress(struct dt_develop_t *dev);
/**
 * @brief Variant of history compression that optionally skips DB writeback.
 *
 * @param dev Develop context.
 * @param write_history If TRUE, write history to DB/XMP after compression.
 */
void dt_dev_history_compress_ext(struct dt_develop_t *dev, gboolean write_history);
/**
 * @brief Compress history if history_end is at top, otherwise truncate.
 *
 * @param dev Develop context.
 */
void dt_dev_history_compress_or_truncate(struct dt_develop_t *dev);
/**
 * @brief Cleanup cached statements or state used by history I/O.
 */
void dt_dev_history_cleanup(void);

/**
 * @brief Initialize module defaults and insert required default modules.
 *
 * This does not read the database history. It only loads defaults and
 * optionally applies auto-presets, mirroring the internal init path used
 * by dt_dev_read_history_ext().
 *
 * @param dev Develop context.
 * @param imgid Image id.
 * @param apply_auto_presets Whether to apply auto-presets.
 * @return TRUE if this was the first initialization for the image.
 */
gboolean dt_dev_init_default_history(struct dt_develop_t *dev, const int32_t imgid, gboolean apply_auto_presets);

/**
 * @brief Find the first history item referencing a module.
 *
 * @param history_list History list.
 * @param module Module instance.
 * @return First matching history item or NULL.
 */
dt_dev_history_item_t *dt_dev_history_get_first_item_by_module(GList *history_list, struct dt_iop_module_t *module);

/**
 * @brief Find the last history item referencing a module up to history_end.
 *
 * @param history_list History list.
 * @param module Module instance.
 * @param history_end Upper bound index (GUI perspective).
 * @return Last matching history item or NULL.
 */
dt_dev_history_item_t *dt_dev_history_get_last_item_by_module(GList *history_list, struct dt_iop_module_t *module, int history_end);

/**
 * @brief Find the forms snapshot in force at history_end.
 *
 * An item without a snapshot of its own keeps the one recorded before it, the rule
 * dt_dev_pop_history_items_ext() replays, so this is the snapshot of the last item below
 * history_end that carries one.
 *
 * @param history_list History list.
 * @param history_end Upper bound index (GUI perspective); past the end of the list means all of it.
 * @return That item's snapshot, still owned by it, or NULL when no item below history_end carries one.
 */
GList *dt_dev_history_get_forms_at(GList *history_list, int history_end);

/**
 * @brief Refresh GUI module nodes to match history state.
 *
 * Removes modules without history, creates missing instances, and reorders
 * the GUI list according to history/pipeline ordering.
 *
 * @param dev Develop context.
 * @param iop Module list pointer.
 * @param history History list.
 * @return 0 on success, non-zero on error.
 */
/** @param removed_gui_modules When non-NULL, receives the instances unlinked from @p iop.
 * Their widgets are NOT touched here -- they used to be destroyed inside history_mutex,
 * which is exactly the GTK-inside-the-engine-lock hazard this parameter removes. The
 * caller (dt_dev_history_gui_update() in dev_history_gui.c) destroys them after unlock
 * and frees the list; the modules themselves stay parked in dev->alliop. */
int dt_dev_history_refresh_nodes_ext(struct dt_develop_t *dev, GList **iop, GList *history,
                                     GList **removed_gui_modules);

/** truncate history stack */
void dt_dev_history_truncate(struct dt_develop_t *dev, const int32_t imgid);

/**
 * @brief Out-of-history transient param channel.
 *
 * @details
 * Lets a focused module (drawlayer realtime stroke, ashift/crop edit mode) push a thread-safe snapshot
 * of its in-progress parameters to the pipeline for rendering, WITHOUT writing permanent history.
 * `module->params` belongs to the GUI thread and must never be read from the pipeline; instead the
 * module copies its transient params into this dev-owned slot under a mutex. The pipeline reads them
 * (also under the mutex) and commits them through the normal `commit_params()` path, so the transient
 * state reaches the cache through the usual `piece->global_hash` mechanism. Only one module — the
 * focused `gui_module` — is active at a time. History is touched only at the real commit, so undo/redo
 * is not polluted and the database is not written per frame.
 */

/**
 * @brief Publish (copy) `module`'s transient params for the pipeline.
 *
 * @details GUI/worker thread only. Replaces any previously published slot. `blend_params` may be NULL
 * to keep using the history blend params. Does NOT trigger a recompute: the caller flags the pipe the
 * way that fits its case — a realtime module raises `DT_DEV_PIPE_TOP_CHANGED` on the main pipe for a
 * fast focused-piece resync, while a geometry-changing edit (crop/ashift) calls
 * `dt_dev_pixelpipe_resync_history_all()` so every pipe replans ROI/formats.
 *
 * `key_by_serial` TRUE gives each publish a cache identity of its own, its serial: for pixels that
 * change outside the params, a drawlayer stroke. FALSE keys the render by the params alone, as their
 * commit would be: a slider or curve gesture, whose steps then find any render of the same params in
 * the cache, and whose commit finds the last step's.
 */
void dt_dev_transient_params_set(struct dt_iop_module_t *module, const void *params, size_t params_size,
                                 const void *blend_params, size_t blend_size, gboolean key_by_serial);

/**
 * @brief Drop the transient slot if it belongs to `module`.
 *
 * @details GUI/worker thread only. Call on commit/cancel/edit-exit/focus-loss. Does NOT trigger a
 * recompute (see `_set`); the caller re-triggers the pipe so it renders the committed history state.
 */
void dt_dev_transient_params_clear(struct dt_iop_module_t *module);

/**
 * @brief Copy the active transient params for `module` into caller buffers (pipeline thread).
 *
 * @details Returns FALSE (and leaves buffers untouched) when no transient slot is active for `module`
 * or the buffer sizes do not match the published snapshot. When it returns TRUE, `out_params` holds a
 * private copy safe to pass to `commit_params()`. `out_blend`/`out_blend_size` may be NULL/0 if the
 * caller does not want the transient blend; `*out_has_blend` (optional) reports whether a transient
 * blend snapshot was present and copied. `*out_serial` (optional) is the serial to fold into the
 * piece's identity, or 0 for a publish keyed by its params alone (see `_set`).
 */
gboolean dt_dev_transient_params_get(struct dt_develop_t *dev, const struct dt_iop_module_t *module,
                                     void *out_params, size_t out_params_size,
                                     void *out_blend, size_t out_blend_size, gboolean *out_has_blend,
                                     uint64_t *out_serial);

/** @brief Whether a transient slot is currently active for `module` (cheap, locked read). */
gboolean dt_dev_transient_params_active(struct dt_develop_t *dev, const struct dt_iop_module_t *module);

/** Deep-copy a history list. Defined in dev_history.c; declared in history/history.h until it
 *  was moved here, since it walks dt_dev_history_item_t and resolves modules through
 *  dt_iop_get_module() -- neither of which layer 1 can see. */
GList *dt_history_duplicate(GList *hist);

#ifdef __cplusplus
}
#endif

#endif // DT_DEVELOP_DEV_HISTORY_H

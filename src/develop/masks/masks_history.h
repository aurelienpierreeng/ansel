/*
    This file is part of Ansel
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
    along with darktable.  If not, see <http://www.gnu.org/licenses/>.
*/

/** @file
 * Lifecycle and sharing of dt_masks_form_t objects between dev->forms and the
 * per-history-item / undo-redo snapshots (hist->forms), and the snapshot a style stores.
 *
 * Forms are refcounted instead of deep-copied: dt_masks_snapshot_current_forms()
 * and dt_masks_replace_current_forms() share pointers with dev->forms rather than
 * cloning the whole flat list. A form is only cloned, on the spot, the moment it
 * is actually about to be mutated while something else still references it
 * (dt_masks_cow_touch).
 */

#ifndef DT_DEVELOP_MASKS_MASKS_HISTORY_H
#define DT_DEVELOP_MASKS_MASKS_HISTORY_H

/* Deliberately does NOT include develop/masks.h: that header includes this one at
 * its bottom (dt_masks_form_t must be complete first), so including it back formed
 * an include cycle that only #pragma once made compilable. Every declaration below
 * takes its arguments by POINTER, so tag declarations are sufficient. */

#include <glib.h>
#include <stdint.h>

struct dt_develop_t;
struct dt_dev_history_item_t;
struct dt_masks_form_t;

#ifdef __cplusplus
extern "C" {
#endif

/** take a reference on a form (increments its refcount); returns the same pointer */
struct dt_masks_form_t *dt_masks_form_ref(struct dt_masks_form_t *form);

/** release a reference on a form; frees it once the last reference is dropped.
 *  Signature matches GDestroyNotify for use with g_list_free_full(). */
void dt_masks_form_unref(struct dt_masks_form_t *form);

/** Ensure `form` is private to `dev->forms` before mutating it in place: if
 *  anything else still references it (refcount > 1, e.g. a history snapshot),
 *  clone it, splice the clone into dev->forms (and dev->form_gui->form_visible
 *  if it pointed at the old object) in its place, and release the old
 *  reference. Returns the form to mutate: either the original (fast path,
 *  refcount == 1) or the fresh clone. No-op (returns `form` unchanged) if
 *  `form` is not found in dev->forms (e.g. a transient, not-yet-appended
 *  in-creation shape). */
struct dt_masks_form_t *dt_masks_cow_touch(struct dt_develop_t *dev, struct dt_masks_form_t *form);

/** replace dev->forms with forms: shares references with `forms`, does not
 *  deep-copy. `forms` is typically a hist->forms snapshot. Brings dev->forms_hash
 *  to them and clears dev->forms_changed: they are the forms of a recorded state. */
void dt_masks_replace_current_forms(struct dt_develop_t *dev, GList *forms);

/** snapshot current dev->forms: shares references, does not deep-copy.
 *  Optionally reset dev->forms_changed. */
GList *dt_masks_snapshot_current_forms(struct dt_develop_t *dev, gboolean reset_changed);

/** Whether two forms snapshots hold the same objects, in the same order. Comparing pointers is
 *  exact while both snapshots are held: dt_masks_cow_touch() clones a form a snapshot shares
 *  before any edit, so an edited form is a pointer the older snapshot does not hold. */
gboolean dt_masks_forms_snapshots_same(const GList *a, const GList *b);

/** Drop every reference a snapshot holds and set it to NULL. NULL-safe. */
void dt_masks_forms_snapshot_release(GList **snapshot);

/** The forms `history` holds at its item `item`: the snapshot of the last item up to and including
 *  it that carries one, as dt_dev_pop_history_items_ext() would leave dev->forms there. NULL when
 *  `item` is not in `history`. Borrowed: valid while the history lives. */
GList *dt_masks_history_forms_at(GList *history, const struct dt_dev_history_item_t *item);

/** TRUE when `forms` holds a form of id `formid`. */
gboolean dt_masks_forms_hold(GList *forms, const int formid);

/** Add to `*shapes` the group `mask_id` of `forms` and every form it holds, recursively, skipping
 *  the ids `*shapes` already holds. `*shapes` holds references: release it with
 *  dt_masks_forms_snapshot_release(). Implemented in masks.c. */
void dt_masks_collect_shapes(GList **shapes, GList *forms, const int mask_id);

/** Replace the shapes a style stores with `shapes`. Implemented in masks.c. */
void dt_masks_write_style_shapes(const int32_t styleid, GList *shapes);

/** The shapes a style stores, as references to release with dt_masks_forms_snapshot_release().
 *  A shape that cannot be read is left out. Implemented in masks.c. */
GList *dt_masks_read_style_shapes(const int32_t styleid);

/** Add to every forms snapshot of `history` (a list of dt_dev_history_item_t) the forms that
 *  dev->forms holds and `forms_before` does not, for when the items that brought them now sit
 *  below snapshots taken before they existed. A snapshot that already holds a form with the
 *  same id keeps its own. */
void dt_masks_history_carry_new_forms(struct dt_develop_t *dev, GList *forms_before, GList *history);

/** Release every reference this dev holds on any form, and empty both lists.
 *
 *  dev->forms and dev->allforms are INDEPENDENT claims on possibly-shared objects
 *  (dt_masks_append_form() and dt_masks_create_ext() each take their own reference), so both are
 *  released and neither is unconditionally freed: a form referenced by both only reaches
 *  refcount 0 once.
 *
 *  Takes dev->masks_mutex as writer itself -- do NOT wrap the call in one. That mistake is silent
 *  rather than a deadlock, because dt_pthread_rwlock_t tracks same-thread recursive writers, so it
 *  would leave a trap for the next reader rather than a failure.
 *
 *  Does not touch dev->form_gui: that is the GUI's object, torn down by dt_masks_gui_cleanup(). */
void dt_masks_release_all_forms(struct dt_develop_t *dev);

#ifdef __cplusplus
}
#endif
#endif // DT_DEVELOP_MASKS_MASKS_HISTORY_H

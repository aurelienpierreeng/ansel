/*
    This file is part of darktable,
    Copyright (C) 2009-2015, 2018 johannes hanika.
    Copyright (C) 2010 Alexandre Prokoudine.
    Copyright (C) 2010-2011 Bruce Guenter.
    Copyright (C) 2010-2012 Henrik Andersson.
    Copyright (C) 2011 Karl Mikaelsson.
    Copyright (C) 2011 Mikko Ruohola.
    Copyright (C) 2011 Omari Stephens.
    Copyright (C) 2011 Robert Bieber.
    Copyright (C) 2011 Rostyslav Pidgornyi.
    Copyright (C) 2011-2019 Tobias Ellinghaus.
    Copyright (C) 2012-2014, 2016, 2020-2021 Aldric Renaudin.
    Copyright (C) 2012 Antony Dovgal.
    Copyright (C) 2012 Moritz Lipp.
    Copyright (C) 2012 Richard Wonka.
    Copyright (C) 2012-2014, 2016-2017 Ulrich Pegelow.
    Copyright (C) 2013-2022 Pascal Obry.
    Copyright (C) 2014, 2020 Dan Torop.
    Copyright (C) 2014 parafin.
    Copyright (C) 2014-2015 Pedro Côrte-Real.
    Copyright (C) 2014-2017 Roman Lebedev.
    Copyright (C) 2016 Alexander V. Smal.
    Copyright (C) 2017, 2021 luzpaz.
    Copyright (C) 2018-2019 Edgardo Hoszowski.
    Copyright (C) 2019 Alexander Blinne.
    Copyright (C) 2019-2020, 2022-2026 Aurélien PIERRE.
    Copyright (C) 2019-2021 Diederik Ter Rahe.
    Copyright (C) 2019-2022 Hanno Schwalm.
    Copyright (C) 2019 Heiko Bauke.
    Copyright (C) 2019-2020 Philippe Weyland.
    Copyright (C) 2020-2021 Chris Elston.
    Copyright (C) 2020 GrahamByrnes.
    Copyright (C) 2020 Harold le Clément de Saint-Marcq.
    Copyright (C) 2020 Hubert Kowalski.
    Copyright (C) 2020 JP Verrue.
    Copyright (C) 2020-2021 Ralf Brown.
    Copyright (C) 2021 paolodepetrillo.
    Copyright (C) 2021 Sakari Kapanen.
    Copyright (C) 2022 Martin Bařinka.
    Copyright (C) 2023 Alynx Zhou.
    Copyright (C) 2023 lologor.
    Copyright (C) 2023 Luca Zulberti.
    Copyright (C) 2023 Ricky Moon.
    Copyright (C) 2025-2026 Guillaume Stutin.
    Copyright (C) 2025 Miguel Moquillon.
    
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
#include "widgets/widget_settings.h"
#include "control/control.h"
#include "common/conf.h"
#include "history/history.h"
#include "history/notify.h"
#include "history/presets.h"   // FOR_RAW/FOR_LDR/... matched against the image at auto-apply
#include "database/history_repository.h"

#include "common/undo.h"
#include "caches/image_cache.h"
#include "develop/history_merge.h"
#include "develop/iop_order.h"
#include "develop/dev_history.h"
#include "develop/blend.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/pixelpipe_hb.h"
#include "develop/masks.h"
#include "develop/supervisor.h"
#include "develop/gui_throttle.h"
#include "develop/geometry/geometry.h"
#include "system/atomic.h"


#include <inttypes.h>

#include <glib.h>
#include "common/hash.h"
#include "gui/application.h"

static void _process_history_db_entry(dt_develop_t *dev, const int32_t imgid, const int id, const int num,
                                      const int modversion, const char *operation, const void *module_params,
                                      const int param_length, const gboolean enabled, const void *blendop_params,
                                      const int bl_length, const int blendop_version, const int multi_priority,
                                      const char *multi_name, const char *preset_name, int *legacy_params,
                                      const gboolean presets);

typedef struct dt_dev_history_db_ctx_t
{
  dt_develop_t *dev;
  int32_t imgid;
  int *legacy_params;
  gboolean presets;
} dt_dev_history_db_ctx_t;

gboolean dt_dev_init_default_history(dt_develop_t *dev, const int32_t imgid, gboolean apply_auto_presets);

/**
 * @brief Adapter callback for history DB rows.
 *
 * Converts DB row fields into a history item and appends it to dev->history.
 *
 * @param user_data Context pointer (dt_dev_history_db_ctx_t).
 * @param id Image id from DB row.
 * @param num History index.
 * @param modversion Module version stored in DB.
 * @param operation Operation name.
 * @param module_params Module params blob.
 * @param param_length Params blob length.
 * @param enabled Enabled flag from DB.
 * @param blendop_params Blend params blob.
 * @param bl_length Blend blob length.
 * @param blendop_version Blend params version.
 * @param multi_priority Instance priority.
 * @param multi_name Instance name.
 * @param preset_name Optional preset name (for auto presets).
 */
static void _dev_history_db_row_cb(void *user_data, const int32_t id, const int num, const int modversion,
                                   const char *operation, const void *module_params, const int param_length,
                                   const gboolean enabled, const void *blendop_params, const int bl_length,
                                   const int blendop_version, const int multi_priority, const char *multi_name,
                                   const char *preset_name)
{
  dt_dev_history_db_ctx_t *ctx = (dt_dev_history_db_ctx_t *)user_data;
  _process_history_db_entry(ctx->dev, ctx->imgid, id, num, modversion, operation, module_params, param_length, enabled,
                            blendop_params, bl_length, blendop_version, multi_priority, multi_name, preset_name,
                            ctx->legacy_params, ctx->presets);
}

// returns the first history item with hist->module == module
dt_dev_history_item_t *dt_dev_history_get_first_item_by_module(GList *history_list, dt_iop_module_t *module)
{
  dt_dev_history_item_t *hist_mod = NULL;
  for(GList *history = g_list_first(history_list); history; history = g_list_next(history))
  {
    dt_dev_history_item_t *hist = (dt_dev_history_item_t *)(history->data);

    if(hist->module == module)
    {
      hist_mod = hist;
      break;
    }
  }
  return hist_mod;
}

dt_dev_history_item_t *dt_dev_history_get_last_item_by_module(GList *history_list, dt_iop_module_t *module, int history_end)
{
  dt_dev_history_item_t *hist_mod = NULL;
  for(GList *history = g_list_nth(history_list, history_end -1); history; history = g_list_previous(history))
  {
    dt_dev_history_item_t *hist = (dt_dev_history_item_t *)(history->data);

    if(hist->module == module)
    {
      hist_mod = hist;
      break;
    }
  }
  return hist_mod;
}

gboolean dt_dev_history_item_update_from_params(dt_develop_t *dev, dt_dev_history_item_t *hist, dt_iop_module_t *module,
                                               const gboolean enabled, const void *params, const int32_t params_size,
                                               const dt_develop_blend_params_t *blend_params, GList *forms)
{
  if(IS_NULL_PTR(hist) || IS_NULL_PTR(module)) return FALSE;

  if(IS_NULL_PTR(hist->params))
  {
    hist->params = g_malloc0(module->params_size);
    if(IS_NULL_PTR(hist->params)) return FALSE;
  }

  if(IS_NULL_PTR(hist->blend_params))
  {
    hist->blend_params = g_malloc0(sizeof(dt_develop_blend_params_t));
    if(IS_NULL_PTR(hist->blend_params)) return FALSE;
  }

  if(!IS_NULL_PTR(hist->forms))
  {
    g_list_free_full(hist->forms, (void (*)(void *))dt_masks_form_unref);
    hist->forms = NULL;
  }
  hist->forms = forms;

  module->enabled = enabled;
  hist->enabled = enabled;
  hist->module = module;
  hist->params_size = module->params_size;
  hist->module_version = module->version();
  hist->blendop_params_size = sizeof(dt_develop_blend_params_t);
  hist->blendop_version = dt_develop_blend_version();
  hist->iop_order = module->iop_order;
  hist->multi_priority = module->multi_priority;
  g_strlcpy(hist->op_name, module->op, sizeof(hist->op_name));
  g_strlcpy(hist->multi_name, module->multi_name, sizeof(hist->multi_name));

  const void *src_params = params ? params : module->params;
  const int32_t src_size = params ? params_size : module->params_size;
  const int32_t sz = MIN(module->params_size, src_size);
  if(!IS_NULL_PTR(src_params) && !IS_NULL_PTR(hist->params) && sz > 0) memcpy(hist->params, src_params, sz);

  const dt_develop_blend_params_t *src_blend = blend_params ? blend_params : module->blend_params;
  if(src_blend && hist->blend_params) memcpy(hist->blend_params, src_blend, sizeof(dt_develop_blend_params_t));

  // Apply to module to keep the hash in sync.
  if(hist->params && module->params && module->params_size > 0)
    memcpy(module->params, hist->params, module->params_size);
  dt_iop_commit_blend_params(module, hist->blend_params);

  // Committing a new/updated item: when no forms snapshot was taken (include_masks declined),
  // the live dev->forms IS the state being persisted, so hash against it — a module whose
  // blend params link a mask group must never hash blind to that group's content (#1060).
  // History REPLAY must not use this helper's fallback: it hashes via _history_to_module()
  // against the snapshot accumulated at the item's position instead.
  dt_iop_compute_module_hash(module, !IS_NULL_PTR(hist->forms) ? hist->forms : dev->forms);
  hist->hash = module->hash;

  return TRUE;
}

int dt_dev_next_multi_priority_for_op(dt_develop_t *dev, const char *op)
{
  int max_priority = 0;
  for(const GList *l = g_list_first(dev->iop); l; l = g_list_next(l))
  {
    const dt_iop_module_t *m = (const dt_iop_module_t *)l->data;
    if(strcmp(m->op, op)) continue;
    max_priority = MAX(max_priority, m->multi_priority);
  }
  return max_priority + 1;
}

dt_iop_module_t *dt_dev_get_module_instance(dt_develop_t *dev, const char *op, const char *multi_name,
                                            const int multi_priority)
{
  const char *name = (multi_name && *multi_name) ? multi_name : NULL;
  dt_iop_module_t *module = dt_iop_get_module_by_instance_name(dev->iop, op, name);
  if(IS_NULL_PTR(module) && (IS_NULL_PTR(name) || *name == '\0'))
    module = dt_iop_get_module_by_op_priority(dev->iop, op, multi_priority);
  if(IS_NULL_PTR(module) && (IS_NULL_PTR(name) || *name == '\0'))
    module = dt_iop_get_module_by_op_priority(dev->iop, op, 0);
  return module;
}

dt_iop_module_t *dt_dev_create_module_instance(dt_develop_t *dev, const char *op, const char *multi_name,
                                               const int multi_priority, gboolean use_next_priority)
{
  dt_iop_module_t *base = dt_iop_get_module_by_op_priority(dev->iop, op, 0);
  if(IS_NULL_PTR(base)) base = dt_iop_get_module_by_op_priority(dev->iop, op, -1);
  if(IS_NULL_PTR(base)) return NULL;

  if((base->flags() & IOP_FLAGS_ONE_INSTANCE) == IOP_FLAGS_ONE_INSTANCE)
    return base;

  dt_iop_module_t *module = (dt_iop_module_t *)calloc(1, sizeof(dt_iop_module_t));
  if(IS_NULL_PTR(module)) return NULL;

  if(dt_iop_load_module(module, base->so, dev))
  {
    fprintf(stderr, "[dt_dev_create_module_instance] can't load module %s\n", op);
    dt_free(module);
    return NULL;
  }

  module->instance = base->instance;
  module->enabled = FALSE;
  module->multi_priority = use_next_priority ? dt_dev_next_multi_priority_for_op(dev, op) : multi_priority;
  g_strlcpy(module->multi_name, multi_name ? multi_name : "", sizeof(module->multi_name));

  dev->iop = g_list_append(dev->iop, module);
  return module;
}

int dt_dev_copy_module_contents(dt_develop_t *dev_dest, dt_develop_t *dev_src, dt_iop_module_t *mod_dest,
                                const dt_iop_module_t *mod_src)
{
  mod_dest->enabled = mod_src->enabled;

  const int32_t sz_dest = mod_dest->params_size;
  const int32_t sz_src = mod_src->params_size;

  // If both param sizes don't match, we have a serious problem
  assert(sz_dest == sz_src);
  if(sz_dest != sz_src) return 1;

  const int32_t sz = MIN(sz_dest, sz_src);
  if(sz > 0) memcpy(mod_dest->params, mod_src->params, sz);

  if(mod_src->blend_params) dt_iop_commit_blend_params(mod_dest, mod_src->blend_params);

  if(dev_src && dt_masks_copy_used_forms_for_module(dev_dest, dev_src, mod_src)) return 1;
  return 0;
}

int dt_dev_history_item_from_source_history_item(dt_develop_t *dev_dest, dt_develop_t *dev_src,
                                                 const dt_dev_history_item_t *hist_src, dt_iop_module_t *mod_dest,
                                                 dt_dev_history_item_t **out_hist)
{
  if(IS_NULL_PTR(hist_src) || IS_NULL_PTR(hist_src->module) || IS_NULL_PTR(mod_dest) || IS_NULL_PTR(out_hist))
  {
    dt_print(DT_DEBUG_HISTORY | DT_DEBUG_VERBOSE,
             "[dt_dev_history_item_from_source_history_item] invalid input: hist=%s hist_module=%s dest=%s out=%s\n",
             hist_src ? "yes" : "no", hist_src && hist_src->module ? "yes" : "no",
             mod_dest ? "yes" : "no", out_hist ? "yes" : "no");
    return 1;
  }

  dt_dev_history_item_t *hist = dt_dev_history_item_create();
  if(IS_NULL_PTR(hist))
  {
    dt_print(DT_DEBUG_HISTORY | DT_DEBUG_VERBOSE,
             "[dt_dev_history_item_from_source_history_item] allocation failed: src=%s multi='%s'\n",
             hist_src->module->op, hist_src->module->multi_name);
    return 1;
  }

  if(dt_masks_copy_used_forms_for_module(dev_dest, dev_src, hist_src->module))
  {
    dt_print(DT_DEBUG_HISTORY | DT_DEBUG_VERBOSE,
            "[dt_dev_history_item_from_source_history_item] Forms copy failed: src=%s multi='%s'\n",
            hist_src->module->op, hist_src->module->multi_name);
    dt_dev_free_history_item(hist);
    return 1;
  }

  gboolean raster_used = FALSE;
  gboolean drawn_used = FALSE;
  gboolean parametric_used = FALSE;
  GList *forms_snapshot = NULL;
  if(dt_iop_module_needs_mask_history_ext(hist_src->module, &raster_used, &drawn_used, &parametric_used))
  {
    if(drawn_used)
    {
      forms_snapshot = dt_masks_snapshot_current_forms(dev_dest, FALSE);
      if(IS_NULL_PTR(forms_snapshot))
      {
        dt_print(DT_DEBUG_HISTORY | DT_DEBUG_VERBOSE,
                "[dt_dev_history_item_from_source_history_item] %s '%s' uses drawn mask but there is no destination mask forms to snapshot\n",
                hist_src->module->op, hist_src->module->multi_name);

        dt_dev_free_history_item(hist);
        return 1;
      }
    }
  }

  if(!dt_dev_history_item_update_from_params(dev_dest, hist, mod_dest, hist_src->enabled, hist_src->params,
                                             hist_src->module->params_size, hist_src->blend_params, forms_snapshot))
  {
    dt_print(DT_DEBUG_HISTORY | DT_DEBUG_VERBOSE,
             "[dt_dev_history_item_from_source_history_item] params update failed: src=%s multi='%s' "
             "dest=%s multi='%s' src_params=%d dest_params=%d\n",
             hist_src->module->op, hist_src->module->multi_name, mod_dest->op, mod_dest->multi_name,
             hist_src->module->params_size, mod_dest->params_size);
    dt_dev_free_history_item(hist);
    return 1;
  }

  *out_hist = hist;
  return 0;
}

int dt_dev_merge_history_into_image(dt_develop_t *dev_src, int32_t dest_imgid, const GList *mod_list,
                                    gboolean merge_iop_order, const dt_history_merge_strategy_t mode,
                                    const gboolean paste_instances, const char *source_label,
                                    dt_hm_batch_state_t *batch)
{
  if(dest_imgid <= 0) return 1;
  if(IS_NULL_PTR(mod_list)) return 0;

  dt_develop_t dev_dest = { 0 };
  dt_dev_init(&dev_dest, FALSE);
  const gboolean first_run = dt_dev_reload_history_items(&dev_dest, dest_imgid);

  if(first_run)
  {
    /* Match the persistent state produced by opening the destination in darkroom
     * after a history deletion: the first-run defaults, auto-presets, image
     * flags and resulting module order must exist before paste/style merging.
     */
    dt_image_t *image = dt_image_cache_get(dest_imgid, 'w');
    if(!IS_NULL_PTR(image))
    {
      *image = dev_dest.image_storage;
      dt_image_cache_write_release(image, DT_IMAGE_CACHE_SAFE);
    }

    dt_dev_write_history_ext(&dev_dest, dest_imgid);
  }

  /* Honor the high-level "use source pipeline order" choice on every image, including freshly recreated
   * destinations. The topological solve still falls back to destination order when source constraints are
   * unsatisfiable, so this stays safe while making the batch decision apply uniformly. */
  const int ret_val = dt_history_merge(&dev_dest, dev_src, dest_imgid, mod_list, merge_iop_order, mode,
                                       paste_instances, source_label, batch);

  if(ret_val == 0)
  {
    dt_dev_pop_history_items_ext(&dev_dest);
    dt_dev_write_history(&dev_dest, FALSE);
  }

  dt_dev_cleanup(&dev_dest);
  return ret_val;
}

/**
 * @brief Find the first history item matching a module operation name.
 *
 * @param dev Develop context.
 * @param module Module instance to match by op name.
 * @return First matching history item or NULL.
 */
static dt_dev_history_item_t *_search_history_by_op(dt_develop_t *dev, const dt_iop_module_t *module) REQUIRES_SHARED(dev->history_mutex)
{
  dt_dev_history_item_t *hist_mod = NULL;
  for(GList *history = g_list_first(dev->history); history; history = g_list_next(history))
  {
    dt_dev_history_item_t *hist = (dt_dev_history_item_t *)(history->data);
    if(!hist || !hist->module) continue;

    if(strcmp(hist->module->op, module->op) == 0)
    {
      hist_mod = hist;
      break;
    }
  }
  return hist_mod;
}

/**
 * @brief Resolve or create the destination module instance for history merge.
 *
 * Attempts to reuse existing instances when possible, otherwise creates a new instance.
 *
 * @param dev_dest Destination develop context.
 * @param mod_src Source module instance.
 * @param created Output flag set TRUE if a new instance is created.
 * @param reused_base Output flag set TRUE if an existing base instance is reused.
 * @return Destination module instance or NULL on failure.
 */
static dt_iop_module_t *_history_merge_resolve_dest_instance(dt_develop_t *dev_dest,
                                                             const dt_iop_module_t *mod_src,
                                                             gboolean *created,
                                                             gboolean *reused_base) REQUIRES_SHARED(dev_dest->history_mutex)
{
  *created = FALSE;
  *reused_base = FALSE;

  if(mod_src->flags() & IOP_FLAGS_ONE_INSTANCE)
    return dt_iop_get_module_by_op_priority(dev_dest->iop, mod_src->op, -1);

  dt_iop_module_t *module
      = dt_dev_get_module_instance(dev_dest, mod_src->op, mod_src->multi_name, mod_src->multi_priority);
  if(module) return module;

  if(_search_history_by_op(dev_dest, mod_src) == NULL)
  {
    module = dt_iop_get_module_by_op_priority(dev_dest->iop, mod_src->op, -1);
    if(!IS_NULL_PTR(module))
    {
      *reused_base = TRUE;
      return module;
    }
  }

  module = dt_dev_create_module_instance(dev_dest, mod_src->op, mod_src->multi_name, mod_src->multi_priority, FALSE);
  if(module) *created = TRUE;

  return module;
}

// dev_src is used only to copy masks, if no mask will be copied it can be null
int dt_history_merge_module_into_history(dt_develop_t *dev_dest, dt_develop_t *dev_src, dt_iop_module_t *mod_src)
  REQUIRES(dev_dest->history_mutex)
{
  gboolean created = FALSE;
  gboolean reused_base = FALSE;
  dt_iop_module_t *module = _history_merge_resolve_dest_instance(dev_dest, mod_src, &created, &reused_base);
  if(IS_NULL_PTR(module)) return 0;

  if(mod_src->flags() & IOP_FLAGS_ONE_INSTANCE)
  {
    dt_print(DT_DEBUG_HISTORY, "[dt_history_merge_module_into_history] %s (%s) will be overriden in target history by parameters from source history\n",
             mod_src->name(), mod_src->multi_name);
  }
  else if(created)
  {
    dt_print(DT_DEBUG_HISTORY, "[dt_history_merge_module_into_history] %s (%s) will be inserted as a new instance in target history\n",
             mod_src->name(), mod_src->multi_name);
  }
  else if(reused_base)
  {
    dt_print(DT_DEBUG_HISTORY, "[dt_history_merge_module_into_history] %s (%s) will be enabled in target history with parameters from source history\n",
             mod_src->name(), mod_src->multi_name);
  }

  g_strlcpy(module->multi_name, mod_src->multi_name, sizeof(module->multi_name));

  if(dt_dev_copy_module_contents(dev_dest, dev_src, module, mod_src)) return 0;

  dt_dev_add_history_item_ext(dev_dest, module, FALSE, FALSE);

  return 1;
}
/**
 * @brief Deep-copy a history list.
 *
 * Duplicates params, blend params and masks for each history item.
 *
 * @param hist Source history list.
 * @return Newly-allocated history list.
 */
GList *dt_history_duplicate(GList *hist)
{
  GList *result = NULL;
  for(GList *h = g_list_first(hist); h; h = g_list_next(h))
  {
    const dt_dev_history_item_t *old = (dt_dev_history_item_t *)(h->data);
    dt_dev_history_item_t *new = (dt_dev_history_item_t *)malloc(sizeof(dt_dev_history_item_t));

    memcpy(new, old, sizeof(dt_dev_history_item_t));
    dt_atomic_set_int(&new->refcount, 1); // independent deep copy, not a shared reference

    dt_iop_module_t *module = (old->module) ? old->module : dt_iop_get_module(old->op_name);

    if(old->params && old->params_size > 0)
    {
      new->params = malloc(old->params_size);
      memcpy(new->params, old->params, old->params_size);
    }

    if(IS_NULL_PTR(module))
      fprintf(stderr, "[_duplicate_history] can't find base module for %s\n", old->op_name);

    if(old->blend_params && old->blendop_params_size > 0)
    {
      new->blend_params = malloc(old->blendop_params_size);
      memcpy(new->blend_params, old->blend_params, old->blendop_params_size);
    }

    if(old->forms)
    {
      // Share references with old->forms instead of deep-copying: forms are refcounted
      // and cloned on write (dt_masks_cow_touch), not on snapshot (see masks_history.h).
      new->forms = g_list_copy(old->forms);
      for(GList *form_node = new->forms; form_node; form_node = g_list_next(form_node))
        dt_masks_form_ref((dt_masks_form_t *)form_node->data);
    }

    result = g_list_prepend(result, new);
  }

  return g_list_reverse(result);  // list was built in reverse order, so un-reverse it
}

/* Installed by dt_dev_history_gui_init(); absent under ansel-cli and in tests. */
static dt_dev_history_commit_gui_handler_t _commit_gui_handler = NULL;

void dt_dev_history_set_commit_gui_handler(dt_dev_history_commit_gui_handler_t handler)
{
  _commit_gui_handler = handler;
}

static dt_dev_history_undo_restore_gui_handler_t _undo_restore_gui_handler = NULL;

void dt_dev_history_set_undo_restore_gui_handler(dt_dev_history_undo_restore_gui_handler_t handler)
{
  _undo_restore_gui_handler = handler;
}

typedef struct dt_undo_history_t
{
  GList *before_snapshot, *after_snapshot;
  int before_end, after_end;
  GList *before_iop_order_list, *after_iop_order_list;
  dt_masks_edit_mode_t mask_edit_mode;
  dt_dev_pixelpipe_display_mask_t request_mask_display;
} dt_undo_history_t;

struct _cb_data
{
  dt_iop_module_t *module;
  int multi_priority;
};

/**
 * @brief Undo iterator callback to invalidate module pointers in snapshots.
 *
 * @param user_data Module pointer to invalidate.
 * @param type Undo record type.
 * @param item Undo data payload.
 */
static void _history_invalidate_cb(gpointer user_data, dt_undo_type_t type, dt_undo_data_t item)
{
  dt_iop_module_t *module = (dt_iop_module_t *)user_data;
  dt_undo_history_t *hist = (dt_undo_history_t *)item;
  dt_dev_invalidate_history_module(hist->before_snapshot, module);
  dt_dev_invalidate_history_module(hist->after_snapshot, module);
}

void dt_dev_history_undo_invalidate_module(dt_iop_module_t *module)
{
  if(IS_NULL_PTR(module)) return;
  dt_undo_iterate_internal(dt_undo_get_global(), DT_UNDO_HISTORY, module, &_history_invalidate_cb);
}

/**
 * @brief Free an undo history snapshot structure.
 *
 * @param data Pointer to dt_undo_history_t.
 */
static void _history_undo_data_free(gpointer data)
{
  dt_undo_history_t *hist = (dt_undo_history_t *)data;
  if(IS_NULL_PTR(hist)) return;
  g_list_free_full(hist->before_snapshot, dt_dev_free_history_item);
  hist->before_snapshot = NULL;
  g_list_free_full(hist->after_snapshot, dt_dev_free_history_item);
  hist->after_snapshot = NULL;
  g_list_free_full(hist->before_iop_order_list, dt_free_gpointer);
  hist->before_iop_order_list = NULL;
  g_list_free_full(hist->after_iop_order_list, dt_free_gpointer);
  hist->after_iop_order_list = NULL;
  dt_free(hist);
}

/**
 * @brief Apply an undo/redo history snapshot to a develop context.
 *
 * Restores history list, history_end, and iop_order_list, then re-populates modules.
 *
 * @param user_data Develop context.
 * @param type Undo record type.
 * @param data Undo record payload.
 * @param action Undo/redo action.
 * @param imgs Unused.
 */
/* No REQUIRES: this is a dt_undo_t callback, so its signature is fixed and carries no
 * dt_develop_t to name the lock on -- it reaches the dev through user_data. The lock is
 * taken inside. NO_THREAD_SAFETY_ANALYSIS rather than a contract clang cannot express. */
static void _pop_undo(gpointer user_data, dt_undo_type_t type, dt_undo_data_t data, dt_undo_action_t action, GList **imgs) NO_THREAD_SAFETY_ANALYSIS
{
  if(type != DT_UNDO_HISTORY) return;

  dt_develop_t *dev = (dt_develop_t *)user_data;
  dt_undo_history_t *hist = (dt_undo_history_t *)data;
  if(IS_NULL_PTR(dev) || IS_NULL_PTR(hist)) return;

  GList *snapshot = (action == DT_ACTION_UNDO) ? hist->before_snapshot : hist->after_snapshot;
  const int history_end = (action == DT_ACTION_UNDO) ? hist->before_end : hist->after_end;

  GList *iop_order_list
      = (action == DT_ACTION_UNDO) ? hist->before_iop_order_list : hist->after_iop_order_list;

  GList *history_temp = dt_history_duplicate(snapshot);
  GList *iop_order_temp = dt_ioppr_iop_order_copy_deep(iop_order_list);

  dt_pthread_rwlock_wrlock(&dev->history_mutex);
  dt_dev_history_free_history(dev);
  dev->history = history_temp;
  dt_dev_set_history_end_ext(dev, history_end);
  g_list_free_full(dev->iop_order_list, dt_free_gpointer);
  dev->iop_order_list = iop_order_temp;
  dt_dev_pop_history_items_ext(dev);
  dt_dev_write_history_ext(dev, dev->image_storage.id);
  dt_pthread_rwlock_unlock(&dev->history_mutex);

  // The GUI half: the module widgets and the mask view recorded with this step. Not
  // dt_dev_history_gui_update(), which ends the shape creation session undo and redo keep.
  if(_undo_restore_gui_handler)
    _undo_restore_gui_handler(dev, hist->mask_edit_mode, hist->request_mask_display);
  // TODO: check if we need to rebuild the full pipeline and do it only if needed
  dt_dev_history_pixelpipe_update(dev, TRUE);

  /* Republish the darkroom geometry, like every other path that replays history in bulk:
   * dt_dev_pop_history_items() does it, so does the history-row click in libs/history.c, and
   * so do image load and compress/truncate. This one did not, and undo is the path where it
   * matters most -- undoing a crop changes the processed size, and without this the geometry
   * record (hence natural_scale, the preview dimensions, and everything the pipes plan from)
   * kept describing the pre-undo image until some unrelated later caller happened to refresh
   * it. dt_dev_history_pixelpipe_update() above rebuilds the virtual pipe, so this only folds
   * and publishes.
   *
   * After the history lock is released, never inside it: dt_dev_get_thumbnail_size() resyncs
   * the virtual pipe, which takes history_mutex as reader, and the same-thread reentrancy that
   * makes this survivable is a safety net, not a licence -- the sibling call sites all note the
   * same ordering constraint. */
  if(dev->gui_attached) dt_dev_get_thumbnail_size(dev);

  // Ensure all UI pieces (history treeview, iop order, etc.) resync after undo/redo.
  // Undo callbacks bypass dt_dev_undo_end_record(), so we need to raise the change signal here.
  // The interactive session's panels resync through the changed-handler; the
  // dev == dt_dev_get_global() test is engine knowledge (only the interactive dev has
  // panels), so it stays here rather than in the handler.
  if(dev->gui_attached && dev == dt_dev_get_global())
    dt_history_changed(DT_HISTORY_CHANGE_DEVELOP);
}

void dt_dev_history_undo_start_record(dt_develop_t *dev)
{
  if(IS_NULL_PTR(dev)) return;
  dt_pthread_rwlock_rdlock(&dev->history_mutex);
  dt_dev_history_undo_start_record_locked(dev);
  dt_pthread_rwlock_unlock(&dev->history_mutex);
}

void dt_dev_history_undo_start_record_locked(dt_develop_t *dev) REQUIRES(dev->history_mutex)
{
  if(IS_NULL_PTR(dev)) return;

  if(dev->undo_history_depth == 0)
  {
    g_list_free_full(dev->undo_history_before_snapshot, dt_dev_free_history_item);
    dev->undo_history_before_snapshot = NULL;
    g_list_free_full(dev->undo_history_before_iop_order_list, dt_free_gpointer);
    dev->undo_history_before_iop_order_list = NULL;
    dev->undo_history_before_end = 0;

    dev->undo_history_before_snapshot = dt_history_duplicate(dev->history);
    dev->undo_history_before_end = dt_dev_get_history_end_ext(dev);
    dev->undo_history_before_iop_order_list = dt_ioppr_iop_order_copy_deep(dev->iop_order_list);
  }

  dev->undo_history_depth++;
}

void dt_dev_history_undo_end_record(dt_develop_t *dev)
{
  if(IS_NULL_PTR(dev)) return;
  dt_pthread_rwlock_rdlock(&dev->history_mutex);
  dt_dev_history_undo_end_record_locked(dev);
  dt_pthread_rwlock_unlock(&dev->history_mutex);
}

void dt_dev_history_undo_end_record_locked(dt_develop_t *dev) REQUIRES(dev->history_mutex)
{
  if(IS_NULL_PTR(dev) || dev->undo_history_depth <= 0) return;

  dev->undo_history_depth--;
  if(dev->undo_history_depth != 0) return;

  if(IS_NULL_PTR(dev->undo_history_before_snapshot)) return;

  dt_undo_history_t *hist = malloc(sizeof(dt_undo_history_t));
  hist->before_snapshot = dev->undo_history_before_snapshot;
  hist->before_end = dev->undo_history_before_end;
  hist->before_iop_order_list = dev->undo_history_before_iop_order_list;
  dev->undo_history_before_snapshot = NULL;
  dev->undo_history_before_end = 0;
  dev->undo_history_before_iop_order_list = NULL;

  hist->after_snapshot = dt_history_duplicate(dev->history);
  hist->after_end = dt_dev_get_history_end_ext(dev);
  hist->after_iop_order_list = dt_ioppr_iop_order_copy_deep(dev->iop_order_list);

  if(dev->gui_module)
  {
    hist->mask_edit_mode = dt_masks_get_edit_mode(dev->gui_module);
    hist->request_mask_display = dev->gui_module->request_mask_display;
  }
  else
  {
    hist->mask_edit_mode = DT_MASKS_EDIT_OFF;
    hist->request_mask_display = DT_DEV_PIXELPIPE_DISPLAY_NONE;
  }

  dt_undo_record(dt_undo_get_global(), dev, DT_UNDO_HISTORY, (dt_undo_data_t)hist, _pop_undo, _history_undo_data_free);
}


/**
 * @brief Remove history items past history_end when allowed.
 *
 * Filters out obsolete entries while preserving mandatory modules.
 *
 * @param dev Develop context.
 */
static void _remove_history_leaks(dt_develop_t *dev) REQUIRES(dev->history_mutex)
{
  GList *history = g_list_nth(dev->history, dt_dev_get_history_end_ext(dev));
  while(history)
  {
    // We need to use a while because we are going to dynamically remove entries at the end
    // of the list, so we can't know the number of iterations
    dt_dev_history_item_t *hist = (dt_dev_history_item_t *)(history->data);
    if(IS_NULL_PTR(hist) || IS_NULL_PTR(hist->module))
    {
      dt_print(DT_DEBUG_HISTORY,
               "[dt_dev_add_history_item_ext] archival history item %s at %i is past history limit (%i) and will be kept\n",
               hist ? hist->op_name : "(null)", g_list_index(dev->history, hist), dt_dev_get_history_end_ext(dev) - 1);
      history = g_list_next(history);
      continue;
    }

    dt_print(DT_DEBUG_HISTORY, "[dt_dev_add_history_item_ext] history item %s at %i is past history limit (%i)\n",
             hist->module->op, g_list_index(dev->history, hist), dt_dev_get_history_end_ext(dev) - 1);

    // In case user wants to insert new history items before auto-enabled or mandatory modules,
    // we forbid it, unless we already have at least one lower history entry.

    // Check if an earlier instance of mandatory module exists
    gboolean earlier_entry = FALSE;
    if((hist->module->hide_enable_button || hist->module->default_enabled))
    {
      for(GList *prior_history = g_list_previous(history); prior_history;
          prior_history = g_list_previous(prior_history))
      {
        dt_dev_history_item_t *prior_hist = (dt_dev_history_item_t *)(prior_history->data);
        if(!prior_hist || !prior_hist->module) continue;
        if(prior_hist->module->so == hist->module->so)
        {
          earlier_entry = TRUE;
          break;
        }
      }
    }

    // In case we delete the current link, we need to update the incrementer now
    // to not loose the reference
    GList *link = history;
    history = g_list_next(history);

    // Finally: attempt removing the obsoleted entry
    if((!hist->module->hide_enable_button && !hist->module->default_enabled)
        || earlier_entry)
    {
      dt_print(DT_DEBUG_HISTORY, "[dt_dev_add_history_item_ext] removing obsoleted history item: %s at %i\n", hist->module->op, g_list_index(dev->history, hist));
      if(dt_supervisor_active())
        dt_supervisor_history(DT_SV_DELETE, hist->hash, hist->module->op, hist->module->multi_priority,
                              hist->module->multi_name, hist->module->iop_order,
                              g_list_index(dev->history, hist), dev->image_storage.id, hist->enabled,
                              hist->module, hist->params, hist->blend_params, hist->forms);
      dt_dev_free_history_item(hist);
      dev->history = g_list_delete_link(dev->history, link);
    }
    else
    {
      dt_print(DT_DEBUG_HISTORY, "[dt_dev_add_history_item_ext] obsoleted history item will be kept: %s at %i\n", hist->module->op, g_list_index(dev->history, hist));
    }
  }
}

gboolean dt_dev_add_history_item_ext(dt_develop_t *dev, struct dt_iop_module_t *module, gboolean enable,
                                     gboolean force_new_item) REQUIRES(dev->history_mutex)
{
  // If this history item is the first for this module,
  // we need to notify the pipeline that its topology may change (aka insert a new node).
  // Since changing topology is expensive, we want to do it only when needed.
  gboolean add_new_pipe_node = FALSE;

  if(IS_NULL_PTR(module))
  {
    // module = NULL means a mask was changed from the mask manager and that's where this function is called.
    // Find it now, even though it is not enabled and won't be.
    module = dt_masks_get_mask_manager(dev);
    if(!IS_NULL_PTR(module))
    {
      // Mask manager is an IOP that never processes pixel aka it's an ugly hack to record mask history
      force_new_item = FALSE;
      enable = FALSE;
    }
    else
    {
      return add_new_pipe_node;
    }
  }

  // look for leaks on top of history
  _remove_history_leaks(dev);

  // Enabled as it will be recorded, which is what the topology test below compares against.
  if(enable) module->enabled = TRUE;

  // Check if the current module to append to history is actually the same as the last one in history,
  GList *last = g_list_last(dev->history);
  gboolean new_is_old = FALSE;
  if(last && last->data && !force_new_item)
  {
    dt_dev_history_item_t *last_item = (dt_dev_history_item_t *)last->data;
    dt_iop_module_t *last_module = last_item->module;
    new_is_old = dt_iop_check_modules_equal(module, last_module);
  }

  // The set of active pipe nodes changes when this is the module's first history entry, or when
  // its last one is enabled differently -- whether the top item is rewritten in place (the module
  // toggled again right after its last edit) or a new item is appended.
  const dt_dev_history_item_t *previous_item =
    dt_dev_history_get_last_item_by_module(dev->history, module, g_list_length(dev->history));
  add_new_pipe_node = IS_NULL_PTR(previous_item) || (previous_item->enabled != module->enabled);

  dt_dev_history_item_t *hist;
  const gboolean is_new_item = force_new_item || !new_is_old;
  if(is_new_item)
  {
    // Create a new history entry
    hist = dt_dev_history_item_create();
    dev->history = g_list_append(dev->history, hist);
    hist->num = g_list_index(dev->history, hist);
    dt_print(DT_DEBUG_HISTORY, "[dt_dev_add_history_item_ext] new history entry added for %s at position %i\n",
            module->name(), hist->num);
  }
  else
  {
    // Reuse previous history entry. Copy-on-write: a slow reader (pipe resync snapshot, DB
    // write job snapshot) may still be holding a reference to this exact item -- clone before
    // mutating if so, never mutate a shared item in place.
    hist = dt_dev_history_cow_touch(dev, (dt_dev_history_item_t *)last->data);

    dt_print(DT_DEBUG_HISTORY, "[dt_dev_add_history_item_ext] history entry reused for %s at position %i\n",
             module->name(), hist->num);
  }

  // Include masks if module supports blending and masks are in use, or if it's the mask manager.
  gboolean include_masks = dt_iop_module_needs_mask_history(module);

  // That predicate requires the matching mask_mode bit (e.g. DEVELOP_MASK_SHAPE) to be set,
  // which is a *masking policy* decision — but whether the forms must be recorded is a *state
  // integrity* decision: as soon as blend params reference an existing, non-empty group, the
  // forms are part of this module's state. Skipping the snapshot here makes the history item
  // hash blind to mask edits (stale pipe cache, issue #1060 family) and loses the mask on
  // undo/redo (dt_dev_pop_history_items_ext() rebuilds dev->forms from the last item that
  // carries one).
  if(!include_masks && !IS_NULL_PTR(module->blend_params) && module->blend_params->mask_id != 0)
  {
    dt_masks_form_t *linked_group = dt_masks_get_from_id(dev, module->blend_params->mask_id);
    include_masks = !IS_NULL_PTR(linked_group) && !IS_NULL_PTR(linked_group->points);
  }

  GList *forms_snapshot = NULL;
  if(include_masks)
  {
    dt_print(DT_DEBUG_HISTORY, "[dt_dev_add_history_item_ext] committing masks for module %s at history position %i\n", module->name(), hist->num);
    // FIXME: this copies ALL drawn masks AND masks groups used by all modules to any module history using masks.
    // Kudos to the idiots who thought it would be reasonable. Expect database bloating and perf penalty.
    // The forms recorded here become the ones a later mask event compares with: hashed now, and
    // forms_changed cleared by the snapshot. Left at the forms of an older commit, the hash makes
    // the next mask event that commits only on a change (the darkroom's throttled mask commit,
    // which a mere hover queues) read this edit as one still to record: it adds a history item and
    // an undo step that change nothing.
    dt_dev_masks_update_hash(dev);
    forms_snapshot = dt_masks_snapshot_current_forms(dev, TRUE);
  }
  // else forms_snapshot stays NULL

  // Capture the previous parameter hash: an in-place reuse rewrites it below,
  // which the supervisor must see as a rekey (delete old hash + add new hash).
  const uint64_t old_param_hash = hist->hash;

  // Fill history item and recompute hash (also applies params/blend_params to module to keep hash consistent).
  dt_dev_history_item_update_from_params(dev, hist, module, module->enabled, module->params, module->params_size,
                                         module->blend_params, forms_snapshot);

  if(include_masks && hist->forms)
    dt_print(DT_DEBUG_HISTORY, "[dt_dev_add_history_item_ext] masks committed for module %s at history position %i\n", module->name(), hist->num);
  else if(include_masks)
    dt_print(DT_DEBUG_HISTORY, "[dt_dev_add_history_item_ext] masks NOT committed for module %s at history position %i\n", module->name(), hist->num);

  // It is assumed that the last-added history entry is always on top
  // so its cursor index is always equal to the number of elements,
  // keeping in mind that history_end = 0 is the raw image, aka not a dev->history GList entry.
  // So dev->history_end = index of last history entry + 1 = length of history
  dt_dev_set_history_end_ext(dev, g_list_length(dev->history));

  if(dt_supervisor_active())
  {
    if(is_new_item)
      dt_supervisor_history(DT_SV_CREATE, hist->hash, module->op, module->multi_priority,
                            module->multi_name, module->iop_order, hist->num, dev->image_storage.id,
                            hist->enabled, module, hist->params, hist->blend_params, hist->forms);
    else if(old_param_hash != hist->hash)
    {
      // in-place overwrite changed the hash: delete old key, add new key, then
      // refresh the new entry's current state (enabled/index may have changed).
      dt_supervisor_rekey(old_param_hash, hist->hash);
      dt_supervisor_history(DT_SV_UPDATE, hist->hash, module->op, module->multi_priority,
                            module->multi_name, module->iop_order, hist->num, dev->image_storage.id,
                            hist->enabled, module, hist->params, hist->blend_params, hist->forms);
    }
    else
      dt_supervisor_history(DT_SV_UPDATE, hist->hash, module->op, module->multi_priority,
                            module->multi_name, module->iop_order, hist->num, dev->image_storage.id,
                            hist->enabled, module, hist->params, hist->blend_params, hist->forms);
  }

  return add_new_pipe_node;
}

uint64_t dt_dev_history_compute_hash(dt_develop_t *dev) REQUIRES_SHARED(dev->history_mutex)
{
  uint64_t hash = 5381;
  for(GList *hist = g_list_nth(dev->history, dt_dev_get_history_end_ext(dev) - 1);
      hist;
      hist = g_list_previous(hist))
  {
    dt_dev_history_item_t *item = (dt_dev_history_item_t *)hist->data;
    hash = dt_hash(hash, (const char *)&item->hash, sizeof(uint64_t));
  }
  dt_print(DT_DEBUG_HISTORY, "[dt_dev_history_get_hash] history hash: %" PRIu64 ", history end: %i, items %i\n", hash, dt_dev_get_history_end_ext(dev), g_list_length(dev->history));
  return hash;
}


/* The pending-commit throttle queue lives in dev_history_gui.c: it exists to coalesce
 * slider-drag input on the GTK main loop, and its headless timeout is zero -- the
 * engine entry it drains into is dt_dev_history_commit_item_now() below. */

/* Whether the forms are those the history last recorded: an edit of them must abort the run in
 * flight, since dt_dev_pixelpipe_process() reads the forms afresh at its entry while the pieces
 * were keyed at the resync before it. The history records them in the last item that carries a
 * snapshot. Comparing pointers is exact: a recorded form is shared by that snapshot, so
 * dt_masks_cow_touch() clones it before any edit, and a form created since is a pointer the
 * snapshot does not hold. */
static gboolean _forms_unchanged(dt_develop_t *dev) REQUIRES_SHARED(dev->history_mutex)
{
  // the last snapshot of the forms below the history end
  GList *recorded_forms = NULL;
  const int history_end = dt_dev_get_history_end_ext(dev);
  int position = 0;
  for(GList *item = dev->history; item && position < history_end; item = g_list_next(item), position++)
  {
    const dt_dev_history_item_t *hist = (const dt_dev_history_item_t *)item->data;
    if(!IS_NULL_PTR(hist->forms)) recorded_forms = hist->forms;
  }

  // the same forms, in the same order
  dt_pthread_rwlock_rdlock(&dev->masks_mutex);
  GList *current_forms = dev->forms;
  while(current_forms && recorded_forms && current_forms->data == recorded_forms->data)
  {
    current_forms = g_list_next(current_forms);
    recorded_forms = g_list_next(recorded_forms);
  }
  const gboolean unchanged = IS_NULL_PTR(current_forms) && IS_NULL_PTR(recorded_forms);
  dt_pthread_rwlock_unlock(&dev->masks_mutex);
  return unchanged;
}

gboolean dt_dev_history_can_defer_commit(dt_develop_t *dev, dt_iop_module_t *module)
{
  if(!dev->gui_attached || module != dev->gui_module || !module->enabled
     || (module->operation_tags() & IOP_TAG_DISTORT) || dt_iop_module_has_raster_mask(module))
    return FALSE;

  dt_pthread_rwlock_rdlock(&dev->history_mutex);
  const dt_dev_history_item_t *hist
      = dt_dev_history_get_last_item_by_module(dev->history, module, dt_dev_get_history_end_ext(dev));
  const gboolean deferrable = !IS_NULL_PTR(hist) && hist->enabled && _forms_unchanged(dev);
  dt_pthread_rwlock_unlock(&dev->history_mutex);
  return deferrable;
}

void dt_dev_history_commit_item_now(dt_develop_t *dev, dt_iop_module_t *module, gboolean enable,
                                    gboolean switched)
{
  gboolean add_new_pipe_node = FALSE;

  dt_dev_undo_start_record(dev);
  // Measures time actually spent blocked waiting for the lock (e.g. behind the
  // background dt_dev_write_history() job holding it as reader) -- not time spent
  // doing work while holding it. Threshold avoids logging the common sub-ms case.
  const double _wrlock_wait_start = dt_get_wtime();
  dt_pthread_rwlock_wrlock(&dev->history_mutex);
  const double _wrlock_wait_ms = (dt_get_wtime() - _wrlock_wait_start) * 1000.0;
  if(_wrlock_wait_ms > 1.0)
    dt_print(DT_DEBUG_HISTORY,
             "[dt_dev_add_history_item_real] tid %lu (GUI thread) blocked %.2f ms acquiring history_mutex\n",
             (unsigned long)pthread_self(), _wrlock_wait_ms);

  const gboolean forms_unchanged = _forms_unchanged(dev);
  add_new_pipe_node = dt_dev_add_history_item_ext(dev, module, enable, FALSE);
  dt_pthread_rwlock_unlock(&dev->history_mutex);
  dt_dev_undo_end_record(dev);

  // Run the delayed post-commit actions if implemented
  if(!IS_NULL_PTR(module) && !IS_NULL_PTR(module->post_history_commit)) module->post_history_commit(module);

  // Republish any dev->proxy state this module derives from its params (e.g. temperature's WB
  // coeffs) on the main thread, before the pipeline recompute below. This covers user edits and
  // resets; pipelines only read dev->proxy. (Bulk history loads go through pop_history_items_ext.)
  if(!IS_NULL_PTR(module) && !IS_NULL_PTR(module->commit_proxy)) module->commit_proxy(module);

  // Figure out if the current history item includes masks/forms.
  // Read under the lock: the write lock was released above, so the background
  // dt_dev_write_history() job can be walking (and dropping references on) this very list.
  // Held only for the two list walks -- the image-cache update below stays outside it, so
  // the history_mutex -> image_cache order used by the write job is not introduced here.
  gboolean has_forms = FALSE;
  uint64_t history_hash = DT_PIXELPIPE_CACHE_HASH_INVALID;
  dt_pthread_rwlock_rdlock(&dev->history_mutex);
  GList *last_history = g_list_nth(dev->history, dt_dev_get_history_end_ext(dev) - 1);
  if(last_history)
  {
    dt_dev_history_item_t *hist = (dt_dev_history_item_t *)last_history->data;
    has_forms = (!IS_NULL_PTR(hist->forms));
  }

  // We don't update history hash in dt_dev_add_history_item_ext
  // because it can be called within loops, so that can be expensive.
  history_hash = dt_dev_history_compute_hash(dev);
  dt_pthread_rwlock_unlock(&dev->history_mutex);

  dt_dev_set_history_hash(dev, history_hash);
  if(dev->image_storage.id > 0)
  {
    dt_image_t *cache_img = dt_image_cache_get(dev->image_storage.id, 'w');
    if(cache_img)
    {
      cache_img->history_hash = dt_dev_get_history_hash(dev);
      dt_image_cache_write_release(cache_img, DT_IMAGE_CACHE_RELAXED);
    }
  }

  // Recompute pipeline last.
  // A module switched on or off is the change the user is likely to take back, and so is an edit
  // the caller marks as switched: the outputs it replaces are kept for that
  // (dt_dev_pixelpipe_t.keep_outputs).
  if(add_new_pipe_node || switched)
  {
    dt_dev_pixelpipe_or_changed(dev->preview_pipe, DT_DEV_PIPE_SWITCHED);
    dt_dev_pixelpipe_or_changed(dev->pipe, DT_DEV_PIPE_SWITCHED);
  }

  const gboolean has_raster = module && dt_iop_module_has_raster_mask(module);

  // A module's params and nothing else, which each step of a slider drag commits several times a
  // second: the flags of the two branches below, without the killswitch _change_pipe() raises with
  // them. The runs in flight finish and are shown, and the next ones render the change; killed at
  // each step, no run would finish before the drag ends. A run that goes on is safe: it commits
  // each module from its history snapshot and keys each piece from the params it committed
  // (dt_iop_commit_params()). Every other commit aborts the runs in flight. Without a GUI there is
  // no run to keep, and the branches below return at once.
  const gboolean params_only = dev->gui_attached && !IS_NULL_PTR(module) && !add_new_pipe_node
                               && !switched && forms_unchanged && !has_raster;
  if(params_only)
  {
    const dt_dev_pixelpipe_change_t flag = has_forms ? DT_DEV_PIPE_SYNCH : DT_DEV_PIPE_TOP_CHANGED;
    dt_dev_pixelpipe_or_changed(dev->preview_pipe, flag);
    dt_dev_pixelpipe_or_changed(dev->pipe, flag);
    dt_geometry_chain_rebuild(dev);
  }
  else if(!IS_NULL_PTR(module) && !(has_forms || has_raster) && !add_new_pipe_node)
  {
    // If we have a module and it doesn't use drawn or raster masks,
    // we only need to resync the top-most history item with pipeline
    dt_dev_pixelpipe_update_history_all(dev);
  }
  else
  {
    // We either don't have a module, meaning we have the mask manager, or
    // we have a module and it uses masks (drawn or raster), or the current
    // history commit changes the pipeline topology. The latter happens for
    // example when enabling/disabling a module or when a module gets its first
    // history entry. In all these cases, updating only the top-most synced
    // history tail is insufficient because the set of active pipe nodes itself
    // may differ from the previous run.
    // Because masks can affect several modules anywhere, not necessarily sequentially,
    // we need a full resync of all pipeline with history.
    // Note that the blendop params (thus their hash) references the raster mask provider
    // in its consumer, and the consumer in its provider. So updating the whole pipe
    // resyncs the cumulative hashes too, and triggers a new recompute from the provider on update.
    dt_dev_pixelpipe_resync_history_all(dev);
  }

  dt_dev_masks_list_update(dev);

  // The post-commit presentation work -- refreshing the viewport size when the module
  // changes ROI geometry, and syncing the enable toggle a param edit may have flipped --
  // is the GUI half's (dev_history_gui.c), reached through the handler.
  if(dev->gui_attached && !IS_NULL_PTR(module) && _commit_gui_handler)
    _commit_gui_handler(dev, module);
  
  // Save history straight away. Regular GUI edits are the only place where
  // we accept an asynchronous write because `dev` is the long-lived darkroom
  // context and there is no immediate DB read on the same control path.
  dt_dev_write_history(dev, TRUE);
}

dt_dev_history_item_t *dt_dev_history_item_create(void)
{
  dt_dev_history_item_t *item = (dt_dev_history_item_t *)calloc(1, sizeof(dt_dev_history_item_t));
  if(IS_NULL_PTR(item)) return NULL;
  dt_atomic_set_int(&item->refcount, 1);
  return item;
}

void dt_dev_free_history_item(gpointer data)
{
  dt_dev_history_item_t *item = (dt_dev_history_item_t *)data;
  if(IS_NULL_PTR(item)) return; // nothing to free

  // Despite the name (kept so every existing g_list_free_full/GDestroyNotify call site gets
  // refcount-safety for free), this is now dev_history's unref: dev->history and a form cloned
  // by dt_dev_history_cow_touch each hold their own reference. Only the last one out actually
  // frees the buffers.
  if(dt_atomic_sub_int(&item->refcount, 1) != 1) return;

  dt_free(item->params);
  dt_free(item->blend_params);
  g_list_free_full(item->forms, (void (*)(void *))dt_masks_form_unref);
  item->forms = NULL;
  dt_free(item);
}

dt_dev_history_item_t *dt_dev_history_item_ref(dt_dev_history_item_t *item)
{
  if(IS_NULL_PTR(item)) return NULL;
  dt_atomic_add_int(&item->refcount, 1);
  return item;
}

// Same per-field duplication as dt_history_duplicate(), factored out for cow-touch's
// single-item clone: fresh struct, own params/blend_params buffers, forms shared by reference
// (already refcounted, cloned on write by dt_masks_cow_touch -- not on this snapshot).
static dt_dev_history_item_t *_dt_dev_history_item_duplicate_one(const dt_dev_history_item_t *old)
{
  dt_dev_history_item_t *new_item = (dt_dev_history_item_t *)malloc(sizeof(dt_dev_history_item_t));
  memcpy(new_item, old, sizeof(dt_dev_history_item_t));
  dt_atomic_set_int(&new_item->refcount, 1); // fresh object: reset, don't inherit old's refcount

  new_item->params = NULL;
  if(old->params && old->params_size > 0)
  {
    new_item->params = malloc(old->params_size);
    memcpy(new_item->params, old->params, old->params_size);
  }

  new_item->blend_params = NULL;
  if(old->blend_params && old->blendop_params_size > 0)
  {
    new_item->blend_params = malloc(old->blendop_params_size);
    memcpy(new_item->blend_params, old->blend_params, old->blendop_params_size);
  }

  new_item->forms = NULL;
  if(old->forms)
  {
    new_item->forms = g_list_copy(old->forms);
    for(GList *form_node = new_item->forms; form_node; form_node = g_list_next(form_node))
      dt_masks_form_ref((dt_masks_form_t *)form_node->data);
  }

  return new_item;
}

dt_dev_history_item_t *dt_dev_history_cow_touch(dt_develop_t *dev, dt_dev_history_item_t *hist)
{
  if(IS_NULL_PTR(dev) || IS_NULL_PTR(hist)) return hist;
  if(dt_atomic_get_int(&hist->refcount) <= 1) return hist;

  // dt_pthread_rwlock_wrlock is same-thread-recursive (dtpthread.h), so this is safe whether
  // or not the caller already holds history_mutex as writer (dt_dev_add_history_item_real
  // does; other callers of dt_dev_add_history_item_ext may not).
  dt_pthread_rwlock_wrlock(&dev->history_mutex);

  GList *node = g_list_find(dev->history, hist);
  if(IS_NULL_PTR(node))
  {
    // Not (yet) a member of dev->history: nothing to splice.
    dt_pthread_rwlock_unlock(&dev->history_mutex);
    return hist;
  }

  dt_dev_history_item_t *clone = _dt_dev_history_item_duplicate_one(hist);
  node->data = clone;

  // Each pipe's own last-synced-item marker (used by the synch_top path to bound the resync
  // range) may name the item being cloned; re-point it at the clone so an in-place top-entry
  // rewrite keeps its bounded resync instead of degrading to a full one.
  //
  // The pipe HOLDS A REFERENCE on that marker and the resync writes it OUTSIDE history_mutex
  // (it runs against a snapshot), so this is a genuine cross-thread exchange, not a
  // compare-and-assign under a shared lock. The atomic exchange keeps the refcount honest in
  // every interleaving: this side takes a reference on the clone before publishing it, and
  // releases exactly the reference it displaced. If the worker publishes its own item between
  // the compare and the exchange, the slot ends up naming the clone, the worker's item is
  // released here, and the worst case is one full resync next frame -- never a leak or a
  // double release.
  dt_dev_pixelpipe_t *const pipes[] = { dev->pipe, dev->preview_pipe };
  for(size_t i = 0; i < G_N_ELEMENTS(pipes); i++)
  {
    if(IS_NULL_PTR(pipes[i])) continue;
    if(dt_atomic_get_ptr(&pipes[i]->last_history_item) != hist) continue;
    dt_dev_history_item_ref(clone);
    dt_dev_history_item_t *displaced
        = (dt_dev_history_item_t *)dt_atomic_exch_ptr(&pipes[i]->last_history_item, clone);
    dt_dev_free_history_item(displaced);
  }

  dt_pthread_rwlock_unlock(&dev->history_mutex);

  dt_dev_free_history_item(hist); // releases dev->history's old reference (unref semantics)

  return clone;
}

void dt_dev_history_snapshot_take(dt_develop_t *dev, dt_dev_history_snapshot_t *snapshot)
    REQUIRES_SHARED(dev->history_mutex)
{
  if(IS_NULL_PTR(snapshot)) return;
  snapshot->items = NULL;
  snapshot->history_end = 0;
  snapshot->history_hash = DT_PIXELPIPE_CACHE_HASH_INVALID;
  if(IS_NULL_PTR(dev)) return;

  // One reference per element, taken while the list cannot change under us. The copy is of
  // the list cells only: the items are shared, and the writer's copy-on-write gate is what
  // keeps them immutable for as long as this snapshot holds them.
  snapshot->items = g_list_copy(dev->history);
  for(GList *node = snapshot->items; node; node = g_list_next(node))
    dt_dev_history_item_ref((dt_dev_history_item_t *)node->data);

  snapshot->history_end = dt_dev_get_history_end_ext(dev);
  snapshot->history_hash = dt_dev_get_history_hash(dev);
}

void dt_dev_history_snapshot_release(dt_dev_history_snapshot_t *snapshot)
{
  if(IS_NULL_PTR(snapshot)) return;
  g_list_free_full(snapshot->items, dt_dev_free_history_item);
  snapshot->items = NULL;
  snapshot->history_end = 0;
  snapshot->history_hash = DT_PIXELPIPE_CACHE_HASH_INVALID;
}

void dt_dev_history_free_history(dt_develop_t *dev) REQUIRES(dev->history_mutex)
{
  if(IS_NULL_PTR(dev->history)) return;
  // Canonical history is being cleared (image unload, compress rebuild, ...):
  // mark every item deleted in the supervisor before freeing the structs.
  if(dt_supervisor_active())
    for(GList *l = dev->history; l; l = g_list_next(l))
    {
      const dt_dev_history_item_t *h = (const dt_dev_history_item_t *)l->data;
      if(h && h->module)
        dt_supervisor_history(DT_SV_DELETE, h->hash, h->module->op, h->module->multi_priority,
                              h->module->multi_name, h->module->iop_order, h->num,
                              dev->image_storage.id, h->enabled, h->module, h->params, h->blend_params, h->forms);
    }
  g_list_free_full(g_steal_pointer(&dev->history), dt_dev_free_history_item);
  dev->history = NULL;
}

gboolean dt_dev_reload_history_items(dt_develop_t *dev, const int32_t imgid)
{
  // Recreate the whole history from scratch.
  // Backend only: GUI updates and pixelpipe rebuilds need to be triggered by callers.
  if(dt_gui_get_global() && dev->gui_attached) dt_gui_freeze_begin();
  dt_pthread_rwlock_wrlock(&dev->history_mutex);
  const gboolean first_run = dt_dev_read_history_ext(dev, imgid);
  dt_dev_pop_history_items_ext(dev);
  dt_pthread_rwlock_unlock(&dev->history_mutex);
  if(dt_gui_get_global() && dev->gui_attached) dt_gui_freeze_end();
  return first_run;
}


/**
 * @brief Reset every module to its (already-computed) default params before history is overlaid.
 *
 * reload_defaults() is NOT called here: per-image defaults are computed once, at history init
 * (dt_dev_init_default_history) and at module instance creation. Re-running it on every pop was the
 * source of subtle bugs -- it touched GUI state on half-built widgets, and it re-derived
 * cross-module defaults (e.g. channelmixerrgb's WB-derived illuminant) against a proxy that the
 * pipeline had populated, so a fresh history no longer matched a manual reset. Here we only apply
 * the existing default_params (cheap, no recompute), so modules absent from history fall back to
 * their defaults; modules present in history are overwritten by _history_to_module() right after.
 *
 * @param dev Develop context.
 */
static inline void _dt_dev_modules_reload_defaults(dt_develop_t *dev)
{
  for(GList *modules = g_list_first(dev->iop); modules; modules = g_list_next(modules))
  {
    dt_iop_module_t *module = (dt_iop_module_t *)(modules->data);
    dt_iop_load_default_params(module);

    // Reset the enabled state to the module default too. Neither dt_iop_load_default_params()
    // nor dt_iop_reload_defaults() touch it, so without this a module keeps whatever enabled
    // state the previous history point left it in. The history overlay below (_history_to_module)
    // only re-enables modules that have an entry within the current slice; a module whose only
    // history entry lies *after* history_end would otherwise stay stale-enabled while parked at
    // INT_MAX, becoming an enabled ghost node after gamma that the pixelpipe format pass disables
    // for "unexpected input buffer format" (issue #961). This restores the reset that was dropped
    // when the reload path was refactored (commit 892dad90a9).
    module->enabled = module->default_enabled;

    if(module->multi_priority == 0)
      module->iop_order = dt_ioppr_get_iop_order(dev->iop_order_list, module->op, module->multi_priority);
    else
      module->iop_order = INT_MAX;

    // Last chance & desperate attempt at enabling/disabling critical modules
    // when history is garbled - This might prevent segfaults on invalid data
    if(module->force_enable)
      module->enabled = (module->force_enable(module, module->enabled) != 0);

    // make sure that always-on modules are always on. duh.
    if(module->default_enabled == 1 && module->hide_enable_button == 1)
      module->enabled = TRUE;

    dt_iop_compute_module_hash(module, dev->forms);
  }
}

// Dump the content of an history entry into its associated module params, blendops, etc.
/**
 * @brief Apply a history item to a module instance.
 *
 * Copies params/blend params, updates enabled state, and recomputes hashes.
 *
 * @param hist History item.
 * @param module Module instance.
 */
static inline void _history_to_module(const dt_dev_history_item_t *const hist, dt_iop_module_t *module,
                                      GList *current_forms)
{
  module->enabled = (hist->enabled != 0);

  // Update IOP order stuff, that applies to all modules regardless of their internals
  module->iop_order = hist->iop_order;
  dt_iop_update_multi_priority(module, hist->multi_priority);

  // Copy instance name
  g_strlcpy(module->multi_name, hist->multi_name, sizeof(module->multi_name));

  // Copy params from history entry to module internals
  memcpy(module->params, hist->params, module->params_size);
  dt_iop_commit_blend_params(module, hist->blend_params);

  // Get the module hash. An item without its own forms snapshot must be hashed against the
  // snapshot accumulated up to its position in the replay (current_forms) — NOT against the
  // live dev->forms of the state being left: dt_iop_compute_blendop_hash()'s NULL fallback
  // reads the live list, and during replay that list is only replaced with the target
  // snapshot after this loop, so the restored hash would be tied to the wrong mask content.
  dt_iop_compute_module_hash(module, !IS_NULL_PTR(hist->forms) ? hist->forms : current_forms);
}


void dt_dev_pop_history_items_ext(dt_develop_t *dev) REQUIRES_SHARED(dev->history_mutex)
{
  dt_print(DT_DEBUG_HISTORY, "[dt_dev_pop_history_items_ext] loading history entries into modules...\n");

  // Ensure `dev->image_storage` is up-to-date before modules reload their defaults.
  // This avoids using incomplete RAW metadata (WB coeffs, matrices) on newly-inited images.
  dt_dev_ensure_image_storage(dev, dev->image_storage.id);

  // Reset every module to its default params first; the history overlay below then overwrites the
  // ones that have entries. Per-image defaults were already computed at history init / instance
  // creation, so we do NOT recompute them here (no reload_defaults: GUI-unsafe, and it re-derived
  // cross-module defaults against a pipeline-populated proxy). See _dt_dev_modules_reload_defaults.
  _dt_dev_modules_reload_defaults(dev);

  const int history_end = dt_dev_get_history_end_ext(dev);

  // go through history up to history_end and set modules params
  GList *history = g_list_first(dev->history);
  GList *forms = NULL;
  for(int i = 0; i < history_end && history; i++)
  {
    dt_dev_history_item_t *hist = (dt_dev_history_item_t *)(history->data);
    dt_iop_module_t *module = hist->module;

    // Update the reference to the form snapshot that doesn't belong
    // conceptually to history items. Advance it before applying the item so the
    // item's hash is computed against the masks state at its own position.
    if(hist->forms) forms = hist->forms;

    if(module) _history_to_module(hist, module, forms);

    history = g_list_next(history);
  }

  // Nuke dev->forms and replace it with the last hist->forms in history.
  dt_masks_replace_current_forms(dev, forms);

  // History (metadata + presets) is now fully applied to module params. Let modules publish any
  // dev->proxy state derived from their EFFECTIVE params (e.g. temperature's WB coeffs, consumed by
  // channelmixerrgb) on this main/history thread, BEFORE the pipeline resync below runs. dev->proxy
  // is a GUI/main-thread inter-module channel (pipelines must not touch it); this is the single
  // main-thread publish point for bulk history loads.
  for(GList *modules = g_list_first(dev->iop); modules; modules = g_list_next(modules))
  {
    dt_iop_module_t *module = (dt_iop_module_t *)(modules->data);
    if(module->commit_proxy) module->commit_proxy(module);
  }

  dt_ioppr_resync_pipeline(dev, 0, "dt_dev_pop_history_items_ext end", TRUE);

  // Reloading defaults might have changed the global history hash
  dt_dev_set_history_hash(dev, dt_dev_history_compute_hash(dev));

  // Update darkroom sizes in case clipping & distortion changed.
  // This is now handled by the wrapper after releasing the history lock.
}

void dt_dev_pop_history_items(dt_develop_t *dev)
{
  if(dt_gui_get_global() && dev->gui_attached) dt_gui_freeze_begin();
  dt_pthread_rwlock_wrlock(&dev->history_mutex);
  dt_dev_pop_history_items_ext(dev);
  dt_pthread_rwlock_unlock(&dev->history_mutex);
  // Update darkroom sizes after releasing the history lock to avoid deadlocks.
  if(dev->gui_attached) dt_dev_get_thumbnail_size(dev);
  if(dt_gui_get_global() && dev->gui_attached) dt_gui_freeze_end();
}

/* dt_dev_history_gui_update() lives in dev_history_gui.c: it ends a shape creation session,
 * attaches missing GTK expanders and refreshes every module widget after a backend history
 * reload. */

void dt_dev_history_pixelpipe_update(dt_develop_t *dev, gboolean rebuild)
{
  if(!dev->gui_attached) return;

  // Every caller replaces the history wholesale -- undo, redo, a jump in the history list -- and
  // going back is the likely next step: keep the outputs this replaces.
  dt_dev_pixelpipe_or_changed(dev->preview_pipe, DT_DEV_PIPE_SWITCHED);
  dt_dev_pixelpipe_or_changed(dev->pipe, DT_DEV_PIPE_SWITCHED);

  if(rebuild)
    dt_dev_pixelpipe_rebuild_all(dev);
  else
    dt_dev_pixelpipe_resync_history_all(dev);
}

gboolean dt_dev_history_is_image_in_dev(GList *imgs)
{
  dt_develop_t *const dev = dt_dev_get_global();
  return !IS_NULL_PTR(dev) && g_list_find(imgs, GINT_TO_POINTER(dev->image_storage.id));
}

void dt_apply_dev_history_update(dt_develop_t *dev)
{
  if(IS_NULL_PTR(dev)) return;

  dt_dev_reload_history_items(dev, dev->image_storage.id);
  dt_dev_history_gui_update(dev);
  // Re-derive dev->roi.processed_{width,height} (and the natural scale) from the new
  // history, through the geometry service's size fold. Without this, a history change that alters the
  // final image geometry (e.g. removing a crop/ashift step) still renders at the old,
  // stale ROI -- same fix as _history_apply_history_end() in libs/history.c.
  if(dev->gui_attached) dt_dev_get_thumbnail_size(dev);
  dt_dev_history_pixelpipe_update(dev, TRUE);
  dt_history_changed(DT_HISTORY_CHANGE_DEVELOP);
}

/**
 * @brief Delete all history entries for an image from the DB.
 *
 * @param imgid Image id.
 */
static void _cleanup_history(const int32_t imgid)
{
  dt_history_repository_delete_dev_history(imgid);
}

guint dt_dev_mask_history_overload(GList *dev_history, guint threshold)
{
  // Count all the mask forms used x history entries, up to a certain threshold.
  // Stop counting when the threshold is reached, for performance.
  guint states = 0;
  for(GList *history = g_list_first(dev_history); history; history = g_list_next(history))
  {
    dt_dev_history_item_t *hist_item = (dt_dev_history_item_t *)(history->data);
    states += g_list_length(hist_item->forms);
    if(states > threshold) break;
  }
  return states;
}

void dt_dev_history_notify_change(dt_develop_t *dev, const int32_t imgid)
{
  if(IS_NULL_PTR(dev) || imgid <= 0) return;

  if(dev->gui_attached)
  {
    // Every caller reaches this from an unlocked context (the write job unlocks immediately
    // before calling; the GUI and IOP call sites never hold it), so the walk of dev->history
    // takes the read lock here rather than demanding it from callers. Released before
    // dt_image_history_changed() below, which does mipmap and thumbnail work far too
    // expensive to hold history_mutex across.
    dt_pthread_rwlock_rdlock(&dev->history_mutex);
    const guint states = dt_dev_mask_history_overload(dev->history, 250);
    dt_pthread_rwlock_unlock(&dev->history_mutex);
    if(states > 250)
      dt_history_toast(_("Image #%i history is storing %d mask states. n"
                     "Consider compressing history and removing unused masks to keep reads/writes manageable."),
                     imgid, states);
  }

  // Reload metadata, drop the stale mipmap and refresh the lighttable thumbnail.
  // refresh_filmstrip = FALSE: in darkroom the filmstrip is best-effort, spawning another export
  // thread would slow down the current one and we want resources allocated to the realtime main
  // preview, not diverted to cosmetic GUI refreshes.
  dt_image_history_changed(imgid, FALSE);
}


// helper used to synch a single history item with db
int dt_dev_write_history_item(const int32_t imgid, dt_dev_history_item_t *h, int32_t num)
{
  if(IS_NULL_PTR(h)) return 1;

  dt_print(DT_DEBUG_HISTORY, "[dt_dev_write_history_item] writing history for module %s (%s) (enabled %i) at pipe position %i for image %i\n", 
                                                    h->op_name, h->multi_name, h->enabled, h->iop_order, imgid);

  const char *operation = h->module ? h->module->op : h->op_name;
  const int params_size = h->module ? h->module->params_size : h->params_size;
  const int module_version = h->module ? h->module->version() : h->module_version;
  const int blendop_params_size
      = h->blend_params ? (h->blendop_params_size > 0 ? h->blendop_params_size : (int)sizeof(dt_develop_blend_params_t)) : 0;
  const int blendop_version
      = h->blend_params ? (h->blendop_version > 0 ? h->blendop_version : dt_develop_blend_version()) : 0;

  dt_history_repository_write_item(imgid, num, operation, h->params, params_size, module_version, h->enabled != 0,
                                   h->blend_params, blendop_params_size, blendop_version, h->multi_priority, h->multi_name);

  // write masks (if any)
  if(h->forms)
    dt_print(DT_DEBUG_HISTORY, "[dt_dev_write_history_item] drawn mask found for module %s (%s) for image %i\n", h->op_name, h->multi_name, imgid);

  for(GList *forms = g_list_first(h->forms); forms; forms = g_list_next(forms))
  {
    dt_masks_form_t *form = (dt_masks_form_t *)forms->data;
    if (form)
      dt_masks_write_masks_history_item(imgid, num, form);
  }

  return 0;
}

void dt_dev_history_cleanup(void)
{
  // No-op: SQL statement caching/cleanup for history lives in common/history.c (dt_history_repository_cleanup()).
}



/* Everything the DB rewrite needs, frozen at one moment under history_mutex, so the rewrite
 * itself can run with the lock RELEASED. A dt_dev_history_snapshot_t carries the items,
 * history_end and the hash; the iop-order list is the one other thing the rewrite reads from
 * dev, and it is deep-copied because it is a plain GList of entries with no refcount. */
typedef struct _history_write_state_t
{
  dt_dev_history_snapshot_t snapshot;
  GList *iop_order_list;
} _history_write_state_t;

static void _history_write_state_take(dt_develop_t *dev, _history_write_state_t *state)
    REQUIRES_SHARED(dev->history_mutex)
{
  // Re-derive the hash from the list and publish it, as the rewrite always has: the atomic
  // is normally maintained by dt_dev_set_history_end_ext(), this is the belt to its braces.
  dt_dev_set_history_hash(dev, dt_dev_history_compute_hash(dev));
  dt_dev_history_snapshot_take(dev, &state->snapshot);
  state->iop_order_list = dt_ioppr_iop_order_copy_deep(dev->iop_order_list);
}

static void _history_write_state_release(_history_write_state_t *state)
{
  dt_dev_history_snapshot_release(&state->snapshot);
  g_list_free_full(state->iop_order_list, dt_free_gpointer);
  state->iop_order_list = NULL;
}

/* The rewrite proper. Needs NO lock: every item is kept alive by the snapshot's references and
 * kept unmodified by the writer's copy-on-write gate, and the iop-order list is our own copy.
 * dt_dev_write_history_item() reads h->module->op/params_size/version() through the item's
 * module pointer, which is an iop instance that outlives every history item naming it. */
static void _write_history_from_state(const _history_write_state_t *state, const int32_t imgid)
{
  dt_image_t *cache_img = dt_image_cache_get(imgid, 'w');
  if(IS_NULL_PTR(cache_img)) return;

  dt_print(DT_DEBUG_HISTORY, "[dt_dev_write_history_ext] writing history for image %i...\n", imgid);

  _cleanup_history(imgid);

  // write history entries
  int i = 0;
  for(GList *history = g_list_first(state->snapshot.items); history; history = g_list_next(history))
  {
    dt_dev_history_item_t *hist = (dt_dev_history_item_t *)(history->data);
    dt_dev_write_history_item(imgid, hist, i);
    i++;
  }

  dt_history_repository_set_end(imgid, state->snapshot.history_end);

  // write the iop-order-list this history was captured with
  dt_ioppr_write_iop_order_list(state->iop_order_list, imgid);

  cache_img->history_hash = state->snapshot.history_hash;

  dt_image_cache_write_release(cache_img, DT_IMAGE_CACHE_SAFE);
}

/* Callers of this one already hold history_mutex (most as writers, mid-commit) and expect the
 * write to have happened when it returns, so the state is taken and written under their lock.
 * The two paths that took the lock ONLY to write -- the async job and the sync fallback in
 * dt_dev_write_history() -- do not come through here; they hold it just long enough to take the
 * state. */
void dt_dev_write_history_ext(dt_develop_t *dev, const int32_t imgid) REQUIRES_SHARED(dev->history_mutex)
{
  _history_write_state_t state;
  _history_write_state_take(dev, &state);
  _write_history_from_state(&state, imgid);
  _history_write_state_release(&state);
}

// Schedule history write as a background job to avoid blocking the GUI.
// If scheduling fails, fall back to synchronous write to preserve behaviour.
static int _dt_dev_write_history_job_run(dt_job_t *job)
{
  dt_develop_t *d = dt_control_job_get_params(job);
  if(IS_NULL_PTR(d)) return 1;
  const int32_t imgid = d->image_storage.id;

  // This job used to hold history_mutex as reader for the whole rewrite -- every row of
  // history and masks_history deleted and re-inserted, tens to hundreds of ms -- and it runs
  // after every commit, so the GUI thread's NEXT commit (which needs the writer side) queued
  // behind it: the wait dt_dev_history_commit_item_now() logs as "blocked acquiring
  // history_mutex". Same disease as the pipe resync, same cure: freeze the state under the
  // lock, release, write from the frozen state.
  _history_write_state_t state;
  const double _lock_start = dt_get_wtime();
  dt_pthread_rwlock_rdlock(&d->history_mutex);
  _history_write_state_take(d, &state);
  // Clear the coalescing flag HERE, under the lock, at the moment the state is frozen -- not
  // after the write. dt_dev_write_history() skips queueing while this flag is set, on the
  // promise that the pending write will still pick the commit up. That promise now holds only
  // for commits landing BEFORE this point: anything committed after the unlock is not in our
  // snapshot, so it must find the flag clear and queue its own write. Clearing after the
  // rewrite would silently drop every commit made while the rewrite ran.
  dt_atomic_set_int(&d->history_write_pending, 0);
  dt_pthread_rwlock_unlock(&d->history_mutex);
  const double _lock_ms = (dt_get_wtime() - _lock_start) * 1000.0;
  if(_lock_ms > 1.0)
    dt_print(DT_DEBUG_HISTORY,
             "[_dt_dev_write_history_job_run] tid %lu held history_mutex for %.2f ms to snapshot image %i\n",
             (unsigned long)pthread_self(), _lock_ms, imgid);

  const double _write_start = dt_get_wtime();
  _write_history_from_state(&state, imgid);
  const double _write_ms = (dt_get_wtime() - _write_start) * 1000.0;
  if(_write_ms > 1.0)
    dt_print(DT_DEBUG_HISTORY,
             "[_dt_dev_write_history_job_run] tid %lu full history+masks rewrite for image %i took %.2f ms, lock-free\n",
             (unsigned long)pthread_self(), imgid, _write_ms);
  _history_write_state_release(&state);

  dt_dev_history_notify_change(d, imgid);
  return 0;
}

// Write TO XMP, so from the dev perspective, it's a read
void dt_dev_write_history(dt_develop_t *dev, gboolean async)
{
  if(!async)
  {
    // Same shape as the job: the lock is for freezing the state, not for writing it.
    _history_write_state_t state;
    dt_pthread_rwlock_rdlock(&dev->history_mutex);
    _history_write_state_take(dev, &state);
    dt_pthread_rwlock_unlock(&dev->history_mutex);
    _write_history_from_state(&state, dev->image_storage.id);
    _history_write_state_release(&state);
    dt_dev_history_notify_change(dev, dev->image_storage.id);
    return;
  }

  // Coalesce: a write already QUEUED for this dev has not frozen its state yet, so it will
  // pick up this commit when it runs. A write already RUNNING froze its state when it took
  // the lock and cleared this flag at that same moment (see _dt_dev_write_history_job_run),
  // so a commit landing after that finds the flag clear and queues its own write here. Either
  // way nothing is lost; queueing while the flag is set would only repeat a rewrite of state
  // that is already on its way to disk.
  if(dt_atomic_exch_int(&dev->history_write_pending, 1) != 0) return;

  dt_job_t *job = dt_control_job_create(&_dt_dev_write_history_job_run, "write history %d",
                                        dev->image_storage.id);
  dt_control_job_set_params(job, dev, NULL);

  if(dt_control_add_job(dt_control_get_global(), DT_JOB_QUEUE_USER_BG, job) != 0)
  {
    // scheduling failed: dispose job, clear the flag we just set, and run synchronously
    dt_control_job_dispose(job);
    dt_atomic_set_int(&dev->history_write_pending, 0);
    dt_dev_write_history(dev, FALSE);
  }
}

/**
 * @brief Apply auto-presets and default iop order for a fresh history.
 *
 * @param dev Develop context.
 * @param imgid Image id.
 * @return TRUE if presets were applied.
 */
static gboolean _dev_auto_apply_presets(dt_develop_t *dev, int32_t imgid)
{
  dt_image_t *image = &dev->image_storage;
  const gboolean has_matrix = dt_image_is_matrix_correction_supported(image);
  const char *workflow_preset = has_matrix ? _("scene-referred default") : "\t\n";

  int iformat = 0;
  if(dt_image_needs_rawprepare(image))
    iformat |= FOR_RAW;
  else
    iformat |= FOR_LDR;

  if(dt_image_is_hdr(image))
    iformat |= FOR_HDR;

  int excluded = 0;
  if(dt_image_monochrome_flags(image))
    excluded |= FOR_NOT_MONO;
  else
    excluded |= FOR_NOT_COLOR;

  int legacy_params = 0;
  dt_dev_history_db_ctx_t ctx = { .dev = dev, .imgid = imgid, .legacy_params = &legacy_params, .presets = TRUE };
  dt_history_repository_foreach_auto_preset_row(imgid, image, workflow_preset, iformat, excluded, _dev_history_db_row_cb, &ctx);

  // now we want to auto-apply the iop-order list if one corresponds and none are
  // still applied. Note that we can already have an iop-order list set when
  // copying an history or applying a style to a not yet developed image.

  if(!dt_ioppr_has_iop_order_list(imgid))
  {
    void *params = NULL;
    int32_t params_len = 0;
    if(dt_history_repository_get_autoapply_ioporder_params(imgid, image, iformat, excluded, &params, &params_len))
    {
      GList *iop_list = dt_ioppr_deserialize_iop_order_list(params, params_len);
      dt_ioppr_write_iop_order_list(iop_list, imgid);
      g_list_free_full(iop_list, dt_free_gpointer);
      iop_list = NULL;
      dt_ioppr_set_default_iop_order(dev, imgid);
      dt_free(params);
    }
    else
    {
      // No auto-applied order exists for this image. Persist the built-in order
      // matching the input class; the non-RAW order is named ANSEL_JPG but also
      // covers rendered formats such as TIFF/PNG/HDR.
      const dt_iop_order_t default_order = dt_image_needs_rawprepare(image)
                                             ? DT_IOP_ORDER_ANSEL_RAW
                                             : DT_IOP_ORDER_ANSEL_JPG;
      GList *iop_list = dt_ioppr_get_iop_order_list_version(default_order);
      dt_ioppr_write_iop_order_list(iop_list, imgid);
      g_list_free_full(iop_list, dt_free_gpointer);
      iop_list = NULL;
      dt_ioppr_set_default_iop_order(dev, imgid);
    }
  }

  // Notify our private image copy that auto-presets got applied
  dev->image_storage.flags |= DT_IMAGE_AUTO_PRESETS_APPLIED | DT_IMAGE_NO_LEGACY_PRESETS;

  return TRUE;
}

/**
 * @brief Insert default modules into history when needed.
 *
 * Ensures mandatory/default-enabled modules are represented in history,
 * including legacy handling for older histories.
 *
 * @param dev Develop context.
 * @param module Module instance to consider.
 * @param is_inited TRUE if auto-presets were already applied.
 */
static void _insert_default_modules(dt_develop_t *dev, dt_iop_module_t *module, gboolean is_inited) REQUIRES(dev->history_mutex)
{
  // Module already in history: don't prepend extra entries.
  //
  // Two independent sources can already cover this module and both must be checked:
  //  - dev->history in memory: dt_dev_replace_history_on_image() (image duplication, history
  //    "replace" paste) loads dev->history from a *source* image, then points
  //    dev->image_storage at a freshly created *destination* image whose DB history is still
  //    empty (nothing written yet). The DB check alone always reports "missing" there, so every
  //    default_enabled module (temperature, colorin, colorout, demosaic...) got a fresh
  //    default-params entry silently appended after the correctly copied one, clobbering the
  //    user's settings in the copy -- duplicating an image did not reproduce its development
  //    identically.
  //  - the DB row for dev->image_storage.id: dt_dev_read_history_ext() (normal darkroom/export
  //    history load) calls this function on a freshly emptied dev->history, *before* the real
  //    history rows are read from DB into memory. The in-memory check alone would always report
  //    "missing" there too, causing every already-edited image to get spurious duplicate default
  //    entries prepended ahead of its real history on every single load.
  if(!IS_NULL_PTR(dt_dev_history_get_first_item_by_module(dev->history, module))
     || dt_history_repository_module_exists(dev->image_storage.id, module->op))
    return;

  // Module has no user params: no history: don't prepend either
  if((module->flags() & IOP_FLAGS_NO_HISTORY_STACK)
     && (module->default_enabled || (module->force_enable && module->force_enable(module, FALSE))))
  {
    module->enabled = TRUE;
    return;
  }

  dt_image_t *image = &dev->image_storage;

  // Prior to Darktable 3.0, modules enabled by default which still had
  // default params (no user change) were not inserted into history/DB.
  // We need to insert them here with default params.
  // But defaults have changed since then for some modules, so we need to ensure
  // we insert them with OLD defaults.
  if(module->default_enabled || (module->force_enable && module->force_enable(module, FALSE)))
  {
    module->enabled = TRUE;
    const gboolean has_matrix = dt_image_is_matrix_correction_supported(image);
    const gboolean is_raw = dt_image_is_raw(image);

    if(!strcmp(module->op, "temperature")
       && (image->change_timestamp == -1) // change_timestamp is not defined for old pics
       && is_raw && is_inited && has_matrix)
    {
      dt_print(DT_DEBUG_HISTORY, "[history] Image history seems older than Darktable 3.0, we will insert white balance.\n");

      // Temp revert to legacy defaults
      dt_conf_set_string("plugins/darkroom/chromatic-adaptation", "legacy");
      dt_iop_reload_defaults(module);

      dt_dev_add_history_item_ext(dev, module, TRUE, TRUE);

      // Go back to current defaults
      dt_conf_set_string("plugins/darkroom/chromatic-adaptation", "modern");
      dt_iop_reload_defaults(module);
    }
    else
    {
      dt_dev_add_history_item_ext(dev, module, TRUE, TRUE);
    }
  }
  else if(module->workflow_enabled && !is_inited)
  {
    module->enabled = TRUE;
    dt_dev_add_history_item_ext(dev, module, TRUE, TRUE);
  }

  if(module->enabled)
    dt_print(DT_DEBUG_HISTORY, "[history] %s was inserted into history by default (enabled %i)\n", module->op, module->enabled);
}

// Returns TRUE if this is a freshly-inited history on which we just applied auto presets and defaults,
// FALSE if we had an earlier history
gboolean dt_dev_init_default_history(dt_develop_t *dev, const int32_t imgid, gboolean apply_auto_presets)
  REQUIRES(dev->history_mutex)
{
  const gboolean is_inited = (dev->image_storage.flags & DT_IMAGE_AUTO_PRESETS_APPLIED);

  // Make sure this is set
  dt_conf_set_string("plugins/darkroom/chromatic-adaptation", "modern");

  // make sure all modules default params are loaded to init history
  for(GList *iop = g_list_first(dev->iop); iop; iop = g_list_next(iop))
  {
    dt_iop_module_t *module = (dt_iop_module_t *)(iop->data);
    dt_iop_reload_defaults(module);
    _insert_default_modules(dev, module, is_inited);
  }

  // On virgin history image, apply auto stuff (ours and user's)
  if(apply_auto_presets && !is_inited) _dev_auto_apply_presets(dev, imgid);
  dt_print(DT_DEBUG_HISTORY, "[history] temporary history initialised with default params and presets\n");

  return !is_inited;
}

int dt_dev_replace_history_on_image(dt_develop_t *dev_src, const int32_t dest_imgid,
                                    const gboolean reload_defaults, const char *msg)
{
  if(dest_imgid <= 0) return 1;

  dt_dev_ensure_image_storage(dev_src, dest_imgid);

  // Same shape as dt_dev_reload_history_items(): the whole rebuild runs under the write lock,
  // released before dt_dev_write_history(), which takes the read lock itself.
  dt_pthread_rwlock_wrlock(&dev_src->history_mutex);

  if(reload_defaults)
  {
    dt_dev_init_default_history(dev_src, dest_imgid, FALSE);
    dt_ioppr_resync_pipeline(dev_src, dest_imgid, msg, FALSE);
  }

  dt_dev_pop_history_items_ext(dev_src);
  dt_pthread_rwlock_unlock(&dev_src->history_mutex);

  dt_dev_write_history(dev_src, FALSE);

  return 0;
}

// populate hist->module
/**
 * @brief Bind a history entry to a module instance (.so) in dev->iop.
 *
 * Creates a new instance if a matching one is required but missing.
 *
 * @param dev Develop context.
 * @param hist History item to bind.
 */
static void _find_so_for_history_entry(dt_develop_t *dev, dt_dev_history_item_t *hist)
{
  dt_iop_module_t *match = NULL;

  for(GList *modules = g_list_first(dev->iop); modules; modules = g_list_next(modules))
  {
    dt_iop_module_t *module = (dt_iop_module_t *)modules->data;
    if(!strcmp(module->op, hist->op_name))
    {
      if(module->multi_priority == hist->multi_priority)
      {
        // Found exact match at required priority: we are done
        hist->module = module;
        break;
      }
      else if(hist->multi_priority > 0)
      {
        // Found the right kind of module but the wrong instance.
        // Current history entry is targeting an instance that may exist later in the pipe, so keep looping/looking.
        match = module;
      }
    }
  }

  if(!hist->module && match)
  {
    // We found a module having the required name but not the required instance number:
    // add a new instance of this module by using its ->so property
    dt_iop_module_t *new_module = (dt_iop_module_t *)calloc(1, sizeof(dt_iop_module_t));
    if(!dt_iop_load_module(new_module, match->so, dev))
    {
      dev->iop = g_list_append(dev->iop, new_module);
      // Just init, it will get rewritten later by resync IOP order methods:
      new_module->instance = match->instance;
      hist->module = new_module;
    }
  }
  // else we found an already-existing instance and it's in hist->module already

  if(hist->module) hist->module->enabled = (hist->enabled != 0);
}


/**
 * @brief Load or convert blendop params into a history item.
 *
 * Handles version mismatch and legacy conversion.
 *
 * @param hist History item to populate.
 * @param blendop_params Raw blend params blob.
 * @param bl_length Blob size.
 * @param blendop_version Stored version.
 * @param legacy_params Output flag set when legacy conversion occurs.
 */
static void _sync_blendop_params(dt_dev_history_item_t *hist, const void *blendop_params, const int bl_length,
                                 const int blendop_version, int *legacy_params)
{
  const gboolean is_valid_blendop_version = (blendop_version == dt_develop_blend_version());
  const gboolean is_valid_blendop_size = (bl_length == sizeof(dt_develop_blend_params_t));

  hist->blend_params = malloc(sizeof(dt_develop_blend_params_t));
  hist->blendop_params_size = sizeof(dt_develop_blend_params_t);
  hist->blendop_version = dt_develop_blend_version();

  if(!IS_NULL_PTR(blendop_params) && is_valid_blendop_version && is_valid_blendop_size)
  {
    memcpy(hist->blend_params, blendop_params, sizeof(dt_develop_blend_params_t));
  }
  else if(blendop_params
          && dt_develop_blend_legacy_params(hist->module, blendop_params, blendop_version, hist->blend_params,
                                            dt_develop_blend_version(), bl_length)
                 == 0)
  {
    *legacy_params = TRUE;
  }
  else
  {
    memcpy(hist->blend_params, hist->module->default_blendop_params, sizeof(dt_develop_blend_params_t));
  }
}

/**
 * @brief Load or convert module params into a history item.
 *
 * Handles version mismatch, legacy conversion and special cases.
 *
 * @param hist History item to populate.
 * @param module_params Raw params blob.
 * @param param_length Blob size.
 * @param modversion Stored module version.
 * @param legacy_params Output flag set when legacy conversion occurs.
 * @param preset_name Optional preset name (for logging).
 * @return 0 on success, non-zero on conversion failure.
 */
static int _sync_params(dt_dev_history_item_t *hist, const void *module_params, const int param_length,
                        const int modversion, int *legacy_params, const char *preset_name)
{
  hist->params_size = hist->module->params_size;
  hist->module_version = hist->module->version();
  const gboolean is_valid_module_version = (modversion == hist->module->version());
  const gboolean is_valid_params_size = (param_length == hist->module->params_size);

  hist->params = malloc(hist->module->params_size);
  if(is_valid_module_version && is_valid_params_size)
  {
    memcpy(hist->params, module_params, hist->module->params_size);
  }
  else
  {
    if(!hist->module->legacy_params
        || hist->module->legacy_params(hist->module, module_params, labs(modversion),
                                       hist->params, labs(hist->module->version())))
    {
      gchar *preset = (preset_name) ? g_strdup_printf(_("from preset %s"), preset_name)
                                    : g_strdup("");

      fprintf(stderr, "[dev_read_history] module `%s' %s version mismatch: history is %d, dt %d.\n", hist->module->op,
              preset, modversion, hist->module->version());

      dt_history_message(_("module `%s' %s version mismatch: %d != %d"), hist->module->op,
                         preset, hist->module->version(), modversion);

      dt_free(preset);
      return 1;
    }
    else
    {
      // NOTE: spots version was bumped from 1 to 2 in 2013.
      // This handles edits made prior to Darktable 1.4.
      // Then spots was deprecated in 2021 in favour of retouch.
      // How many edits out there still need the legacy conversion in 2025 ?
      if(!strcmp(hist->module->op, "spots") && modversion == 1)
      {
        // quick and dirty hack to handle spot removal legacy_params
        memcpy(hist->blend_params, hist->module->blend_params, sizeof(dt_develop_blend_params_t));
      }
      *legacy_params = TRUE;
    }

    /*
      * Fix for flip iop: previously it was not always needed, but it might be
      * in history stack as "orientation (off)", but now we always want it
      * by default, so if it is disabled, enable it, and replace params with
      * default_params. if user want to, he can disable it.
      * NOTE: Flip version was bumped from 1 to 2 in 2014.
      * This handles edits made prior to Darktable 1.6.
      * How many edits out there still need the legacy conversion in 2025 ?
      */
    if(!strcmp(hist->module->op, "flip") && hist->enabled == 0 && labs(modversion) == 1)
    {
      memcpy(hist->params, hist->module->default_params, hist->module->params_size);
      hist->enabled = TRUE;
    }
  }

  return 0;
}

// WARNING: this does not set hist->forms
/**
 * @brief Build a history item from DB row data and append it to dev->history.
 *
 * Resolves module instance, loads params/blend params, and updates ordering metadata.
 *
 * @param dev Develop context.
 * @param imgid Image id.
 * @param id Image id from DB row (sanity-checked).
 * @param num History index.
 * @param modversion Module version stored in DB.
 * @param operation Operation name.
 * @param module_params Module params blob.
 * @param param_length Module params size.
 * @param enabled Enabled flag from DB.
 * @param blendop_params Blend params blob.
 * @param bl_length Blend params size.
 * @param blendop_version Blend params version.
 * @param multi_priority Instance priority.
 * @param multi_name Instance name.
 * @param preset_name Optional preset name (for logging).
 * @param legacy_params Output flag set when legacy conversion occurs.
 * @param presets TRUE if reading from presets instead of DB history.
 */
static void _process_history_db_entry(dt_develop_t *dev, const int32_t imgid, const int id, const int num,
                                      const int modversion, const char *operation, const void *module_params,
                                      const int param_length, const gboolean enabled, const void *blendop_params,
                                      const int bl_length, const int blendop_version, const int multi_priority,
                                      const char *multi_name, const char *preset_name, int *legacy_params,
                                      const gboolean presets) REQUIRES(dev->history_mutex)
{
  // Sanity checks
  const gboolean is_valid_id = (id == imgid);
  const gboolean has_operation = (!IS_NULL_PTR(operation));

  if(!(has_operation && is_valid_id))
  {
    fprintf(stderr, "[dev_read_history] database history for image `%s' seems to be corrupted!\n",
            dev->image_storage.filename);
    return;
  }

  /**
   * History rows may outlive modules that were removed or renamed between
   * releases. If the operation no longer exists in the current module list,
   * drop that row quietly instead of treating it as a broken install.
   */
  if(!dt_iop_get_module_from_list(dev->iop, operation)) return;

  int iop_order = dt_ioppr_get_iop_order(dev->iop_order_list, operation, multi_priority);

  // Init a bare minimal history entry
  dt_dev_history_item_t *hist = dt_dev_history_item_create();
  hist->module = NULL;
  hist->num = num;
  hist->iop_order = iop_order;
  hist->multi_priority = multi_priority;
  hist->enabled = (enabled != 0); // cast to gboolean
  g_strlcpy(hist->op_name, operation, sizeof(hist->op_name));
  g_strlcpy(hist->multi_name, multi_name ? multi_name : "", sizeof(hist->multi_name));

  // Find a .so file that matches our history entry, aka a module to run the params stored in DB
  _find_so_for_history_entry(dev, hist);

  if(!hist->module)
  {
    // Keep the serialized history entry even though no live module can consume it.
    hist->params_size = MAX(param_length, 0);
    hist->module_version = modversion;
    hist->blendop_params_size = MAX(bl_length, 0);
    hist->blendop_version = blendop_version;
    if(!IS_NULL_PTR(module_params) && param_length > 0)
    {
      hist->params = malloc(param_length);
      memcpy(hist->params, module_params, param_length);
    }
    if(!IS_NULL_PTR(blendop_params) && bl_length > 0)
    {
      hist->blend_params = malloc(bl_length);
      memcpy(hist->blend_params, blendop_params, bl_length);
    }

    fprintf(
        stderr,
        "[dev_read_history] the module `%s' requested by image `%s' is not installed on this computer!\n",
        operation, dev->image_storage.filename);
    dev->history = g_list_append(dev->history, hist);
    return;
  }

  // Update IOP order stuff, that applies to all modules regardless of their internals
  // Needed now to de-entangle multi-instances
  hist->module->iop_order = hist->iop_order;
  dt_iop_update_multi_priority(hist->module, hist->multi_priority);

  // When the stored module_order uses a non-CUSTOM built-in (one entry per module),
  // extra instances (multi_priority > 0) are absent from iop_order_list and get
  // iop_order = INT_MAX above. Insert a placeholder so the module gets a valid
  // sequential position instead of drifting through the pipeline at INT_MAX.
  if(iop_order == INT_MAX && hist->multi_priority > 0)
  {
    dt_iop_order_entry_t *new_entry = (dt_iop_order_entry_t *)calloc(1, sizeof(dt_iop_order_entry_t));
    g_strlcpy(new_entry->operation, operation, sizeof(new_entry->operation));
    g_strlcpy(new_entry->name, hist->multi_name, sizeof(new_entry->name));
    new_entry->instance = hist->multi_priority;
    new_entry->o.iop_order = 0;

    // Insert after the last existing entry for this operation so extra instances
    // sit after the base, matching the order from dt_dev_module_duplicate.
    GList *place = NULL;
    for(GList *l = dev->iop_order_list; l; l = g_list_next(l))
    {
      const dt_iop_order_entry_t *e = (dt_iop_order_entry_t *)l->data;
      if(!strcmp(e->operation, operation)) place = l;
    }
    dev->iop_order_list = g_list_insert_before(dev->iop_order_list,
                                               place ? g_list_next(place) : NULL, new_entry);

    iop_order = dt_ioppr_get_iop_order(dev->iop_order_list, operation, hist->multi_priority);
    hist->iop_order = iop_order;
    hist->module->iop_order = iop_order;
  }

  // module has no user params and won't bother us in GUI - exit early, we are done
  if(hist->module->flags() & IOP_FLAGS_NO_HISTORY_STACK)
  {
    // Since it's the last we hear from this module as far as history is concerned,
    // compute its hash here.
    dt_iop_compute_module_hash(hist->module, NULL);

    // Done. We don't add to history
    dt_free(hist);
    return;
  }

  // Copy module params if valid version, else try to convert legacy params
  if(_sync_params(hist, module_params, param_length, modversion, legacy_params, preset_name))
  {
    dt_free(hist);
    return;
  }

  // So far, on error we haven't allocated any buffer, so we just freed the hist structure

  // Last chance & desperate attempt at enabling/disabling critical modules
  // when history is garbled - This might prevent segfaults on invalid data
  if(hist->module->force_enable)
    hist->enabled = (hist->module->force_enable(hist->module, hist->enabled) != 0);

  // make sure that always-on modules are always on. duh.
  if(hist->module->default_enabled == TRUE && hist->module->hide_enable_button == TRUE)
    hist->enabled = TRUE;

  // Copy blending params if valid, else try to convert legacy params
  _sync_blendop_params(hist, blendop_params, bl_length, blendop_version, legacy_params);

  if(presets && !IS_NULL_PTR(hist->blend_params) && !IS_NULL_PTR(hist->module)
     && !IS_NULL_PTR(hist->module->default_blendop_params))
  {
    dt_develop_blend_params_t preset_blend = *hist->blend_params;
    dt_develop_blend_params_t default_blend = *hist->module->default_blendop_params;
    preset_blend.mask_mode &= ~DEVELOP_MASK_ENABLED;
    default_blend.mask_mode &= ~DEVELOP_MASK_ENABLED;
    if(memcmp(&preset_blend, &default_blend, sizeof(dt_develop_blend_params_t)) == 0)
      hist->blend_params->mask_mode &= ~DEVELOP_MASK_ENABLED;
  }

  dev->history = g_list_append(dev->history, hist);

  dt_print(DT_DEBUG_HISTORY, "[history entry] read %s at pipe position %i (enabled %i) from %s %s\n", hist->op_name,
    hist->iop_order, hist->enabled, (presets) ? "preset" : "database", (presets) ? preset_name : "");
}


gboolean dt_dev_read_history_ext(dt_develop_t *dev, const int32_t imgid) REQUIRES(dev->history_mutex)
{
  if(imgid == UNKNOWN_IMAGE) return FALSE;

  // This should be inited already when creating a pipeline or entering darkroom
  // but some pathes don't handle it, so make sure we have modules loaded.
  if(IS_NULL_PTR(dev->iop))
    dev->iop = dt_dev_load_modules(dev);

  // Ensure raw metadata (WB coeffs, matrices, etc.) is available for modules that
  // query it while (re)loading defaults (e.g. temperature/colorin).
  // This is redundant with `_dt_dev_load_raw()` called from `dt_dev_load_image()`,
  // but some call sites reload history without guaranteeing a prior FULL open.
  if(dt_dev_ensure_image_storage(dev, imgid)) 
    return FALSE;

  // Start fresh
  dt_dev_history_free_history(dev);
  int legacy_params = 0;
  dt_ioppr_set_default_iop_order(dev, imgid);

  // Find the new history end from DB now, if defined.
  // Note: dt_dev_set_history_end_ext sanitizes the value with the actual history size.
  // It needs to run after dev->history is fully populated.
  int32_t history_end = dt_history_repository_get_end(imgid);

  // Find out if we already have an history, and how many items  
  const int32_t db_items = dt_history_repository_get_next_num(imgid);

  // Load all the modules that may be required by the image format,
  // plus auto-presets if it's a new edit
  gboolean first_run = dt_dev_init_default_history(dev, imgid, (db_items == 0));

  // Protect history DB reads with a cache read lock.
  // Release it before applying history to modules to avoid deadlocks.
  dt_image_t *read_lock_img = dt_image_cache_get(imgid, 'r');
  if(IS_NULL_PTR(read_lock_img)) return FALSE;

  // Load DB history into dev->history
  dt_dev_history_db_ctx_t ctx = { .dev = dev, .imgid = imgid, .legacy_params = &legacy_params, .presets = FALSE };
  dt_history_repository_foreach_row(imgid, _dev_history_db_row_cb, &ctx);
  const int32_t history_length = g_list_length(dev->history);

  if(history_length > db_items)
  {
    // We have now more history entries than when reading DB,
    // meaning the sanitization step added required default modules.
    // We need to shift history end by the same amount to still point to the same entry.
    // This is valid whether history_end was 0 or not
    history_end += history_length - db_items;
  }

  // Set a provisional history_end so mask history can resolve current forms.
  // We will recompute hashes once all history items are committed below.
  dt_dev_set_history_end_ext(dev, history_end);

  // Sanitize and flatten module order
  dt_ioppr_resync_pipeline(dev, imgid, "dt_dev_read_history_no_image end", FALSE);

  // After resync, iop_order_list was renumbered with correct sequential values.
  // Fix hist->iop_order for entries recovered from a missing order entry: they
  // got a placeholder value of 0 above; sync them from the now-correct module order.
  for(GList *h = dev->history; h; h = g_list_next(h))
  {
    dt_dev_history_item_t *hist = (dt_dev_history_item_t *)h->data;
    if(hist->module && hist->iop_order < 1 && hist->module->iop_order > 0)
      hist->iop_order = hist->module->iop_order;
  }

  // Update "masks history"
  // This design is stupid because `dt_dev_history_item_t *hist->forms` is not read
  // from the DB history items (`main.history`), but from the `main.masks_history`,
  // and later on, `dev->forms` is restored at the `history_end` index from dumping
  // the content of the `dt_dev_history_item_t *hist->forms` snapshot.
  // This only means that `hist->forms` doesn't belong to the `dt_dev_history_item_t *`
  // but should live in its own branch. See `dt_dev_pop_history_items_ext()`
  dt_masks_read_masks_history(dev, imgid);

  dt_image_cache_read_release(read_lock_img);
  read_lock_img = NULL;

  // Now we have fully-populated history items:
  // Commit params to modules and publish the masks on the raster stack for other modules to find
  GList *accumulated_forms = NULL;
  for(GList *history = g_list_first(dev->history); history; history = g_list_next(history))
  {
    dt_dev_history_item_t *hist = (dt_dev_history_item_t *)history->data;
    if(!hist)
    {
      fprintf(stderr, "[dt_dev_read_history_ext] we have no history item. This is not normal.\n");
      continue;
    }
    else if(!hist->module)
    {
      dt_print(DT_DEBUG_HISTORY, "[history] keeping archival history item %s (%s) without live module binding\n",
               hist->op_name, hist->multi_name);
      continue;
    }

    // Same accumulation rule as dt_dev_pop_history_items_ext(): an item without its own forms
    // snapshot is hashed against the last snapshot recorded at or before its position.
    if(hist->forms) accumulated_forms = hist->forms;

    dt_iop_module_t *module = hist->module;
    _history_to_module(hist, module, accumulated_forms);
    hist->hash = hist->module->hash;

    // Register the freshly-read history item now (its hash is final), so the
    // node<->history resynchronization can resolve `params` to a real entry.
    if(dt_supervisor_active())
      dt_supervisor_history(DT_SV_CREATE, hist->hash, module->op, module->multi_priority,
                            module->multi_name, module->iop_order, g_list_index(dev->history, hist),
                            imgid, hist->enabled, module, hist->params, hist->blend_params, hist->forms);

    dt_print(DT_DEBUG_HISTORY, "[history] successfully loaded module %s history (enabled: %i)\n", hist->module->op, hist->enabled);
  }

  // dev->forms_hash already holds the forms just read, and no change is pending: the masks history
  // read above installs them through dt_masks_replace_current_forms().
  dt_dev_masks_list_change(dev);

  dt_dev_set_history_end_ext(dev, history_end);
  // Note: dt_dev_set_history_end already updates dev->history_hash

  dt_print(DT_DEBUG_HISTORY, "[history] dt_dev_read_history_ext completed\n");
  return first_run;
}


void dt_dev_invalidate_history_module(GList *list, dt_iop_module_t *module)
{
  for(; list; list = g_list_next(list))
  {
    dt_dev_history_item_t *hitem = (dt_dev_history_item_t *)list->data;
    if (hitem->module == module)
    {
      hitem->module = NULL;
    }
  }
}

gboolean dt_history_module_skip_copy(const int flags)
{
  return flags & (IOP_FLAGS_DEPRECATED | IOP_FLAGS_UNSAFE_COPY | IOP_FLAGS_HIDDEN);
}

/**
 * @brief Return whether a module never writes history entries.
 *
 * @param module Module instance.
 * @return TRUE if module leaves no history, FALSE otherwise.
 */
gboolean _module_leaves_no_history(dt_iop_module_t *module)
{
  return (module->flags() & IOP_FLAGS_NO_HISTORY_STACK);
}

/**
 * @brief Check if a module is enabled by default or force-enabled.
 *
 * @param module Module instance.
 * @return TRUE if default/forced enabled, FALSE otherwise.
 */
static gboolean _module_is_default_or_forced_enabled(dt_iop_module_t *module)
{
  return module->default_enabled || (module->force_enable && module->force_enable(module, module->enabled));
}

/**
 * @brief Check if module params match defaults.
 *
 * @param module Module instance.
 * @return TRUE if params are default, FALSE otherwise.
 */
static gboolean _module_params_are_default(dt_iop_module_t *module)
{
  return module->has_defaults ? module->has_defaults(module) : TRUE;
}

/**
 * @brief Check if blend params match defaults.
 *
 * @param module Module instance.
 * @return TRUE if blend params are default, FALSE otherwise.
 */
static gboolean _module_blend_params_are_default(dt_iop_module_t *module)
{
  if(!module->blend_params || !module->default_blendop_params) return TRUE;

  return memcmp(module->blend_params, module->default_blendop_params,
                sizeof(dt_develop_blend_params_t)) == 0;
}

/**
 * @brief Check if any module params (including blend params) are non-default.
 *
 * @param module Module instance.
 * @return TRUE if any params are non-default, FALSE otherwise.
 */
static gboolean _module_has_nondefault_internal_params(dt_iop_module_t *module)
{
  return !_module_params_are_default(module) || !_module_blend_params_are_default(module);
}

typedef gboolean (*dt_iop_module_filter_t)(dt_iop_module_t *module);

/**
 * @brief Append history items for modules that pass a filter.
 *
 * @param dev Develop context.
 * @param filter Predicate deciding whether a module should be added.
 */
static void _dev_history_add_filtered(dt_develop_t *dev, dt_iop_module_filter_t filter) REQUIRES(dev->history_mutex)
{
  for(GList *item = g_list_first(dev->iop); item; item = g_list_next(item))
  {
    dt_iop_module_t *module = (dt_iop_module_t *)(item->data);
    if(!_module_leaves_no_history(module) && filter(module))
      dt_dev_add_history_item_ext(dev, module, FALSE, TRUE);
  }
}

/**
 * @brief Filter: enabled modules that are default/forced enabled.
 */
static gboolean _compress_enabled_default_or_forced(dt_iop_module_t *module)
{
  return module->enabled && _module_is_default_or_forced_enabled(module);
}

/**
 * @brief Filter: enabled modules with default params (user enabled).
 */
static gboolean _compress_enabled_user_default_params(dt_iop_module_t *module)
{
  return module->enabled && !_module_is_default_or_forced_enabled(module)
         && _module_params_are_default(module);
}

/**
 * @brief Filter: enabled modules with non-default params (user edits).
 */
static gboolean _compress_enabled_user_nondefault_params(dt_iop_module_t *module)
{
  return module->enabled && !_module_is_default_or_forced_enabled(module)
         && !_module_params_are_default(module);
}

/**
 * @brief Filter: disabled modules that still need history entries.
 */
static gboolean _compress_disabled_with_history(dt_iop_module_t *module)
{
  return !module->enabled
         && (module->default_enabled || module->workflow_enabled || _module_has_nondefault_internal_params(module));
}

/**
 * @brief Rebuild history from current pipeline state.
 *
 * Creates a compact history snapshot and optionally writes it to DB.
 *
 * @param dev Develop context.
 * @param write_history Whether to write to DB/XMP after compression.
 */
static void _dt_dev_history_compress_internal(dt_develop_t *dev, const gboolean write_history)
{
  // Rebuild the history list under lock, but run expensive cross-subsystem
  // operations (history->modules sync, optional DB write) after releasing it.
  // This keeps history_mutex hold time short and avoids lock-order contention
  // with GUI/pipeline users touching masks/pixelpipe.
  dt_pthread_rwlock_wrlock(&dev->history_mutex);

  // Cleanup old history
  dt_dev_history_free_history(dev);

  // Rebuild an history from current pipeline.
  // First: modules enabled by default or forced enabled for technical reasons
  _dev_history_add_filtered(dev, _compress_enabled_default_or_forced);

  // Second: modules enabled by user
  // 2.1 : start with modules that still have default params,
  _dev_history_add_filtered(dev, _compress_enabled_user_default_params);

  // 2.2 : then modules that are set to non-default
  _dev_history_add_filtered(dev, _compress_enabled_user_nondefault_params);

  // Third: disabled modules that have history because they were enabled by default or
  // because their internal params (including blendops) differ from defaults. Maybe users
  // want to re-enable them later, or it's modules enabled by default that were manually disabled.
  // Put them the end of the history, so user can truncate it after the last enabled item
  // to get rid of disabled history if needed.
  _dev_history_add_filtered(dev, _compress_disabled_with_history);

  dt_dev_set_history_end_ext(dev, g_list_length(dev->history));
  dt_pthread_rwlock_unlock(&dev->history_mutex);

  if(dt_gui_get_global() && dev->gui_attached) dt_gui_freeze_begin();
  dt_pthread_rwlock_wrlock(&dev->history_mutex);
  dt_dev_pop_history_items_ext(dev);
  dt_pthread_rwlock_unlock(&dev->history_mutex);
  if(dev->gui_attached) dt_dev_get_thumbnail_size(dev);
  if(dt_gui_get_global() && dev->gui_attached) dt_gui_freeze_end();
  if(write_history)
  {
    dt_pthread_rwlock_rdlock(&dev->history_mutex);
    dt_dev_write_history_ext(dev, dev->image_storage.id);
    dt_pthread_rwlock_unlock(&dev->history_mutex);
  }
}

void dt_dev_history_compress_ext(dt_develop_t *dev, gboolean write_history)
{
  _dt_dev_history_compress_internal(dev, write_history);
}

void dt_dev_history_compress(dt_develop_t *dev)
{
  _dt_dev_history_compress_internal(dev, TRUE);
}

void dt_dev_history_truncate(dt_develop_t *dev, const int32_t imgid)
{
  dt_pthread_rwlock_wrlock(&dev->history_mutex);

  // Remove tail entries (num >= end).
  // history_end is a cursor expressed in "number of applied items" terms:
  // - keep items [0..history_end-1]
  // - remove items [history_end..]
  GList *link = g_list_nth(dev->history, dt_dev_get_history_end_ext(dev));
  while(link)
  {
    GList *next = g_list_next(link);
    const dt_dev_history_item_t *h = (const dt_dev_history_item_t *)link->data;
    if(dt_supervisor_active() && h && h->module)
      dt_supervisor_history(DT_SV_DELETE, h->hash, h->module->op, h->module->multi_priority,
                            h->module->multi_name, h->module->iop_order, h->num,
                            dev->image_storage.id, h->enabled, h->module, h->params, h->blend_params, h->forms);
    dt_dev_free_history_item(link->data);
    dev->history = g_list_delete_link(dev->history, link);
    link = next;
  }

  dt_pthread_rwlock_unlock(&dev->history_mutex);

  // Re-apply history and resync iop order from the truncated stack.
  if(dt_gui_get_global() && dev->gui_attached) dt_gui_freeze_begin();
  dt_pthread_rwlock_wrlock(&dev->history_mutex);
  dt_dev_pop_history_items_ext(dev);
  dt_pthread_rwlock_unlock(&dev->history_mutex);
  if(dev->gui_attached) dt_dev_get_thumbnail_size(dev);
  if(dt_gui_get_global() && dev->gui_attached) dt_gui_freeze_end();
  dt_pthread_rwlock_rdlock(&dev->history_mutex);
  dt_dev_write_history_ext(dev, imgid);
  dt_pthread_rwlock_unlock(&dev->history_mutex);
}

void dt_dev_history_compress_or_truncate(dt_develop_t *dev) REQUIRES_SHARED(dev->history_mutex)
{
  if(dt_dev_get_history_end_ext(dev) == g_list_length(dev->history))
    dt_dev_history_compress(dev);
  else
    dt_dev_history_truncate(dev, dev->image_storage.id);
}


/**
 * @brief Detect and handle module instances that exist in iop list but not in history.
 *
 * @param dev Develop context.
 * @param _iop_list Pointer to module list to mutate.
 * @param history_list History list.
 * @return 0 on success, non-zero on error.
 */
static int _check_deleted_instances(dt_develop_t *dev, GList **_iop_list, GList *history_list,
                                    GList **removed_gui_modules)
{
  GList *iop_list = *_iop_list;
  int deleted_module_found = 0;

  // we will check on dev->iop if there's a module that is not in history
  GList *modules = iop_list;
  while(modules)
  {
    dt_iop_module_t *mod = (dt_iop_module_t *)modules->data;
    if(IS_NULL_PTR(mod)) continue;

    int delete_module = 0;

    // base modules are a special case
    // most base modules won't be in history and must not be deleted
    // but the user may have deleted a base instance of a multi-instance module
    // and then undo and redo, so we will end up with two entries in dev->iop
    // with multi_priority == 0, this can't happen and the extra one must be deleted
    // dev->iop is sorted by (priority, multi_priority DESC), so if the next one is
    // a base instance too, one must be deleted
    if(mod->multi_priority == 0)
    {
      GList *modules_next = g_list_next(modules);
      if(modules_next)
      {
        dt_iop_module_t *mod_next = (dt_iop_module_t *)modules_next->data;
        if(strcmp(mod_next->op, mod->op) == 0 && mod_next->multi_priority == 0)
        {
          // is the same one, check which one must be deleted
          const int mod_in_history = (dt_dev_history_get_first_item_by_module(history_list, mod) != NULL);
          const int mod_next_in_history = (dt_dev_history_get_first_item_by_module(history_list, mod_next) != NULL);

          // current is in history and next is not, delete next
          if(mod_in_history && !mod_next_in_history)
          {
            mod = mod_next;
            modules = modules_next;
            delete_module = 1;
          }
          // current is not in history and next is, delete current
          else if(!mod_in_history && mod_next_in_history)
          {
            delete_module = 1;
          }
          else
          {
            if(mod_in_history && mod_next_in_history)
              fprintf(
                  stderr,
                  "[_check_deleted_instances] found duplicate module %s %s (%i) and %s %s (%i) both in history\n",
                  mod->op, mod->multi_name, mod->multi_priority, mod_next->op, mod_next->multi_name,
                  mod_next->multi_priority);
            else
              fprintf(
                  stderr,
                  "[_check_deleted_instances] found duplicate module %s %s (%i) and %s %s (%i) none in history\n",
                  mod->op, mod->multi_name, mod->multi_priority, mod_next->op, mod_next->multi_name,
                  mod_next->multi_priority);
          }
        }
      }
    }
    // this is a regular multi-instance and must be in history
    else
    {
      delete_module = (dt_dev_history_get_first_item_by_module(history_list, mod) == NULL);
    }

    // if module is not in history we delete it
    if(delete_module && mod)
    {
      deleted_module_found = 1;

      iop_list = g_list_delete_link(iop_list, modules);

      // remove the module reference from all snapshots
      dt_undo_iterate_internal(dt_undo_get_global(), DT_UNDO_HISTORY, mod, &_history_invalidate_cb);

      // don't delete the module, a pipe may still need it
      dev->alliop = g_list_append(dev->alliop, mod);

      // Its widgets used to be destroyed RIGHT HERE, under history_mutex as writer --
      // GTK teardown inside the engine lock. The caller collects the removed instances
      // and destroys their widgets after the lock is released; the module is already
      // unlinked from the iop list and parked in alliop, so nothing re-touches it in
      // the meantime.
      if(removed_gui_modules)
        *removed_gui_modules = g_list_append(*removed_gui_modules, mod);

      // and reset the list
      modules = iop_list;
      continue;
    }

    modules = g_list_next(modules);
  }
  if(deleted_module_found) iop_list = g_list_sort(iop_list, dt_sort_iop_by_order);

  *_iop_list = iop_list;

  return deleted_module_found;
}

/**
 * @brief Resync module multi_priority values from history.
 *
 * @param history_list History list.
 * @return 1 if changes were made, 0 otherwise.
 */
static int _rebuild_multi_priority(GList *history_list)
{
  int changed = 0;
  for(const GList *history = history_list; history; history = g_list_next(history))
  {
    dt_dev_history_item_t *hitem = (dt_dev_history_item_t *)history->data;

    // if multi_priority is different in history and dev->iop
    // we keep the history version
    if(hitem->module && hitem->module->multi_priority != hitem->multi_priority)
    {
      dt_iop_update_multi_priority(hitem->module, hitem->multi_priority);
      changed = 1;
    }
  }
  return changed;
}

/**
 * @brief Rebind history items to a module instance after recreation.
 *
 * @param hist History list.
 * @param module Module instance.
 * @param multi_priority Instance priority to match.
 */
static void _reset_module_instance(GList *hist, dt_iop_module_t *module, int multi_priority)
{
  for(; hist; hist = g_list_next(hist))
  {
    dt_dev_history_item_t *hit = (dt_dev_history_item_t *)hist->data;

    if(IS_NULL_PTR(hit->module) && strcmp(hit->op_name, module->op) == 0 && hit->multi_priority == multi_priority)
    {
      hit->module = module;
    }
  }
}

/**
 * @brief Undo iterator callback to fix module pointers in snapshots.
 *
 * @param user_data Callback data (struct _cb_data).
 * @param type Undo record type.
 * @param data Undo record payload.
 */
static void _undo_items_cb(gpointer user_data, dt_undo_type_t type, dt_undo_data_t data)
{
  struct _cb_data *udata = (struct _cb_data *)user_data;
  dt_undo_history_t *hdata = (dt_undo_history_t *)data;
  _reset_module_instance(hdata->after_snapshot, udata->module, udata->multi_priority);
}

/**
 * @brief Recreate missing module instances referenced by history.
 *
 * This is used during undo/redo when history refers to modules that
 * were deleted from the live module list.
 *
 * @param _iop_list Pointer to module list to mutate.
 * @param history_list History list.
 * @return 1 if changes were made, 0 otherwise.
 */
static int _create_deleted_modules(GList **_iop_list, GList *history_list)
{
  GList *iop_list = *_iop_list;
  int changed = 0;
  gboolean done = FALSE;

  GList *l = history_list;
  while(l)
  {
    GList *next = g_list_next(l);
    dt_dev_history_item_t *hitem = (dt_dev_history_item_t *)l->data;

    // this fixes the duplicate module when undo: hitem->multi_priority = 0;
    if(IS_NULL_PTR(hitem->module))
    {
      changed = 1;

      const dt_iop_module_t *base_module = dt_iop_get_module_from_list(iop_list, hitem->op_name);
      if(IS_NULL_PTR(base_module))
      {
        fprintf(stderr, "[_create_deleted_modules] can't find base module for %s\n", hitem->op_name);
        return changed;
      }

      // from there we create a new module for this base instance. The goal is to do a very minimal setup of the
      // new module to be able to write the history items. From there we reload the whole history back and this
      // will recreate the proper module instances.
      dt_iop_module_t *module = (dt_iop_module_t *)calloc(1, sizeof(dt_iop_module_t));
      if(dt_iop_load_module(module, base_module->so, base_module->dev))
      {
        return changed;
      }
      module->instance = base_module->instance;

      // adjust the multi_name of the new module
      g_strlcpy(module->multi_name, hitem->multi_name, sizeof(module->multi_name));
      dt_iop_update_multi_priority(module, hitem->multi_priority);
      module->iop_order = hitem->iop_order;

      // we insert this module into dev->iop
      iop_list = g_list_insert_sorted(iop_list, module, dt_sort_iop_by_order);

      // if not already done, set the module to all others same instance
      if(!done)
      {
        _reset_module_instance(history_list, module, hitem->multi_priority);

        // and do that also in the undo/redo lists
        struct _cb_data udata = { module, hitem->multi_priority };
        dt_undo_iterate_internal(dt_undo_get_global(), DT_UNDO_HISTORY, &udata, &_undo_items_cb);
        done = TRUE;
      }

      hitem->module = module;
    }
    l = next;
  }

  *_iop_list = iop_list;

  return changed;
}


// returns 1 if the topology of the pipe has changed, aka it needs a full rebuild
// 0 means only internal parameters of pipe nodes have change, so it's a mere resync
int dt_dev_history_refresh_nodes_ext(dt_develop_t *dev, GList **iop, GList *history,
                                     GList **removed_gui_modules)
{
  GList *iop_list = *iop;

  // topology has changed?
  int pipe_remove = 0;

  // we have to check if multi_priority has changed since history was saved
  // we will adjust it here
  if(_rebuild_multi_priority(history))
  {
    pipe_remove = 1;
    iop_list = g_list_sort(iop_list, dt_sort_iop_by_order);
  }

  // check if this undo a delete module and re-create it
  if(_create_deleted_modules(&iop_list, history))
    pipe_remove = 1;

  // check if this is a redo of a delete module or an undo of an add module
  if(_check_deleted_instances(dev, &iop_list, history, removed_gui_modules))
    pipe_remove = 1;

  *iop = iop_list;

  // if topology has changed, we need to reorder modules in GUI
  if(pipe_remove) dt_dev_signal_modules_moved(dev);

  return pipe_remove;
}


/* ---------------------------------------------------------------------------------------------------
 * Out-of-history transient param channel (see dev_history.h).
 *
 * Thread-safety: the slot is guarded by `dev->transient_params_mutex`. Writers (GUI/worker thread)
 * `_set`/`_clear`; the pipeline reader (`_get`) copies out under the same lock and never dereferences
 * the publishing module. The published payload is a plain byte copy of the module params struct, so the
 * pipeline never touches GUI-owned `module->params`.
 * ------------------------------------------------------------------------------------------------- */

void dt_dev_transient_params_set(dt_iop_module_t *module, const void *params, const size_t params_size,
                                 const void *blend_params, const size_t blend_size, const gboolean key_by_serial)
{
  if(IS_NULL_PTR(module) || IS_NULL_PTR(module->dev) || IS_NULL_PTR(params) || params_size == 0) return;
  dt_develop_t *dev = module->dev;

  dt_pthread_mutex_lock(&dev->transient_params_mutex);

  if(dev->transient_params.params_size != (int32_t)params_size)
  {
    dt_free(dev->transient_params.params);
    dev->transient_params.params = g_malloc0(params_size);
    dev->transient_params.params_size = (int32_t)params_size;
  }
  if(!IS_NULL_PTR(dev->transient_params.params))
    memcpy(dev->transient_params.params, params, params_size);

  if(!IS_NULL_PTR(blend_params) && blend_size > 0)
  {
    if(dev->transient_params.blend_size != (int32_t)blend_size)
    {
      dt_free(dev->transient_params.blend_params);
      dev->transient_params.blend_params = g_malloc0(blend_size);
      dev->transient_params.blend_size = (int32_t)blend_size;
    }
    if(!IS_NULL_PTR(dev->transient_params.blend_params))
      memcpy(dev->transient_params.blend_params, blend_params, blend_size);
  }
  else
  {
    dt_free(dev->transient_params.blend_params);
    dev->transient_params.blend_size = 0;
  }

  dev->transient_params.module = module;
  dev->transient_params.serial++;
  dev->transient_params.key_by_serial = key_by_serial;

  dt_pthread_mutex_unlock(&dev->transient_params_mutex);

  /* Intentionally does NOT trigger a pipe recompute. The caller flags the pipe the way that fits its
   * use case: a realtime module (drawlayer) raises DT_DEV_PIPE_TOP_CHANGED on the main pipe for a fast
   * focused-piece resync, while a geometry-changing edit (crop/ashift) drives a full
   * dt_dev_pixelpipe_resync_history_all() so every pipe (main, preview, virtual) replans ROI/formats.
   * Auto-triggering here too would route those edits through the partial focused-piece resync as well
   * and race the full one (garbled geometry on warm re-edits). */
}

void dt_dev_transient_params_clear(dt_iop_module_t *module)
{
  if(IS_NULL_PTR(module) || IS_NULL_PTR(module->dev)) return;
  dt_develop_t *dev = module->dev;

  dt_pthread_mutex_lock(&dev->transient_params_mutex);
  if(dev->transient_params.module == module)
  {
    dt_free(dev->transient_params.params);
    dev->transient_params.params_size = 0;
    dt_free(dev->transient_params.blend_params);
    dev->transient_params.blend_size = 0;
    dev->transient_params.module = NULL;
    dev->transient_params.serial++;
  }
  dt_pthread_mutex_unlock(&dev->transient_params_mutex);

  /* As with _set, the caller is responsible for re-triggering the pipe (resync / history commit) so it
   * re-commits the focused module's piece from history instead of the dropped transient snapshot. */
}

gboolean dt_dev_transient_params_get(dt_develop_t *dev, const dt_iop_module_t *module,
                                     void *out_params, const size_t out_params_size,
                                     void *out_blend, const size_t out_blend_size, gboolean *out_has_blend,
                                     uint64_t *out_serial)
{
  if(!IS_NULL_PTR(out_has_blend)) *out_has_blend = FALSE;
  if(!IS_NULL_PTR(out_serial)) *out_serial = 0;
  if(IS_NULL_PTR(dev) || IS_NULL_PTR(module) || IS_NULL_PTR(out_params) || out_params_size == 0) return FALSE;

  gboolean ok = FALSE;
  dt_pthread_mutex_lock(&dev->transient_params_mutex);
  if(dev->transient_params.module == module && !IS_NULL_PTR(dev->transient_params.params)
     && dev->transient_params.params_size == (int32_t)out_params_size)
  {
    memcpy(out_params, dev->transient_params.params, out_params_size);
    /* Fetched under the SAME lock as the blob it describes. Read separately, a publish landing
     * in between would pair a serial with params it does not describe -- and since the serial is
     * what advances the piece's cache identity, that pairing is a silently missed render. */
    if(!IS_NULL_PTR(out_serial))
      *out_serial = dev->transient_params.key_by_serial ? dev->transient_params.serial : 0;
    ok = TRUE;

    if(!IS_NULL_PTR(out_blend) && out_blend_size > 0 && !IS_NULL_PTR(dev->transient_params.blend_params)
       && dev->transient_params.blend_size == (int32_t)out_blend_size)
    {
      memcpy(out_blend, dev->transient_params.blend_params, out_blend_size);
      if(!IS_NULL_PTR(out_has_blend)) *out_has_blend = TRUE;
    }
  }
  dt_pthread_mutex_unlock(&dev->transient_params_mutex);
  return ok;
}

gboolean dt_dev_transient_params_active(dt_develop_t *dev, const dt_iop_module_t *module)
{
  if(IS_NULL_PTR(dev) || IS_NULL_PTR(module)) return FALSE;
  dt_pthread_mutex_lock(&dev->transient_params_mutex);
  const gboolean active = (dev->transient_params.module == module);
  dt_pthread_mutex_unlock(&dev->transient_params_mutex);
  return active;
}

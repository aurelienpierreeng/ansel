/*
    This file is part of Ansel,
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

#include "develop/imageop_gui.h"
#include "widgets/widget_settings.h"
#include "develop/dev_history_gui.h"

#include "common/conf.h"
#include "develop/blend_gui.h"
#include "develop/dev_history.h"
#include "develop/gui_throttle.h"
#include "develop/develop.h"
#include "develop/imageop.h"
#include "develop/masks_gui.h"
#include "develop/pixelpipe_hb.h"
#include "system/macros.h"
#include "widgets/bauhaus.h"

#include <gtk/gtk.h>

/* The module widgets after a backend history reload. */
static void _history_gui_refresh(dt_develop_t *dev)
{
  if(!dev->gui_attached) return;

  // Match the live module instances to the reloaded history before touching GTK.
  // This loop may remove obsolete instances or expose instances newly created
  // while reading a style/history from the database.
  GList *removed = NULL;
  dt_pthread_rwlock_wrlock(&dev->history_mutex);
  dt_dev_history_refresh_nodes_ext(dev, &dev->iop, dev->history, &removed);
  dt_pthread_rwlock_unlock(&dev->history_mutex);

  dt_gui_freeze_begin();

  // Destroy the widgets of the instances the reconciliation removed -- AFTER the lock,
  // which is the point of the removed-list protocol (see dev_history.h); the modules are
  // parked in dev->alliop and already unlinked, so nothing else touches them.
  for(GList *l = removed; l; l = g_list_next(l))
  {
    dt_iop_module_t *mod = (dt_iop_module_t *)l->data;
    if(dev->gui_module == mod) dt_iop_request_focus(NULL);
    if(!dt_iop_is_hidden(mod) && mod->gui && mod->gui->expander)
    {
      // hide first to avoid a burst of gtk critical warnings from the live container
      gtk_widget_hide(mod->gui->expander);
      // frees mod->gui and destroys the whole expander/header/widget tree itself
      dt_iop_gui_cleanup_module(mod);
    }
  }
  g_list_free(removed);

  for(GList *module = g_list_first(dev->iop); module; module = g_list_next(module))
  {
    dt_iop_module_t *mod = (dt_iop_module_t *)(module->data);

    // History reload is backend-only and creates new multi-instances without
    // GTK state. Attach every missing GUI here, after releasing history_mutex,
    // so styles and global history actions expose their complete module set.
    if(!dt_iop_is_hidden(mod) && (IS_NULL_PTR(mod->gui) || IS_NULL_PTR(mod->gui->expander)))
    {
      // a backend-created instance has no gui struct at all -- that IS "never initialised"
      if(IS_NULL_PTR(mod->gui) || IS_NULL_PTR(mod->gui->widget)) dt_iop_gui_init(mod);
      dt_iop_gui_set_expander(mod);
    }

    // Parameters, enabled state, headers and blending controls may all have
    // changed, therefore refresh every module rather than only history entries.
    dt_iop_gui_update(mod);
  }

  dt_dev_masks_list_change(dev);
  dt_gui_freeze_end();

  dt_dev_signal_modules_moved(dev);
}

/* Undoing an edit also undoes what the user was LOOKING at: the recorded mask-edit view for the
 * focused module. Undo and redo refresh the widgets here rather than through
 * dt_dev_history_gui_update(), because they keep a shape creation session armed. */
static void _undo_restore_gui(dt_develop_t *dev, const int mask_edit_mode,
                              const int request_mask_display)
{
  _history_gui_refresh(dev);

  dt_iop_module_t *module = dev->gui_module;
  if(IS_NULL_PTR(module)) return;

  // Changing the edit mode would end an armed creation session.
  if(IS_NULL_PTR(dev->form_gui) || !dev->form_gui->creation)
    dt_masks_set_edit_mode(module, mask_edit_mode);
  module->request_mask_display = request_mask_display;

  dt_iop_gui_update_blendif(module);
  dt_iop_gui_blend_data_t *bd = module->gui ? (dt_iop_gui_blend_data_t *)module->gui->blend_data : NULL;
  if(bd)
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(bd->showmask),
                                 request_mask_display == DT_DEV_PIXELPIPE_DISPLAY_MASK);
}

void dt_dev_history_gui_update(dt_develop_t *dev)
{
  // A history reload is an edit made off the canvas: it ends a shape creation session, as Esc does.
  if(dev->gui_attached) dt_masks_form_exit_creation(NULL, dev->form_gui);
  _history_gui_refresh(dev);
}
/* ---------------------------------------------------------------------------------------
 * Throttling the history commit, at the one place every widget already goes through.
 *
 * A history commit is not cheap: it records an undo step, takes history_mutex as writer,
 * rehashes the whole history, writes the image cache, rebuilds the masks list, schedules a
 * DB+XMP write, and finally tells the pipes their history changed -- which, unless the commit
 * changes only a module's params, also raises their `shutdown` atomic, so the worker abandons
 * the frame it is rendering. Running that per step of a slider drag or a combobox scroll blocks
 * the GUI thread often enough that the widget cannot even repaint its own value.
 *
 * Widgets used to dodge that by deferring their own `value-changed` emission through
 * gui_throttle (bauhaus, and a copy of the same dance in nine curve modules). That put the
 * policy in every widget that wanted it and left every other widget without it. The commit
 * is deferred here instead, where all of them already arrive.
 *
 * TWO RULES, and the difference between them matters:
 *
 * 1. NOTHING IS MERGED. A tempting optimisation is to collapse pending requests into one
 *    carrying the union of their flags; do not. Drawn masks, raster masks, module
 *    enable/disable, the mask manager and plain parameter edits each commit differently, and
 *    any merging rule is somewhere to silently drop one of them. The queue is FIFO and every
 *    distinct request is kept, in order.
 *
 * 2. A REPEAT OF THE PENDING TAIL IS NOT A NEW REQUEST. If the last thing queued is already
 *    "commit `module`, enable=`enable`, switched=`switched`" and that is exactly what is being
 *    asked for again, there is nothing to add: the queued request reads module->params when it
 *    drains, so it necessarily commits the newest value. This is consecutive-duplicate
 *    suppression against the TAIL only -- never a search of the queue, never a combination of
 *    two different requests -- so ordering is exactly preserved. It is what keeps a 300-tick
 *    scroll from queueing 300 commits, which is the whole point: a transient intermediate value
 *    of an ongoing gesture is not a history event.
 *
 * This is a batching window, not a debounce: the timer is armed by the first request and is
 * NOT re-armed by the ones that follow, so a sustained drag keeps committing once per window
 * instead of freezing until the user stops moving.
 *
 * A request made from a user event at least the user's timeout (processing/timeout) after the
 * previous one is `switched`, whatever the event: the state it replaces stayed on screen, and the
 * pipes keep its outputs (dt_dev_pixelpipe_t.keep_outputs), since going back is the likely next
 * step. A request closer to the previous one belongs to a stream -- a drag, a held key, a scroll
 * -- whose states do not come back: only the state the stream started from is kept. A request
 * made outside any event (a timer, an idle, a picker) carries no pace of the user's to judge,
 * and is not switched. See doc/pipeline-cache.md.
 *
 * dt_dev_add_history_item_ext() is NOT throttled and never was. Anything that must land
 * before the next statement (bulk history loads, style application, image duplication)
 * already goes through it.
 *
 * GUI thread only, like the commit path it serves ("always called from GUI controls" below),
 * hence no lock -- same contract as gui_throttle's own queue.
 */

typedef struct dt_dev_pending_commit_t
{
  dt_develop_t *dev;
  dt_iop_module_t *module;
  gboolean enable;
  gboolean switched;
} dt_dev_pending_commit_t;

static GQueue _pending_commits = G_QUEUE_INIT;
static guint _pending_commit_source = 0;
static guint32 _last_request_time = 0;

/* ---------------------------------------------------------------------------------------
 * The steps of a slider or curve gesture are not committed at all.
 *
 * Each step is published to the transient slot (dt_dev_transient_params_set()) and both pipes
 * are flagged TOP_CHANGED, so _sync_focused_in_place() re-commits the one piece from the slot:
 * the image and the scopes follow the gesture while the history, the undo list, the database
 * and the sidecar do not move. The edit is committed once the gesture settles: when a mouse
 * button comes up, anywhere, which ends a drag, or DT_DEV_HISTORY_SETTLE_MS after its last
 * step with no button down, which ends a scroll or a held key. One history item, one undo step.
 *
 * A gesture is an edit made from an event sent to a bauhaus slider or to its popup, or to a
 * widget carrying DT_DEV_HISTORY_GESTURE_WIDGET, a curve's graph; for a key, to the widget
 * that has the focus; for the wheel, also to a widget carrying
 * DT_DEV_HISTORY_SCROLL_GESTURE_WIDGET, the darkroom's image, which the wheel on a shape is sent
 * to as well. The drag of a shape is a gesture too, made of the steps views/darkroom.c takes on
 * each motion while dt_masks_gui_is_dragging(), and never switched. The forms such a gesture moves
 * are not in the slot: each resync keys and renders the pieces from the forms of its moment
 * (dt_dev_pixelpipe_t.forms). An edit the slot cannot show (dt_dev_history_can_defer_commit()) is
 * queued like any other.
 *
 * Order is kept as in the queue. The settling edit lands after what was queued before it, and
 * anything asked for after it lands after it: it is committed first. So is anything that
 * changes the history by another path: dt_dev_undo_start_record() settles it, and undo and
 * redo flush (gui/actions/edit.c). So does the focus leaving the module (dt_iop_request_focus()):
 * the slot is rendered for the focused module only.
 * --------------------------------------------------------------------------------------- */

#define DT_DEV_HISTORY_SETTLE_MS 500

// The settling edit: module is NULL when there is none. `switched` is not used.
static dt_dev_pending_commit_t _settling = { NULL, NULL, FALSE, FALSE };
// DT_DEV_HISTORY_SETTLE_MS after its last step or the last look at a button still down, or an
// idle once a button came up.
static guint _settling_source = 0;
// The next look at the renders a gesture has left behind: see _cut_stale_runs().
static guint _stale_source = 0;


static gboolean _drain_pending_commits(gpointer user_data)
{
  (void)user_data;

  _pending_commit_source = 0;

  // Detach the queue before draining: a commit can trigger another one (a module reacting in
  // post_history_commit), which would push onto the queue we are iterating.
  GQueue ready = G_QUEUE_INIT;
  ready.head = _pending_commits.head;
  ready.tail = _pending_commits.tail;
  ready.length = _pending_commits.length;
  g_queue_init(&_pending_commits);

  while(!g_queue_is_empty(&ready))
  {
    dt_dev_pending_commit_t *request = (dt_dev_pending_commit_t *)g_queue_pop_head(&ready);
    dt_dev_history_commit_item_now(request->dev, request->module, request->enable, request->switched);
    dt_free(request);
  }

  return G_SOURCE_REMOVE;
}

// The pause between two states: the "Pipe recompute timeout" preference, or its default when it
// is 0, which turns batching off and not the pause.
static guint32 _pause_ms(void)
{
  const guint user_timeout_ms = dt_gui_throttle_get_user_timeout_ms();
  return user_timeout_ms ? user_timeout_ms : (guint32)MAX(dt_confgen_get_int("processing/timeout", DT_DEFAULT), 0);
}

// Whether the commit requested now is `switched` (see above). Timed by the events, whose times
// stay spaced by a key's repeat period however late the main loop reads them; they are in ms and
// wrap, hence the unsigned difference. A timeout of 0 turns batching off, not the pause between
// two states: the pause is then the preference's default. Records the request's time: call it
// once per request.
static gboolean _request_is_switch(void)
{
  GdkEvent *event = gtk_get_current_event();
  const guint32 event_time = IS_NULL_PTR(event) ? GDK_CURRENT_TIME : gdk_event_get_time(event);
  g_clear_pointer(&event, gdk_event_free);
  if(event_time == GDK_CURRENT_TIME) return FALSE;

  const guint32 elapsed_ms = event_time - _last_request_time;
  _last_request_time = event_time;
  return elapsed_ms >= _pause_ms();
}

// The queue's half of dt_dev_history_flush_pending_commits().
static void _flush_queue(dt_develop_t *dev)
{
  // Run them, do not drop them: a pending request IS the user's last edit, and dropping it
  // would lose the value they left a slider on. Callers invoke this while `dev` is still
  // whole -- before any pipe node, iop or history teardown -- so committing here is safe,
  // and it is the only moment at which it still is. A request draining after teardown is the
  // race CLAUDE.md documents, which corrupts the heap and crashes somewhere unrelated.
  if(_pending_commit_source)
  {
    g_source_remove(_pending_commit_source);
    _pending_commit_source = 0;
  }

  GList *iter = _pending_commits.head;
  while(iter)
  {
    GList *next = g_list_next(iter);
    dt_dev_pending_commit_t *request = (dt_dev_pending_commit_t *)iter->data;
    if(IS_NULL_PTR(dev) || request->dev == dev)
    {
      g_queue_delete_link(&_pending_commits, iter);
      dt_dev_history_commit_item_now(request->dev, request->module, request->enable, request->switched);
      dt_free(request);
    }
    iter = next;
  }

  // Something else's requests may remain (another dev): give them their timer back.
  if(!g_queue_is_empty(&_pending_commits))
  {
    const guint timeout_ms = dt_gui_throttle_get_timeout_ms();
    if(timeout_ms > 0) _pending_commit_source = g_timeout_add(timeout_ms, _drain_pending_commits, NULL);
    else _drain_pending_commits(NULL);
  }
}

// Whether the event being handled moves a slider or a curve (see the gesture comment above).
static gboolean _request_is_gesture(void)
{
  GdkEvent *event = gtk_get_current_event();
  if(IS_NULL_PTR(event)) return FALSE;
  GtkWidget *widget = gtk_get_event_widget(event);
  const gboolean scroll = event->type == GDK_SCROLL;
  gdk_event_free(event);
  // A key event is sent to the toplevel, which hands it to the widget that has the focus.
  if(GTK_IS_WINDOW(widget)) widget = gtk_window_get_focus(GTK_WINDOW(widget));
  if(IS_NULL_PTR(widget)) return FALSE;

  const dt_bauhaus_t *bauhaus = dt_bauhaus_get_global();
  const dt_bauhaus_widget_t *slider = NULL;
  if(widget == bauhaus->popup_area)
    slider = bauhaus->current;
  else if(DT_IS_BAUHAUS_WIDGET(widget))
    slider = DT_BAUHAUS_WIDGET(widget);
  return (!IS_NULL_PTR(slider) && slider->type == DT_BAUHAUS_SLIDER)
         || g_object_get_data(G_OBJECT(widget), DT_DEV_HISTORY_GESTURE_WIDGET)
         || (scroll && g_object_get_data(G_OBJECT(widget), DT_DEV_HISTORY_SCROLL_GESTURE_WIDGET));
}

/* The settling edit lands. Committed before the slot is dropped: the other order leaves a moment
 * with neither, in which a resync would render the state the gesture started from. The pipes are
 * flagged once more after, so that their last resync comes from history and not from a slot that
 * is gone. A commit can start the next gesture (a module reacting in post_history_commit), which
 * then holds the slot. */
static void _commit_settling(void)
{
  if(_settling_source)
  {
    g_source_remove(_settling_source);
    _settling_source = 0;
  }
  if(_stale_source)
  {
    g_source_remove(_stale_source);
    _stale_source = 0;
  }
  if(IS_NULL_PTR(_settling.module)) return;

  // Emptied before the commit, whose dt_dev_undo_start_record() settles again.
  const dt_dev_pending_commit_t settled = _settling;
  _settling.module = NULL;
  dt_dev_history_commit_item_now(settled.dev, settled.module, settled.enable, FALSE);

  if(IS_NULL_PTR(_settling.module)) dt_dev_transient_params_clear(settled.module);
  dt_dev_pixelpipe_or_changed(settled.dev->preview_pipe, DT_DEV_PIPE_TOP_CHANGED);
  dt_dev_pixelpipe_or_changed(settled.dev->pipe, DT_DEV_PIPE_TOP_CHANGED);
}

/* A mouse button still down is a drag held still, or one whose release went to another
 * application: the edit waits for the button, which is looked at again DT_DEV_HISTORY_SETTLE_MS
 * later. Read from the device, since the drag sends no event while it is held still. */
static gboolean _settle_now(gpointer user_data)
{
  GdkDevice *pointer = gdk_seat_get_pointer(gdk_display_get_default_seat(gdk_display_get_default()));
  GdkModifierType state = 0;
  if(!IS_NULL_PTR(pointer)) gdk_device_get_state(pointer, gdk_get_default_root_window(), NULL, &state);

  _settling_source = (state & (GDK_BUTTON1_MASK | GDK_BUTTON2_MASK | GDK_BUTTON3_MASK))
                         ? g_timeout_add(DT_DEV_HISTORY_SETTLE_MS, _settle_now, NULL)
                         : 0;
  if(!_settling_source) _commit_settling();
  return G_SOURCE_REMOVE;
}

/* A step of a slider or curve gesture: shown now from the transient slot, committed when the
 * gesture settles. A step taken after a pause replaces a state left on screen: as its commit
 * would have (dt_dev_history_commit_item_now()), it keeps that state's outputs and aborts the run
 * in flight. Any other step lets the run in flight finish, and the next run renders it. */
/* The steps of a gesture let the render in flight finish, which shows the image while it moves. A
 * render that has gone on for the "Pipe recompute timeout" while a later step waits is cut, as a
 * switch would, so that the pipe renders that step: a render shorter than the timeout always
 * finishes, and one longer does not keep the gesture's last state waiting behind a state it has
 * left. A render that began after the last step has no change pending and is left alone. Checked
 * at each step, and again once the youngest render to cut reaches the timeout. */
static gboolean _cut_stale_runs(gpointer user_data)
{
  (void)user_data;
  _stale_source = 0;
  if(IS_NULL_PTR(_settling.module)) return G_SOURCE_REMOVE;

  const gint64 timeout_us = (gint64)_pause_ms() * 1000;
  const gint64 now_us = g_get_monotonic_time();
  gint64 wait_us = G_MAXINT64;
  dt_dev_pixelpipe_t *pipes[2] = { _settling.dev->preview_pipe, _settling.dev->pipe };
  for(int i = 0; i < 2; i++)
  {
    if(!pipes[i]->processing || dt_dev_pixelpipe_get_changed(pipes[i]) == DT_DEV_PIPE_UNCHANGED) continue;
    const gint64 age_us = now_us - (gint64)dt_atomic_get_uint64(&pipes[i]->processing_since);
    if(age_us >= timeout_us)
      dt_atomic_set_int(&pipes[i]->shutdown, TRUE);
    else
      wait_us = MIN(wait_us, timeout_us - age_us);
  }
  if(wait_us != G_MAXINT64) _stale_source = g_timeout_add((guint)((wait_us + 999) / 1000), _cut_stale_runs, NULL);
  return G_SOURCE_REMOVE;
}

static void _settle(dt_develop_t *dev, dt_iop_module_t *module, const gboolean enable)
{
  // A shape's drag is never switched: its states do not come back, even after a pause. The request
  // is still timed, so that the edit after the drag is judged against its last step.
  const gboolean switched = _request_is_switch() && !dt_masks_gui_is_dragging(dev->form_gui);

  // What was asked for before lands first: another settling edit, then the queue.
  if(_settling.dev != dev || _settling.module != module || _settling.enable != enable) _commit_settling();
  _flush_queue(dev);
  _settling = (dt_dev_pending_commit_t){ .dev = dev, .module = module, .enable = enable, .switched = FALSE };

  // Keyed by the params: a step back finds the render of the step it returns to, the commit the last.
  dt_dev_transient_params_set(module, module->params, (size_t)module->params_size, module->blend_params,
                              sizeof(dt_develop_blend_params_t), FALSE);
  // As the commit would, before the run: what the module derives into dev->proxy follows the GUI.
  if(!IS_NULL_PTR(module->commit_proxy)) module->commit_proxy(module);
  if(switched)
  {
    dt_dev_pixelpipe_or_changed(dev->preview_pipe, DT_DEV_PIPE_SWITCHED);
    dt_dev_pixelpipe_or_changed(dev->pipe, DT_DEV_PIPE_SWITCHED);
    dt_dev_pixelpipe_update_history_all(dev);
  }
  else
  {
    dt_dev_pixelpipe_or_changed(dev->preview_pipe, DT_DEV_PIPE_TOP_CHANGED);
    dt_dev_pixelpipe_or_changed(dev->pipe, DT_DEV_PIPE_TOP_CHANGED);
  }

  if(_stale_source) g_source_remove(_stale_source);
  _cut_stale_runs(NULL);

  // A step taken on a button coming up ends the gesture: _button_released() ran before the widget
  // took it, and found nothing settling or a source this one replaces.
  GdkEvent *event = gtk_get_current_event();
  const gboolean released = !IS_NULL_PTR(event) && event->type == GDK_BUTTON_RELEASE;
  if(!IS_NULL_PTR(event)) gdk_event_free(event);

  if(_settling_source) g_source_remove(_settling_source);
  _settling_source = released ? g_idle_add(_settle_now, NULL)
                              : g_timeout_add(DT_DEV_HISTORY_SETTLE_MS, _settle_now, NULL);
}

/* A mouse button coming up, on any widget, ends a drag. An emission hook rather than a handler:
 * a slider or a curve ends its drag by returning TRUE, which stops the event before any parent
 * sees it. The edit is committed from an idle, once the release is handled, since the widget's
 * own handler may still move the value. Installed by dt_dev_history_gui_init(). */
static gboolean _button_released(GSignalInvocationHint *hint, guint n_values, const GValue *values,
                                 gpointer user_data)
{
  if(!IS_NULL_PTR(_settling.module))
  {
    if(_settling_source) g_source_remove(_settling_source);
    _settling_source = g_idle_add(_settle_now, NULL);
  }
  return TRUE;
}

void dt_dev_history_settle_pending_edit(dt_develop_t *dev)
{
  if(IS_NULL_PTR(dev) || _settling.dev == dev) _commit_settling();
}

static void _queue_pending_commit(dt_develop_t *dev, dt_iop_module_t *module, const gboolean enable)
{
  const guint timeout_ms = dt_gui_throttle_get_timeout_ms();
  const gboolean switched = _request_is_switch();

  // A zero timeout means the user turned throttling off in the preferences (and is also what
  // a headless run gets, since nothing ever sets one there). Same call, same place, just now.
  if(timeout_ms == 0)
  {
    dt_dev_history_commit_item_now(dev, module, enable, switched);
    return;
  }

  // Rule 2 above: a repeat of what is already queued at the tail adds nothing.
  const dt_dev_pending_commit_t *tail = (const dt_dev_pending_commit_t *)_pending_commits.tail
                                        ? (const dt_dev_pending_commit_t *)_pending_commits.tail->data
                                        : NULL;
  if(!IS_NULL_PTR(tail) && tail->dev == dev && tail->module == module && tail->enable == enable
     && tail->switched == switched)
    return;

  dt_dev_pending_commit_t *queued = (dt_dev_pending_commit_t *)calloc(1, sizeof(*queued));
  if(IS_NULL_PTR(queued))
  {
    // Out of memory for a 24-byte record: commit now rather than lose the edit.
    dt_dev_history_commit_item_now(dev, module, enable, switched);
    return;
  }

  queued->dev = dev;
  queued->module = module;
  queued->enable = enable;
  queued->switched = switched;
  g_queue_push_tail(&_pending_commits, queued);

  if(!_pending_commit_source)
    _pending_commit_source = g_timeout_add(timeout_ms, _drain_pending_commits, NULL);
}

void dt_dev_history_commit_item_from_gui(dt_develop_t *dev, dt_iop_module_t *module, const gboolean enable)
{
  // The edits queued before this one land first, in their order.
  dt_dev_history_flush_pending_commits(dev);
  dt_dev_history_commit_item_now(dev, module, enable, _request_is_switch());
}

void dt_dev_history_flush_pending_commits(dt_develop_t *dev)
{
  // The settling edit is never behind a queued one: queueing commits it first.
  dt_dev_history_settle_pending_edit(dev);
  _flush_queue(dev);
}

void dt_dev_history_drop_pending_commits(dt_develop_t *dev)
{
  // Last-resort counterpart to the flush, for a `dev` that is already too far gone to commit
  // to. Nothing should normally be left here by the time this runs.
  if(IS_NULL_PTR(dev) || _settling.dev == dev)
  {
    if(_settling_source) g_source_remove(_settling_source);
    _settling_source = 0;
    _settling.module = NULL;
  }

  GList *iter = _pending_commits.head;
  while(iter)
  {
    GList *next = g_list_next(iter);
    dt_dev_pending_commit_t *request = (dt_dev_pending_commit_t *)iter->data;
    if(IS_NULL_PTR(dev) || request->dev == dev)
    {
      g_queue_delete_link(&_pending_commits, iter);
      dt_free(request);
    }
    iter = next;
  }

  if(_pending_commit_source && g_queue_is_empty(&_pending_commits))
  {
    g_source_remove(_pending_commit_source);
    _pending_commit_source = 0;
  }
}


// The next 2 functions are always called from GUI controls setting parameters
// This is why they directly start a pipeline recompute.
// Otherwise, please keep GUI and pipeline fully separated.

void dt_dev_add_history_item_real(dt_develop_t *dev, dt_iop_module_t *module, gboolean enable, gboolean redraw)
{
  (void)redraw;
  // A shape creation session is a tool for the canvas: an edit made anywhere else ends it, as Esc
  // does. The session's own strokes commit through dt_dev_history_commit_item_now() instead.
  dt_masks_form_exit_creation(NULL, dev->form_gui);

  /* A step of a slider or curve gesture, or of a shape's drag, settles. Not while the slot belongs
   * to another publisher, a drawlayer stroke or the drag of a shape the slot cannot show
   * (views/darkroom.c). dt_dev_history_can_defer_commit() goes first: it is the one that knows a
   * dev without a GUI. */
  if(dt_dev_history_can_defer_commit(dev, module)
     && (_request_is_gesture() || dt_masks_gui_is_dragging(dev->form_gui))
     && (_settling.module == module || !dt_dev_transient_params_active(dev, module)))
  {
    _settle(dev, module, enable);
    return;
  }

  // Anything else lands after the settling edit.
  _commit_settling();
  _queue_pending_commit(dev, module, enable);
}

/* After each immediate commit: keep the viewport geometry and the enable toggle honest. */
static void _commit_gui(dt_develop_t *dev, dt_iop_module_t *module)
{
  // If module params change the geometry of the ROI, update immediately so we avoid
  // drawing glitches.
  if(module->modify_roi_in || module->modify_roi_out)
    dt_dev_get_thumbnail_size(dev);

  // Changing a parameter of a disabled module enables it, so update the GUI toggle state
  // to reflect it -- frozen, so setting the state does not run its callbacks.
  dt_gui_freeze_begin();
  dt_iop_gui_set_enable_button(module);
  dt_gui_freeze_end();
}

void dt_dev_history_gui_init(void)
{
  dt_dev_history_set_undo_restore_gui_handler(_undo_restore_gui);
  dt_dev_history_set_commit_gui_handler(_commit_gui);
  g_signal_add_emission_hook(g_signal_lookup("button-release-event", GTK_TYPE_WIDGET), 0, _button_released,
                             NULL, NULL);
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

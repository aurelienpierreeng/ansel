<!-- Provenance: every finding carries the commit it was established against. -->

# History, the darkroom worker, and the transient slot

> **Verified against `42eca0e8fe` on 2026-09-29.**
>
> How the pipeline reads history without holding its lock, when the worker must be joined, and how a live edit reaches the pipe without being committed.
>
> Each finding below is dated with the commit that established it. A finding is only as
> good as its hash: before acting on one older than the code you are changing, re-measure
> it — and re-date it here when you do. Where an earlier version of a claim was **wrong**,
> that is recorded rather than quietly corrected: how a claim was wrong is usually the more
> useful thing to know.

The threading model is in [`reorganisation.md`](reorganisation.md).

## The darkroom worker thread must be joined before view `leave()` tears down pipe state

*Found `b5bbe6b827`, 2026-07-12.*

`dt_dev_darkroom_pipeline()` runs forever in the dedicated `DT_CTL_WORKER_DARKROOM` job thread,
servicing `dev->preview_pipe` then `dev->pipe` in a loop. `views/darkroom.c`'s `leave()` sets
`dev->exit = 1` and each pipe's `shutdown` atomic, then — still from the GUI thread — calls
`dt_dev_pixelpipe_cleanup_nodes()` on `dev->pipe` and `dev->preview_pipe` and frees
`dev->iop`/`dev->history`. Neither flag actually preempts the worker: `dev->exit` is only checked
between loop iterations and between servicing each pipe.

> **Correction, 2026-09-29.** This used to continue: "and `pipe->shutdown` is never polled inside
> `dt_dev_pixelpipe_process()` to abort mid-flight — it's only read afterwards". That is false.
> `dt_dev_pixelpipe_has_shutdown()` (`pixelpipe_hb.h:691`) is read at five sites in
> `pixelpipe_hb.c`, and the `KILL_SWITCH_*` macros exist for exactly that mid-flight abort. The
> fix this section documents — joining on `running` — is real and correct; only the stated reason
> was wrong, and a reader might have set about "adding" a killswitch that already exists.

`leave()`'s `busy_mutex` locks around the pipe-nodes teardown look like they serialize against the
worker, but `busy_mutex` carries a comment that it must "NEVER be used from the GUI thread" for
exactly this reason: two worker-thread accesses bypass it entirely — `dt_dev_pixelpipe_set_input()`
(iterates `pipe->nodes` every loop tick to refresh `piece->iwidth`/`iheight`) and the history-hash
resync at the top of `_resync_pipe_with_history()` (can re-trigger `dt_dev_pixelpipe_change()`,
which rebuilds `pipe->nodes` from `pipe->dev->iop`). Either can still be touching a pipe's nodes, or
`dev->iop`, after `leave()`'s mutex-guarded section already freed them. The resulting heap corruption
does not crash where it happens — it crashes wherever the next unlucky reader lands (Sentry issue
133807805: a garbage transform pointer inside `iop/colorin.c`'s `cleanup_pipe()` — the field
was named `xform_cam_Lab` at the time and has since been folded into a single `d->conversion`
object, so grepping for the old name finds nothing — reached via
the worker's *own* next `resync_pipe_with_history()` call, nowhere near the actual race).

Fixed by making `dt_dev_pixelpipe_t.running` (set at the very top/bottom of
`dt_dev_darkroom_pipeline()`) an actual `dt_atomic_int` — it existed before but was write-only.
`leave()` now polls it for both `dev->pipe` and `dev->preview_pipe` right after setting
`dev->exit`/`shutdown`, and blocks until both read `FALSE` before touching any node/iop/history
teardown. Any other GUI-thread code that tears down darkroom pipe state must wait on this flag the
same way — `dev->exit`/`pipe->shutdown` alone do not guarantee the worker has stopped touching a
pipe.

**One function does it: `dt_dev_stop_all_pipelines()`** (*on top of `ae24d4ac00`, 2026-12-10*),
the counterpart of `dt_dev_start_all_pipelines()` in `develop/develop.c`. It sets the flags and waits
on `running`. Darkroom's `leave()` and Studio Capture's `_studio_dev_teardown()` call it before
tearing anything down. Studio Capture used to set the flags without waiting, then reload the next
capture at once: `_studio_dev_setup()` reset `dev->exit` to 0 before the worker, napping between
ticks, had read it. The old worker went on running for good, on the new image. The job queued for
that image stayed in the reserved `DT_CTL_WORKER_DARKROOM` slot until the quit, and
`dt_control_queued_jobs_count()` counted it there. Measured with `-d control` on a Nikon Z6 tethered
to Studio Capture: the first `develop process image` job ran from 65 s to the quit at 285 s, and the
one queued at 84 s, for the second capture, never started. The quit window then said "0 tasks are
still running" and "1 other task, not started, would be dropped".

## History items are refcounted; the pipe resyncs against a snapshot, not under `history_mutex`

*Found `77c8570b49`, 2026-08-28.*

`dt_dev_history_item_t` carries a `refcount` and must be constructed exclusively through
`dt_dev_history_item_create()` — never a bare `calloc` (mirrors the masks-forms rule below;
`dt_dev_history_cow_touch()` clones a shared item before an in-place mutation, mirroring
`dt_masks_cow_touch()`).

That refcount exists for one consumer: `dt_dev_pixelpipe_change()` (worker thread, called from
`dt_dev_darkroom_pipeline()`) used to hold `dev->history_mutex` as **reader** for the entire
O(nodes × history) pipe resync — every module's `commit_params()` — measured at **204–227 ms**
on the load-time resync of a 47-item mask-heavy history, with no user input at all. The GUI
thread needs the *writer* side of that lock on every commit (each slider tick, and each
throttled mask-drag commit that `views/darkroom.c`'s `_queue_delayed_history_commit()` fires
mid-drag), and glibc's writer-preferring rwlock policy then blocks every **new reader** behind
the queued writer too — so one slow resync stalled the whole application until it finished.
That is discussion #1098's "the shape moves in steps": each step is one lock acquisition.

Fixed by resyncing against a **snapshot**. `dt_dev_history_snapshot_take()` (`dev_history.h`)
copies the list cells and takes one reference per item under the read lock — microseconds —
and `change()` releases the lock before any `commit_params()` runs. The same load-time resync
now logs `resynced from snapshot in 174 ms, lock-free` with **no lock hold above the 1 ms print
threshold**; the compute cost is unchanged, only the lock is gone. The three other sync entry
points (`dt_dev_pixelpipe_synch_all`/`synch_top`, used by export, snapshots and the focus
overlay on throwaway devs) take their own brief snapshot the same way. The writer's COW gate is
the other half of the contract: a snapshotted item has refcount > 1, so `cow_touch` clones it
and the snapshot never sees a half-rewritten item. `tests/unittests/test_history_snapshot.c`
pins that contract; `-d history` shows the hold times.

**Three things about this design that are not obvious from the code:**

- **Capture `history_end` and the hash inside the same brief lock as the list.**
  `dt_dev_set_history_end_ext()` writes both together under the write lock. Reading the atomic
  hash *after* releasing lets a commit land in between and mark the pipe as synced to history it
  never resynced against — a missed recompute, silently. The snapshot struct carries all three.
- **`pipe->last_history_item` must hold a reference and be exchanged atomically.** It is the
  identity marker `synch_top` uses to bound an in-place top-entry rewrite to one node instead of
  a full resync. `cow_touch` re-points it at the clone from the GUI thread while the worker
  writes it outside the lock, so it is a genuine cross-thread slot: `dt_atomic_exch_ptr` keeps
  every interleaving refcount-honest (each side releases exactly what it displaced), and the
  held reference means a compare against a possibly-departed item can never hit a **recycled
  address** — a hazard the old under-the-lock raw pointer already had in principle. Do not
  "simplify" it back to a plain assignment; the worst case of a lost exchange race is one full
  resync, never a leak or a double free.
- **The async DB write job (`_dt_dev_write_history_job_run`) was the *second* long reader** of
  this lock, and it IS on the interactive path: it runs after every commit and held the read
  lock across the whole history+masks rewrite (every row deleted and re-inserted), so the GUI
  thread's *next* commit queued behind it — the wait `dt_dev_history_commit_item_now()` logs as
  "blocked acquiring history_mutex". Same cure: `_history_write_state_take()` freezes the
  snapshot **plus a deep copy of `dev->iop_order_list`** (the one other thing the rewrite reads
  from `dev`) under a brief lock, and `_write_history_from_state()` writes lock-free. The trap
  specific to this one: **`history_write_pending` must be cleared at snapshot time, under the
  lock — not after the write.** `dt_dev_write_history()` skips queueing while that flag is set,
  on the promise that the pending write will still pick the commit up; with a snapshot that is
  true only for commits landing before the freeze. Clearing after the rewrite would silently
  drop every commit made while the rewrite ran — the coalescing comment there spells out the
  two cases. The seven other `dt_dev_write_history_ext()` callers hold the lock as writers
  mid-commit and expect the write done on return; they keep that contract (state taken and
  written under their lock) and were not touched.

The named-rwlock diagnostic lives in `system/dtpthread.h` (`dt_pthread_rwlock_set_name()`,
opt-in per lock, combine with `-d history`); `dev->history_mutex` is named in `dt_dev_init()`.

## A slider tick resyncs the top history item only, and the walk is bounded by the marker's position

*Measured 2026-12-12, on top of `fa05130dcf`.* Dragging a slider, or turning the wheel more than twice
in a row, left the image unchanged until the gesture ended, then showed it after a second or more;
a single click or key press had no delay.

Two causes, both measured with `-d history -d dev -d perf` on a 6064x4040 NEF in Xephyr (a
scripted wheel of 12 ticks, 80 ms apart, on filmic's white exposure; the resync times below are
the `resynced from snapshot in N ms` lines):

- **`dt_iop_module_has_raster_mask()` was true for every module.** It tested the `DEVELOP_MASK_RASTER`
  bit of `mask_mode`, which the default blend params set (`_default_blendop_params`, `SHAPE |
  PARAMETRIC | RASTER`): it says the mode is not switched off, not that a raster mask is in use. The
  commit therefore always took the full-resync branch (`dt_dev_pixelpipe_resync_history_all()`,
  `SYNCH`) instead of the top-item one: three resyncs of 75-105 ms per tick instead of two, and no
  frame between them while commits kept coming, since `_resync_pipe_with_history()` loops until the
  pipe's flags stay clear. It now asks `dt_develop_blend_get_mask_usage()` for `raster_used`.
- **`_synch_top_snapshot()` walked the whole history when its marker was stale.** It goes back from
  the top until it meets the item last synced, by hash or by identity. A commit landing during a
  resync rewrites the top item through `dt_dev_history_cow_touch()` (the snapshot holds the old
  one), and the worker then stores the item it synced, which is no longer in the list, as the
  marker: nothing matches, and every node was resynced. 1.1-1.4 s on a 19-item history, at each
  pass of the gesture. It now also stops at the item below the marker's `num`, and always
  resyncs the top item.

After both: the longest resync of the 12-tick wheel is 163 ms (was 1429 ms), the last image is
drawn ~270 ms after the last tick, and images are drawn during the gesture. What is left is the
cost of one top resync, 70-100 ms of which ~25 ms is `dt_dev_pixelpipe_sync_no_history()` and
~50 ms the commit of the edited module (filmic here): it bounds the gesture's frame rate, and has
not been investigated.

## A params-only commit lets the runs in flight finish, and they are shown

*Written 2026-12-18, on top of `e5bb4969fd`.* A drag that is not a gesture (next section), on a
slider of a module that moves pixels for one, commits a history item several times a second, more
often than a run takes. Three rules let an image reach the screen during the drag;
each of them, broken alone, leaves nothing on screen until the drag ends.

- **A commit that changes a module's params and nothing else does not raise the killswitch.**
  `dt_dev_history_commit_item_now()` sets the same `TOP_CHANGED` or `SYNCH` flag as
  `update_history_all`/`resync_history_all`, without `_change_pipe()`'s `shutdown`. Every other
  commit still aborts the runs in flight.
- **`_resync_pipe_with_history()` resyncs again only for a change that came with the killswitch.**
  It lowers the killswitch before each pass and loops while one was raised during it: a killed
  state is dead, rendering it would be wasted. A change without the killswitch waits for the next
  iteration. Looping on every flag never lets the pipe start, since a resync takes longer than the
  interval between two commits.
- **`dt_dev_pixelpipe_is_backbufer_valid()` compares the backbuffer with the history the pipe is
  synced to** (`dt_dev_pixelpipe_get_history_hash()`), not with the live one, which a drag moves
  during every run. Whether that is also the current history is
  `dt_dev_pixelpipe_is_pipeline_valid()`, which gates the thumbnail written from the preview, so a
  drag does not write one at every step.

"Nothing else" is: a module (not the mask manager), no change in the set of pipe nodes
(`add_new_pipe_node`), not marked `switched`, and no raster mask. A commit that changes the forms is
one too, and its flag is `TOP_CHANGED` like any other: the top items are committed from history,
and when the forms moved since the pipe's last resync, `_rekey_masked_pieces()`
(`dev_pixelpipe.c`) re-keys every other piece that draws a mask, as each step of a gesture does
(below). A run in flight goes on safely because it keys and renders the shapes from the forms of
its own resync (next paragraph). Moving a shape and dragging a slider of a module with a drawn mask
are both params-only commits.

*Measured 2026-12-21, on top of `f449fabb33`*, `-d perf -d history -d dev -d masks -d control`,
fit zoom, OpenCL, a circle in exposure's group nested in color balance rgb's group, a 49-item
history, sidecar writing on, both pipes counted; a temporary probe timed each module's
`commit_params()` and each wait on the image cache entry. Every item records the forms once the
image has a drawn shape, so the flag decides the cost of every commit there. A full resync (`SYNCH`)
commits every piece, in about 40 ms per pipe. As `TOP_CHANGED`, the commit of a drag
recommits the pieces from the edited module down: 22 to 28 ms per pipe for a drag in color balance
rgb, 35 to 43 ms for one in exposure, and no module runs after either. What a resync takes beyond
that is a wait: the sidecar written after each commit holds the image's cache entry for writing for
250 to 290 ms, and `colorin` and `rawprepare` read that entry in their `commit_params()`
(`dt_image_get_input_profile()`, `_own_gainmaps()`, `image_set_rawcrops()`). The first pipe to
commit one of them after the commit waits for the sidecar, 242 to 271 ms, and the other finds it
written. A full resync always commits them, and so does the top resync of a module upstream of
`colorin`: 310 ms on the preview after a drag in exposure. The top resync of color balance rgb,
downstream of both, does not wait.

**A pipe keys and renders the shapes from the forms of its last resync.** `pipe->forms` is a
refcounted snapshot of `dev->forms`, replaced by every resync that commits pieces
(`dt_dev_pixelpipe_change()` with `REMOVE`, `SYNCH` or `TOP_CHANGED`,
`dt_dev_pixelpipe_synch_all()`, `dt_dev_pixelpipe_synch_top()`) and held until the next one; a zoom
or a cache request keeps it. `dt_iop_commit_params()` folds the group geometry of `pipe->forms`
into the blendop hash, and the run, its ROI planning included, resolves the shapes in that same
list. A shape the GUI moves after a resync is therefore rendered by the run its own resync
precedes, under its own key: a cacheline never holds the pixels of shapes other than those of its
key.

*Measured 2026-12-21, on top of `72e7b9add4` without `998feb398f` and `997bf27923`*, with
`-d perf -d history -d dev`, fit zoom (565x848), OpenCL, exposure with a drawn circle, pipe
recompute timeout 200 ms; the shape is dragged for about 5 s, then released:

| after the release | forms snapshot per run, forms commit aborts | forms snapshot per resync |
|---|---|---|
| preview run killed by the commit | after 0.093 s | none |
| preview recompute | 0.137 s | 0.126 s, 0.105 s |
| preview up to date | 0.47 s | 0.37 s, 0.29 s |
| full resync of the commit | 0.151 + 0.041 s | 0.087 + 0.043 s, both pipes then hit the cache |

The two values are two drags on the same image. The worker loop notices the new history hash
before the commit flags `SYNCH`, so a top resync of both pipes (about 0.04 s each) and the preview
recompute come first, and the commit's full resync follows them.

**A run that finishes must key its pieces from the params it commits.** `dt_iop_commit_params()`
keys the piece with `_iop_state_hash()` over the params and blend params it was handed.
`dt_iop_compute_module_hash()` hashes the GUI-owned `module->params`, which the slider has already
moved by the time the pipe commits its snapshot: a run keyed that way stores the render of an older
position under the key of a newer one, and every later lookup of that key -- preview, scopes,
thumbnail -- returns the older image. It stays the GUI thread's way to fill `module->hash`. The
transient serial that `_sync_focused_in_place()` folds into the piece hash is still needed: a
drawlayer stroke changes the pixels without changing the params. A slider or curve gesture
publishes without it (see below).

What still aborts at once: enabling or disabling a module, a module's first history item, any edit
of the forms, a raster mask, the mask manager, and every caller of `update_history_*` or
`resync_history_*` other than the commit. Sliders that change the image's geometry (crop, borders,
rotation) were not measured.

**Measured.** A first implementation of these rules, on the Linux machine on 2026-12-17 (10 s drag
of exposure on a 24 Mpx raw): 0 images shown during the drag without them, 24 with them on GPU, 13
on CPU. This implementation, on Windows on 2026-12-18 (GTX 1050 Ti, a Nikon Z 6II raw with default
modules only, the exposure slider dragged by hand, `-d perf`): over 34 s of interaction, 53 preview
runs and 35 main runs completed, 50 to 90 ms each, about one image every 0.7 s. What bounds that
rate is the resync, not the run: 170 to 230 ms per pipe per pass (`pipeline resync with history
took`), about one CPU-second each, and the preview pipe is resynced before the main one at every
iteration. What the GUI thread still waits for during such a drag is in
[`slider-drag-stalls.md`](slider-drag-stalls.md).

Exports are unchanged. Checked 2026-12-18 with `ansel-cli` built from `e5bb4969fd` with and without
these rules, `--disable-opencl`, 1200x1600 `.ppm`, on two of a user's raws: one with 62 history
items came out identical byte for byte, two runs of each. The other, 31 items with drawn masks, does
not reproduce itself on either binary -- 7 runs each gave 5 distinct outputs with and 5 without, up
to 10/65535 apart in one area and 1/65535 over about 12 % of the samples -- and one of those
outputs, bit for bit, came from both binaries.

## A slider or curve gesture renders from the transient slot; history is written once it settles

*Written 2026-12-18, on top of `c6f0d01362`.* The steps of a gesture on a slider, or on a curve's
graph, are not committed. `dt_dev_add_history_item()` publishes the module's params and blend
params to the transient slot (`dt_dev_transient_params_set()`) and flags both pipes `TOP_CHANGED`
without the killswitch, as a params-only commit does, and `_sync_focused_in_place()` re-commits the
one piece from the slot. The image and the scopes follow the gesture; the history, the undo list,
the database and the sidecar do not move. The edit is committed once the gesture settles: when a
mouse button comes up, anywhere, or 0.5 s after its last step with no button down, which ends a
scroll or a held key. One history item, one undo step. The code is in `develop/dev_history_gui.c`.

- **A gesture** is an edit made from an event (`gtk_get_current_event()`) sent to a bauhaus slider,
  to its popup, or to a widget carrying `DT_DEV_HISTORY_GESTURE_WIDGET`; for a key, the widget that
  has the focus. The graphs of atrous, basecurve, colorequal, colorzones, denoiseprofile, lowlight,
  rawdenoise, rgbcurve, tonecurve and toneequal carry it. The darkroom's image carries
  `DT_DEV_HISTORY_SCROLL_GESTURE_WIDGET`, which makes a gesture of its scroll events only: the wheel
  there moves a curve or a slider of the focused module (its `scrolled()`: toneequal, colorequal,
  graduatednd), while a click or a drag there is left to the queue. The wheel on a shape of the
  focused module is a gesture too, as are the sliders of a shape's context menu (size, fading,
  rotation, opacity), and the drag of a shape, whose steps `views/darkroom.c` takes at each motion
  while `dt_masks_gui_is_dragging()`: the forms they edit are not in the slot, but each step's
  resync keys every piece drawing a shape against the forms of that moment (next section), and the
  commit records them.
- **The slot must be able to show it** (`dt_dev_history_can_defer_commit()`): the focused module,
  the only one `_sync_focused_in_place()` serves; enabled, with an enabled history item of its own,
  which gives the piece its enable state, since the first edit of a module, or one that enables
  it, changes the pipe's nodes; no raster mask, as for a params-only commit; and a module that does
  not move pixels (`IOP_TAG_DISTORT`), since the GUI's geometry chain
  is rebuilt from history at the commit. A slot the same module holds for a shape drag or a
  drawlayer stroke is left to them. Any other edit is queued as before.
- **Commit, then clear the slot.** The mask drag below clears first, and both are right: a mask drag
  publishes unchanged params, which the history already holds, while a gesture's slot holds params
  the history does not have yet, and clearing it first lets a resync render the state the gesture
  started from. Both pipes are flagged once more after the clear, so that their last resync comes
  from history.
- **A step is keyed by its params alone** (`dt_dev_transient_params_set()` with `key_by_serial`
  FALSE), as their commit would be. Folding the slot's serial into the piece hash, as drawlayer
  needs, gave every step a key no later render could ask for: a step back to a value already
  rendered recomputed it, the commit recomputed the last step, and the outputs a step after a pause
  keeps (`SWITCHED`, see `doc/pipeline-cache.md`) could never be found again. Measured in the
  darkroom with OpenCL, 472x709 px preview, exposure focused, nine modules downstream,
  `-d perf -d history -d dev`, counting per preview run the modules processed into a new cacheline
  or a recycled one, or none (an exact hit). Keyed by the serial, over wheel and drag gestures on
  toneequal and colorequal: 5 of 195 runs after a pause were exact hits, the other 190 wrote 1097
  new cachelines. Keyed by the params, over clicks, wheel notches and drags on exposure: 32 of 59
  were exact hits, a click back on a value already clicked among them, and every commit after a click
  was one. After a drag, the commit's run still recomputed the preview from tone equalizer down
  (17 of 36 commits); the next bullet is why, and the fix.
- **A step that changes the focused piece's `dsc_out` recommits the pieces below it from history**,
  as `synch_top` would. `commit_params()` writes runtime fields of `dsc_out` (exposure scales
  `processed_maximum`), and each module below derives its own `dsc_out` from them in its own
  `commit_params()`, which `dt_dev_pixelpipe_propagate_formats()` does not replay: it re-threads
  `dsc_in` and keeps `dsc_out`. Left as they were, the pieces below keyed every step on a contract
  their commit does not have. Measured 2026-12-19 with a temporary print of each term of the global
  hash in PREVIEW, over one exposure drag: between the last step and the commit, tone equalizer's
  upstream hash, piece hash, blend hash and ROI were equal and its `dsc_out.processed_maximum` was
  not, (2.98, 1.47, 1.71) during the drag and (16.09, 7.95, 9.24) after it, the value its `dsc_in`
  already carried. The same staleness would feed a reader of those fields (denoiseprofile, demosaic
  on CYGM) the wrong value at each step of a module above it (temperature, highlights); that case
  is read from the code, not measured. With the recommit, every commit after an exposure drag is an
  exact hit on both pipes. Its price is the commit of every piece below, at each step that changes
  `dsc_out`: 123 ms per resync on average over 57 resyncs of one drag, 76 ms of it colorout
  rebuilding its conversion. Colorout keeps its conversion when a commit asks for the same one (see
  `doc/colorprofiles.md`), after which a resync took 46.5 ms on average over 69 (largest: tone
  equalizer 11.5 ms, colorzones disabled 10.5 ms, tonecurve disabled 7.7 ms, colorout 3.8 ms). A
  step that leaves `dsc_out` alone, a colour balance slider or a curve, recommits nothing below.
- **A render that has gone on for the "Pipe recompute timeout" while a later step waits is cut.**
  The steps of a gesture let the render in flight finish, which shows the image while the value
  moves; a render longer than the gesture shows nothing, and would keep the state the gesture stops
  on waiting behind a state it has left. `_cut_stale_runs()` raises the killswitch of a pipe that is
  processing, has a change pending, and began its run (`dt_dev_pixelpipe_t.processing_since`, set by
  the darkroom worker) at least the timeout ago (`_pause_ms()`: the preference, its default when it
  is 0). It looks at each step, and again when the youngest such run reaches the timeout. A render
  shorter than the timeout always finishes, a render that began after the last step has no change
  pending, and a module that does not check the killswitch goes on to its end. Measured 2026-12-20,
  `-d perf -d history -d dev`, on a 6019x4038 raw with Raw denoise (AI) (quarter model, OpenCL with
  tiling), whose render takes 26.0 to 28.8 s. Its strength slider, timeout 200 ms: over a 4.6 s
  drag, 10 renders cut at 0.30 s each (the timeout, then the network's next check), and the image
  came 26.1 s after the commit, which is the render itself. Without a cut, after a 9 s drag, the
  render started with the drag went on for 27 s on its first value and the image came 47 s after
  the commit. Exposure, which renders in 0.05 to 0.09 s with that module in the cache, counting
  changes of the image on screen: 2.78 images/s over 16.9 s of drags (median 0.29 s between two)
  and 8.36/s over 4.9 s. With the timeout at 60 ms, shorter than those renders, most were cut
  before their end: 0.45 images/s over 24.5 s, median 1.34 s, up to 8.6 s between two. The timeout
  has to be longer than a fast module's render for its images to show during a drag.
- **Order is kept.** The settling edit lands before anything that changes the history after it: any
  other `dt_dev_add_history_item()`, `dt_dev_undo_start_record()` (every other history change),
  `dt_dev_history_flush_pending_commits()`, undo and redo (`gui/actions/edit.c`), and the focus moving
  to another module (`dt_iop_request_focus()`), since the slot is rendered for the focused module
  only.
- **The release is caught by an emission hook** on `button-release-event`, because a slider or a
  curve ends its drag by stopping the event. The hook runs before the widget's handler, so the
  commit runs from an idle; a step that handler takes, a slider committing its value on release,
  also commits from an idle and not 0.5 s later. A drag held still sends no event: when the 0.5 s
  run out, the button is read from the pointer device (`gdk_device_get_state()`), and while one is
  down the edit waits 0.5 s more. That also commits a drag whose release went to another
  application.
- **What a commit does besides the history is done at each step where it must be:** the module's
  `commit_proxy()`, so that `dev->proxy` follows the GUI, and, after a pause
  (`_request_is_switch()`), `SWITCHED` and the killswitch, as that step's commit would have raised.
  Not for a step of a shape's drag, whatever the pause before it: the positions of a drag do not
  come back, and the outputs each such step kept would fill the cache with states no render asks
  for again. Its steps rekey, and only the last one stays, which the commit finds.
  The thumbnail gate in `dt_dev_darkroom_pipeline()` skips a render made while the slot is held for
  the focused module.

## Drawn-mask drags render from the transient slot; history is written once, on release

*Found `532c0c24da`, 2026-08-28.*

Each motion of a shape's drag is a step of a gesture (previous section): `mouse_moved()` calls
`dt_dev_add_history_item()` for the focused module while `dt_masks_gui_is_dragging()`, which
publishes the owner module's *own, unchanged* params and blend params through
`dt_dev_transient_params_set()`, keyed by them, and flags both pipes `TOP_CHANGED`; the button
coming up commits it, never switched. No history is written mid-drag: a commit on the GUI throttle,
about once per pipe render, costs a history rewrite, a DB write job and a full `synch_top` per tick.
A drag the gesture cannot carry (`dt_dev_history_can_defer_commit()`: a disabled or distorting
owner, or one with a raster mask) takes the drawlayer brush's route instead
(`_publish_mask_edit_transient()`, mirroring `_publish_backend_progress()` in
`iop/drawlayer/worker.c`): the same publish, keyed by the slot's serial, the main pipe alone
flagged, and the throttled mask commit below on release. Either way the slot is only a ticket onto
`_sync_focused_in_place()`, which re-commits the one focused piece against the snapshot of
`dev->forms` that this resync takes into `pipe->forms` — `dt_iop_commit_params()` folds the group's
geometry into its blendop hash, and the run renders from the same snapshot — so the piece re-keys
from the moved shape and only it and its downstream recompute. When the snapshot holds other forms
than the one the pieces were keyed against, every other piece with a drawn mask is re-keyed too,
with `dt_iop_commit_piece_hash()` and the params of its last history item: a shape may be shared
between modules (a group nesting another module's group), and a piece upstream of the focused one
keyed against the old shape would hit its stale cacheline, or be stored under the old key once
recomputed. Comparing the two snapshots by pointer is exact, because an edit clones any form a
snapshot still holds. Nothing about the shape lives in params; the geometry is in `dev->forms`,
which is why publishing unchanged params works.

*Measured 2026-12-21, on top of `72e7b9add4` without `998feb398f` and `997bf27923`*, with
`-d perf -d masks`, fit zoom, OpenCL, a circle in exposure's group nested in color balance rgb's
group, dragged with color balance rgb focused: a probe in `_circle_get_mask_roi()` showed exposure
rasterizing the circle only after the release without the re-key of the other pieces, and at every
gesture step, at the same centre as color balance rgb, with it. The median full render went from
0.107 s to 0.113 s.

*Measured 2026-12-21, on top of `5659f037aa`*, the drag as a gesture against the drawlayer route,
with `-d perf -d history -d dev -d masks`, fit zoom, OpenCL, a circle in exposure's group nested in
color balance rgb's group, three drags of 2.6 to 4.9 s, one of them held still for 1 s mid-way.
Counted per drag: the `SWITCHED` flags, the commits, and the modules the pipes ran once the last
step's render was done. Drawlayer route, three drags: the main pipe alone rendered the steps, one
commit each, at the release, and after it the preview recomputed 6 to 10 modules from the focused
one down, behind a `TOP_CHANGED` resync (24 to 65 ms preview, 24 to 340 ms main) and a `SYNCH` one
(41 to 177 ms preview, 40 to 67 ms main). As a gesture: the preview rendered each step (the main
pipe, at fit zoom, found its outputs), no `SWITCHED` from the press to after the commit, including
the drag held still, one commit at the release, and no module ran after it on either pipe: the
commit's render is the last step's. Its one `TOP_CHANGED SYNCH` resync took 290 to 335 ms on the
preview and 41 to 46 ms on the main pipe, on the darkroom worker: one slow pipe and one fast, the
split of the wait for the sidecar write measured since. It is a top resync since (both in "A
params-only commit lets the runs in flight finish"). Two undos and two redos after the
two exposure drags each landed on the state before or after one drag, and the circle in exposure
followed a drag made with color balance rgb focused.

Four things a reviewer would otherwise "simplify" away:

- **The throttled commit settles the pending gesture before it looks at the forms.** That gesture's
  commit records the forms and brings the forms hash to them, so the check finds nothing left to
  commit. The other way round, `dt_dev_history_commit_item_from_gui()` settles the gesture first
  and then commits the same state again, an empty undo step: it happens when the throttle fires
  before the settle, which a timeout of 0 makes certain on every release, since
  `dt_gui_throttle_queue()` then runs the callback inside `button_released()` and the gesture
  settles from an idle after it. *Seen once on `5659f037aa`*, with `-d history`, during a burst of
  wheel notches on a circle: two commits 0.16 ms apart in one call chain, 165 ms after the last
  notch, with the same history hash. Not reproduced over 49 commits of three later runs.
- **The throttled commit returns without committing while `dt_masks_gui_is_dragging()`**, and
  the button coming up queues it again: `button_released()` does whenever a commit is pending,
  whether or not the shape claims the release, so a drag the shape lets go of unclaimed, or one
  the mask GUI drops while the button is down, still lands. It must not re-queue itself instead:
  with `processing/timeout` at 0, `dt_gui_throttle_queue()` runs the callback at once, and a
  callback re-queueing itself never returns. Measured 2026-12-20 on master `e5bb4969fd` plus
  commits that leave this path alone, with the preference at 0: re-queueing, pressing on a shape
  froze the GUI at 100 % of one core, the main thread's stack in gdb `button_pressed()` →
  `_queue_delayed_history_commit()` → `_delayed_history_commit()` → `dt_masks_gui_is_dragging()`;
  returning instead, a 5.4 s drag of 160 motions committed once, at the release, and one undo
  took the shape back. At 200 ms, the same: one commit, at the release.
- **Flag with `dt_dev_pixelpipe_or_changed()`, not `_change_pipe()`**, on the drawlayer route as
  on the gesture's. The latter also raises the killswitch; per-motion killswitches abort every
  in-flight render and a fast drag never gets a frame. The drawlayer heartbeat makes the same
  choice for the same reason.
- **On the drawlayer route, clear the transient slot before the commit, and even when nothing
  changed.** The slot holds unchanged params, which the history already has; a gesture's slot holds
  params the history does not have yet, and is cleared after its commit. The commit's
  resync must come from history, and a no-op drag must not leave the slot occupied. When the slot
  was active but `forms_changed` is false, flag the main pipe once so it re-syncs from history
  rather than keeping a render keyed to a slot that no longer exists.

The wheel on a shape (size, feather, opacity) and the sliders of a shape's context menu are slider
gestures (previous section): each step is published by `dt_dev_add_history_item()` and keyed by
the params and the forms of its resync, not by the slot's serial, and a step after a pause keeps
the outputs it replaces (`SWITCHED`), which a step of a drag never does; the edit is committed
once it settles, and that commit brings the forms hash to the forms it records
(`doc/masks-history.md`), so that a later mask event does not read the edit as one still to
commit. Without a focused module (the shape manager's
shapes, `libs/shape_manager.c`) there is no slot to render from: the wheel lands through the
throttled mask commit, and the context-menu sliders through the queue.

Hover motion takes no step and queues no mask commit: `mouse_moved()` does either only while
`dt_masks_gui_is_dragging()`, which counts the rotation of an ellipse or a gradient as a drag. A
commit queued on hover lands the steps of a gesture on the shape before the gesture ends: it finds
the forms changed, and `dt_dev_history_commit_item_from_gui()` settles the gesture, commits again,
and the pipe resyncs the whole history. *Measured 2026-12-21 on `2566a3d29c` without `997bf27923`,
plus this change*, with `-d perf -d history`, the wheel on a circle in exposure's group while the
mouse moves over it: with hover queueing, each burst of notches ended in two commits 85 ms apart,
before its settle delay, and a `TOP_CHANGED SYNCH`, and the wheel was felt as jerky; without, each
burst renders its steps in 0.10–0.14 s with `TOP_CHANGED` alone and commits once, after it settles.

## `_insert_default_modules` must check `dev->history` in memory, not the DB row for `dev->image_storage.id`

*Found `48f8e58e0a`, 2026-07-31.*

`dt_dev_init_default_history()` (`dev_history.c`) walks every loaded module and, for each one,
calls `_insert_default_modules()` to backfill a default-params history entry for any
`default_enabled`/`force_enable` module "missing" from history. Its "is this module already
covered?" check used to be a DB query, `dt_history_repository_module_exists(imgid, operation)`
(`database/history_repository.h:146`; this file named it `dt_history_check_module_exists` with a
third argument until 2026-09-29, and no such symbol exists)
— a DB query against `main.history` for whatever image `dev->image_storage.id` currently points
at.

That's correct for the common caller, `dt_dev_read_history_ext()`: `dev->history` is empty and
`dev->image_storage.id` is the same image whose real DB history is about to be read into it a few
lines later, so the DB accurately reflects "not yet loaded, but will be." It's wrong for
`dt_dev_replace_history_on_image()` (image duplication, history "replace" paste): there,
`dev->history` is loaded from a *source* image, then `dev->image_storage` is repointed at a
freshly created, still-DB-empty *destination* image before `dt_dev_init_default_history()` runs.
The DB check always answers "missing" for the destination — regardless of what the just-copied
`dev->history` already contains — so every `default_enabled` module (`temperature`, `colorin`,
`colorout`, `demosaic`, ...) got a second, default-params history entry silently appended *after*
the one correctly copied from the source. Since replay applies history front-to-back and the last
entry per module wins, duplicating an image quietly reset those modules to their defaults instead
of reproducing the source's actual settings — "duplicate" wasn't an identical copy.

Fixed by checking `dt_dev_history_get_first_item_by_module(dev->history, module) != NULL` (via
`IS_NULL_PTR`) in addition to the DB check — the in-memory list already holds the correct,
about-to-be-persisted state for the destination in the duplicate/replace case, and is equivalent
to the DB check (same image, nothing loaded yet) in the common case, so neither caller's
behavior regresses.

# What the GUI thread waits for while a slider is dragged

*Measured 2026-12-17 on `361784a8de` (branch `negadoctor-v2-density`, not in master), with the
first implementation of two changes this tree now has: at each step of a parameter drag, the
darkroom completes and shows the render in progress instead of abandoning it
([`pipeline-history.md`](pipeline-history.md), "A params-only commit lets the runs in flight
finish, and they are shown"), and the history list is sized once per batch of row changes instead
of once per row ([`gtk-patterns.md`](gtk-patterns.md), "A list sized to its content measures once
per batch of rows, not once per row"). Without the first, no image is shown during a drag and
nothing below is on the path. Without the second, refilling the history list at each step takes
59 % of the stall time and hides the rest. The build also carried the rest of that tree's
uncommitted work. The shares below were not measured again on the implementation in this tree.
The code named below is the same on master `e5bb4969fd`, except the rest of
`dt_dev_history_commit_item_now()`: its image cache update is the same.*

Each step of the drag measured here committed a history item. The darkroom then rendered it, the
history was written to the database, the XMP sidecar was written and the scope was recomputed from
the new preview. A slider or a curve of the focused module no longer commits at each step: its
gesture renders from the transient slot and is committed once, when it settles
([`pipeline-history.md`](pipeline-history.md), "A slider or curve gesture renders from the
transient slot; history is written once it settles"). The commit's own work below is then done
once per gesture. It is still done at each step for a drag that is not a gesture, a slider of a
module that moves pixels for one. What remains of the stutter comes mostly from three things: the scope (15–27 % of the
stall time), waiting for the image cache entry lock (23–25 %) and the busy message drawn on the
centre (17–19 %).

## How it was measured

- **Setup.** Xephyr `:57` at 1920×1200 with a copy of a user's `anselrc` (window not maximized),
  a private library, and a private copy of one Nikon NEF with its sidecar: 45 history items,
  waveform scope shown, sidecar writing on (`write_sidecar_files=TRUE`), 26.5 KB sidecar.
- **Gesture.** 10 s of continuous drag of color balance's contrast slider with xdotool, one move
  every 15 ms, back and forth: about 150 history commits and 8 to 15 new images.
- **GUI thread.** An `LD_PRELOAD` probe replaces the default GLib context's poll function. A
  watchdog thread samples the main thread's backtrace, through a real-time signal, whenever the
  main loop has not come back for 33 ms. The figure quoted is **the share of the drag spent in
  stretches longer than 33 ms**, with how many lasted more than 50 and 100 ms. A function's share
  is inclusive: it counts every sample with that function anywhere on the stack.
- **Image cache locks.** A second probe interposes `pthread_rwlock_trywrlock()`,
  `pthread_rwlock_tryrdlock()` and `pthread_rwlock_unlock()`. It records each hold with the stack
  that took it, and keeps those taken through `dt_image_cache_get*()`. Interposing
  `dt_cache_get_with_caller()` and `dt_cache_release_with_caller()` recorded nothing in this
  build, so the probe works one level down, on the `try` calls `dt_cache_get()` spins on. A wait
  is a run of failed tries ended by the one that succeeds.
- **What a holder does with the lock.** A sampler thread signals the holding thread every
  millisecond. The handler writes raw return addresses only, resolved afterwards against a saved
  `/proc/self/maps`. **Calling `dladdr()` in that handler froze Ansel within a second**: the
  sampled thread can be interrupted inside the loader. Sampling also lengthens the holds it
  samples: 71 ms median against 58 ms without it.
- **Simulated fixes.** A shim simulates each candidate change:
  - `dt_image_cache_get()` answers NULL at one call site, identified by its return address. The
    caller's `if(cache_img)` then skips the update.
  - The reload handler is not connected: the shim refuses its `g_signal_connect_data()`.
    `dt_control_signal_connect()` is inlined there, and the handler is static, so it is matched by
    its offset, read from DWARF.
  - The sidecar is turned off through `write_sidecar_files=FALSE`.

  A shim's destructor does not run when Ansel is ended by SIGTERM, so count its hits as they
  happen.
- **Noise.** Identical runs vary by about ±2 points. Four runs of the unmodified build gave 22,
  23, 24 and 25 %.

## Where the time goes

Three runs of the unmodified build, as shares of the time spent in stretches over 33 ms:

| on the stack | share |
| --- | ---: |
| the scope: `_trigger_recompute()`, waveform | 15–27 % |
| asleep on an image cache entry lock: `dt_cache_get_with_caller()` → `g_usleep()` | 23–25 % |
| the busy message on the centre: `dt_control_draw_busy_msg()` | 17–19 % |
| X round trips: `_XReply()` | 14–20 % |

The scope's share changes from run to run with how many new images the drag produced: 15 % with
8 new images, 22 % with 13, 27 % with 12. The lock's share stays the same. An earlier reading put
the scope at 15 % against 23 % for the lock. It came from the run with 8 images, and it
undersold the scope. Xephyr draws in software, so X round trips cost less on a real display. The
busy message was not looked into.

## The image cache entry lock

[`lock-audit.md`](lock-audit.md) describes this lock as the per-image critical section for all
of an image's persistent state: its database rows and its sidecar together. Two background jobs
take it in write mode at every commit and keep it for the whole of their work.

### Who holds it

Per 10 s of drag, over two runs without stack sampling:

| holder, thread | holds | how long |
| --- | --- | --- |
| `_write_history_from_state()`, history write job: rewrites every history row | 131–133, one per commit | median 11 ms, max 25 ms |
| `dt_image_write_sidecar_file()`, sidecar job | one per commit, of which **11 write the file** | median 58 ms, max 84 ms for those 11 |
| `dt_image_history_changed()`, history write job | one per commit | median 0.6 ms |

The other sidecar jobs return at once: `_sidecar_is_up_to_date()` compares timestamps to the
second, so a drag writes the sidecar about once a second. While the GUI thread waited, the lock
was held half of the time by the history rewrite and half by the sidecar write.

### Who waits for it

The GUI thread waited for the lock 1.23 to 1.38 s per 10 s of drag. It takes the entry several
times at each commit:

1. `dt_dev_history_commit_item_now()` takes it for writing to set `history_hash`. Its
   `DT_IMAGE_CACHE_RELAXED` release writes the image row and raises
   `DT_SIGNAL_IMAGE_INFO_CHANGED`.
2. That signal's first handler, `_image_cache_info_changed_reload_callback()`, reloads the entry
   from the database under a write lock. The signal is asynchronous, but
   `g_main_context_invoke_full()` runs a handler at once when it is raised on the thread that owns
   the context. Raised from the write job, the handler is queued to the GUI thread. The write job
   raises it twice per commit: once in its own `DT_IMAGE_CACHE_SAFE` release, once in
   `dt_image_history_changed()`'s. The GUI thread therefore reloads the entry three times per
   commit, each time reading back what the cache has just written. The only other place that
   raises this signal is the history notifier's images-changed handler, in `darktable.c`.
3. The image information line reads it, through `dt_view_image_info_update()` →
   `dt_image_full_path()`. So does `dt_variables_expand()`.

That makes three writes of the image row and four reloads per commit. Their own cost does not
show in the stall samples: `dt_image_repository_store()` and `dt_image_repository_load()` are at
about 0 %. Only the waiting costs.

The pipes wait for it too, when they resync. *Measured 2026-12-21 on top of `f449fabb33`*, Windows, a
6064x4040 NEF with a 49-item history and a drawn circle, sidecar writing on, with `-d control` and a
temporary probe timing each wait over 10 ms in `dt_image_cache_get()` and each module's
`commit_params()`. Each sidecar write kept the entry for writing 250 to 290 ms. `colorin`
(`dt_image_get_input_profile()`) and `rawprepare` (`_own_gainmaps()`, `image_set_rawcrops()`) take
it for reading in their `commit_params()`, so the first pipe to commit one of them after a commit
waited 242 to 271 ms, and its resync took about 300 ms instead of 40: the darkroom worker
resyncs the pipes one after the other, and the second found the sidecar written. Once in that
session the GUI thread waited 252 ms for the same write.

### Removing a waiter moves the wait

| variant, 10 s of drag | stretches > 33 ms | > 50 ms | > 100 ms | worst | asleep on the lock |
| --- | ---: | ---: | ---: | ---: | --- |
| unmodified, two runs | 23 %, 22 % | 15, 16 | 1, 1 | 103, 101 ms | 25 % |
| the commit does not update the entry | 21 % | 10 | 0 | 90 ms | 26 %, now in the reload |
| no reload on `IMAGE_INFO_CHANGED` | 22 % | 9 | 1 | 120 ms | 23 %, commit and information line |
| both of the above | 24 % | 12 | 0 | 79 ms | 22 %, nearly all in the information line |
| no sidecar | 18 % | 12 | 0 | 78 ms | 1.5 % |
| no sidecar and no history rewrite, two runs | 17 %, 17 % | 7, 6 | 0, 1 | 71, 142 ms | 0 % |

Taking GUI accesses away changes nothing: the next one waits instead. What decides the waiting is
how long the background jobs hold the lock, and the sidecar write first of all. The last row
skips the rewrite entirely: its `dt_image_cache_get()` answering NULL makes
`_write_history_from_state()` return before writing. It is an upper bound.

## Why the sidecar write takes 60 ms

731 samples inside the 12 writes of a sampled run:

| step | share |
| --- | ---: |
| `dt_remove_known_keys()`: erases Ansel's keys from the parsed old sidecar | 49 % |
| `_xmp_append_history()`: adds the history keys | 36 % |
| parsing the old sidecar, Exiv2 | 7.5 % |
| serialising, Exiv2 | 3 % |

In `_xmp_append_history()`, two thirds of the samples are in the key search of
`XmpData::operator[]` and one third in `dt_exif_xmp_encode()`. Both large items grow with the
square of the number of keys, and that number grows with the history: seven to nine keys per
history item, about 400 for 45 items.

- `dt_remove_known_keys()` erases the matching keys one at a time from `XmpData`, a
  `std::vector<Xmpdatum>`. `Xmpdatum` declares a copy constructor and a copy assignment, and no
  move, so each `erase()` deep-copies every datum after the erased one. 322 of its 357 samples are
  in `std::__copy_m<Exiv2::Xmpdatum *>`.
- `XmpData::operator[]` runs `findKey()` over the whole vector before appending: bundled Exiv2
  0.27.7, `src/external/exiv2/src/xmp.cpp`. `_xmp_append_history()` sets every key through it.

A rewrite that must write the same file needs to know exactly what `dt_remove_known_keys()`
removes. After `sortByKey()`, for each key K of `dt_xmp_keys`, it removes the datum whose key is
exactly K and every datum after it whose key starts with K. When no datum has exactly K, nothing
is removed for K. The `ckey[len] == '[' || ckey[len] == '\0'` test is always true, because `len`
is the length of the datum's own key and not K's, so the test is a plain prefix test. The keys
starting with K come one after another once sorted, so the result does not depend on the order
the keys of `dt_xmp_keys` are taken in. It is every datum whose key starts with some K that is
present exactly. `history_end` and the three `history_*_hash` keys therefore go with `history`'s
run.

## What would remove these waits

The scope, item 3, is done. The other two are not, and only matter now for a drag that is not a
gesture: a gesture commits once, when it settles. That was not measured.

1. **The sidecar write.** Erase in one pass, by copying the datums that stay into a new
   `XmpData`, once each and in their order. Then add the history keys with `add()` instead of
   `operator[]`. Every one of them was erased just before: `dt_set_xmp_dt_history()` already adds
   the two array heads with `add()` on that promise. The sidecar written must stay byte-identical,
   so compare it before and after. At best this gives the "no sidecar" row above: 22–23 % → 18 %.
   Every sidecar write gains from it, including batches from the lighttable.

   The lock mode matters as much as the time. `dt_image_write_sidecar_file()` takes the entry for
   writing, but `_write_sidecar_file_from_image_locked()` only reads it: it takes a
   `const dt_image_t *`. Taken for reading, the entry would still keep the history rewrite out,
   and would let through the readers that wait for it today: `colorin`, `rawprepare` and the GUI
   thread. This applies to a gesture too, whose settling commit writes the sidecar as well.
   Two writes of the same sidecar must then be kept apart by something else, for example a lock
   per image taken only by the sidecar writers. [`lock-audit.md`](lock-audit.md) removed global
   locks on the strength of this write lock: check each of its entries that relies on it first.
2. **The history rewrite**, 11 ms under the entry's write lock at every commit. Holding the entry
   lock for less time means giving the history rows a critical section of their own, taken by
   every reader and writer of those rows. `dt_dev_read_history_ext()`, for one, reads them under
   the entry's read lock today. At best this takes the stretches over 50 ms from 12 to 6 or 7.
3. **The scope.** Once the lock is out of the way, the waveform was 37 to 43 % of what remained,
   when it was binned on the GUI thread at each new image. In a user's own session (real display,
   `-d perf`) that was 59 redraws, median 15 ms, p90 25 ms, max 32 ms. On Xephyr it was 44 to 51 ms
   each. Its samples split into binning 62–69 %, smoothing 21–25 %, the maximum 4–10 %, and
   painting the rest. All but the painting now runs in a background job, one at a time, and the
   GUI thread paints the result ([`gtk-patterns.md`](gtk-patterns.md), "A scope is binned by a
   background job, and painted by the GUI thread"). The GUI thread now spends under 1 ms on each
   scope, measured there.

In the two runs with the lock out of the way, the rest of the stretches were the centre's repaint
(`gtk_container_propagate_draw()`, 42–45 %, of which `dt_control_draw_busy_msg()` 20–22 %) and X
round trips (16–17 %).

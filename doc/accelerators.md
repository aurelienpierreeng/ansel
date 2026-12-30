<!-- Provenance: every finding carries the commit it was established against. -->

# Keyboard shortcuts and accelerators

> **Verified against `42eca0e8fe` on 2026-09-29.**
>
> How a keystroke reaches an action in Ansel, and the five ways that chain has broken.
>
> Each finding below is dated with the commit that established it. A finding is only as
> good as its hash: before acting on one older than the code you are changing, re-measure
> it — and re-date it here when you do. Where an earlier version of a claim was **wrong**,
> that is recorded rather than quietly corrected: how a claim was wrong is usually the more
> useful thing to know.

## Widget shortcuts need their own closure — GTK's native accel-group activation is unreachable

*Found `50f077b360`, 2026-07-31.*

`src/widgets/accelerators.c` offers two ways to register a shortcut: a "generic" one
(`dt_accels_new_action_shortcut`, `dt_accels_new_virtual_shortcut`/`_instance`) that builds a
`GClosure` via `dt_shortcut_set_closure()`, and a "widget" one (`dt_accels_new_widget_shortcut`)
that instead calls `gtk_widget_add_accelerator(widget, signal, accel_group, key, mods, flags)`,
relying on GTK's own `gtk_window_activate_key()` to fire `widget`'s signal when the key is
pressed — which only works if `accel_group` is attached to a `GtkWindow` via
`gtk_window_add_accel_group()`.

That attachment was intentionally removed on 2025-04-02 (`2e693e6b3`, "Accels: do not use Gtk
window connection for accel groups... avoids crashes... Fix #484"): the app now handles every
keystroke itself through `dt_accels_dispatch()` → `_key_pressed()` → `_call_shortcut_cclosure()`,
which looks up `dt_shortcut_get_closure(shortcut)` and does nothing if it's `NULL` — it never
falls back to GTK's native accel-group activation. An attempt two days later to restore just the
global accel-group attachment (`c8770a367`, 2025-04-04 20:57:31, "Still connect global accels to
window") was reverted **two minutes** later (`7273a1371`, 20:59:31, commit message "Nope").
The original removal is `2e693e6b3`, 2025-04-02 — the "same day" belongs to the
attempt-and-revert pair, not to the pair relative to the removal. Re-attaching accel groups to the window is a
dead end that was already tried and abandoned; it is not the way back in.

`dt_accels_new_widget_shortcut()` was never updated for the migration: it still leaves
`shortcut->closure = NULL`, so any shortcut registered only through it is keyboard-dead — clicking
the widget still works (plain `"clicked"`/`"toggled"` GTK signal), but the accelerator silently
does nothing, with no error anywhere. Confirmed dead in practice for the only two default-keybound
consumers of this path in the whole codebase (`dt_accels_new_widget_shortcut` has four call
sites, all in that one file; the other two pass no default key): `src/libs/tools/filter.c`'s "Reload current
collection" (Ctrl+R) and "Toggle culling mode" (Ctrl+S).

Fixed by giving widget shortcuts a real closure too (`_widget_shortcut_callback()`, wired via
`dt_shortcut_set_closure()` inside `dt_accels_new_widget_shortcut()`), which just does
`g_signal_emit_by_name(shortcut->widget, shortcut->signal)` — the same activation path every other
shortcut type already uses. Any future direct caller of `gtk_widget_add_accelerator()` for a
keyboard shortcut in this codebase has the same problem: it needs a closure the internal
dispatcher can invoke, not just a GTK-level accelerator that no window will ever activate.

## A widget shortcut on a button emits `clicked`: GTK drops `activate` on a button never shown

*Measured on top of `5113329b24`, 2026-12-14.*

GTK 3's `GtkButton` handler for `activate` does nothing unless the button is *realized*, and a
button is realized only once it has been shown. A panel that is hidden when Ansel starts has
never been shown, so `activate` emitted on a button inside it is dropped without a word. A panel
hidden during a session was shown before, its widgets stay realized, and `activate` works. That
was the whole of the "Ctrl+S works or not depending on the top panel" report: the culling button
of `src/libs/tools/filter.c` sits in the top panel.

Method: a standalone GTK 3 program on Xephyr, two toggle buttons in two boxes, one box hidden
before the window was first shown and the other hidden after, then `g_signal_emit_by_name()` on
both:

| signal | hidden from the start | hidden after being shown |
|---|---|---|
| `activate` | realized 0, not toggled | realized 1, toggled |
| `clicked` | realized 0, **toggled** | realized 1, toggled |

So a button registered with `dt_accels_new_widget_shortcut()` names `"clicked"`, as the culling
(Ctrl+S) and reload (Ctrl+R) buttons of `filter.c` do. `activate` stays right for a
`GtkMenuItem`, whose handler has no such condition (the two select entries of the same file).

## An accel path absent from the user's config is not a shortcut the user cleared

*Found `81cae9d54a`, 2026-09-05.*

`_insert_accel()` (`src/widgets/accelerators.c`) used to seed every accel path with
`gtk_accel_map_add_entry(path, 0, 0)` and let `gtk_accel_map_load()` fill in the keys. That
reads the user's config correctly and loses the app's own defaults: the load runs *before* any
widget registers (`gui/application.c`), so a path the config has never heard of comes back with
key 0, and `_update_shortcut_state()` — comparing that 0 against a non-zero app default with
`accels->init` FALSE, i.e. "a config file exists" — files it under "the user changed this" and
records the shortcut as permanently unbound. **Every newly added default shortcut was born dead
for anyone with an existing `keyboardrc`**, silently, with the menu simply showing no
accelerator.

Accel pathes are built from **translated** GUI labels — that is why the config file is
localized, one per language — so the same thing happens when a translation lands or changes for
a label that already had a shortcut. F5 stopped applying the purple colour label in French when
`po/fr.po` gained "⬤ Violet" for a menu entry that had been falling back to the English "⬤
Purple" (commit `b7dcf716`): the path moved, the F5 saved under the old one was orphaned, and
the new one was read as user-cleared. Every other colour kept its key because its translation
had not moved. The orphaned line stays in the file — GTK has no API to delete a map entry — but
it is inert: `_find_path_for_keys()` scans `accels->acceleratables`, not the accel map, and
`gtk_accel_map_change_entry(..., replace=FALSE)` only reports a conflict against entries an
accel group actually uses, so it does not block rebinding those keys either (measured, not
assumed).

Fixed by registering the app default **as the accel-map entry's own default**,
`gtk_accel_map_add_entry(shortcut->path, shortcut->key, shortcut->mods)`. `add_entry` only sets
the current value when it *creates* the entry, so anything the config supplied still wins; and
it makes GTK's changed/unchanged bookkeeping mean what this code needs on the way out, since
`gtk_accel_map_save()` comments out an entry sitting at its default and writes every other one
as a live line. A shortcut the user cleared is therefore saved as a real `(path "")` line and
read back as a *known* path with key 0 — still cleared, this time because the file says so
rather than because the file is silent. `tests/unittests/test_accel_map_defaults.c` pins
all four cases, including the old `(0, 0)` spelling's inability to tell the two apart.

One migration cost, paid once: a config written by an older build recorded a cleared default as
a *commented* line, which reads back as "unknown path", so such a shortcut returns to its
default on the first run after this change. It is then saved under the new spelling and stays
cleared from there on. There is no marker in the file to distinguish the two eras, so this is
not avoidable — only bounded.

**Do not verify this class of change by reading GTK's source or reasoning about it.** Every
question here (does the parser register an empty entry? does `add_entry` overwrite a loaded
value? how is a cleared entry saved?) is answered in seconds by a ten-line program calling
`gtk_accel_map_load`/`add_entry`/`lookup_entry`/`save` and printing the file — and two
plausible readings of that API were wrong when measured.

## A weak pointer must be removed before the struct holding it is freed

*Found `8d2ea7719d`, 2026-09-05.*

`dt_shortcut_set_closure()` (`src/widgets/accelerators.c`) registers `&pc->widget` — the third
member of a 24-byte `PayloadClosure` — with `g_object_add_weak_pointer()`, so that a widget
destroyed while its closure is still listed reads back as NULL rather than as a dangling pointer.
That registration is a live write permission GObject holds on those eight bytes, and it must be
withdrawn before the bytes go back to the allocator.

The struct has **two** teardown paths and only one honoured that. `_g_list_closure_unref()`, the
`GDestroyNotify` handed to `g_list_free_full()`, drops the weak pointer first and carries the
comment saying why. `dt_shortcut_remove_closure()` open-coded the same teardown a hundred lines
below and left that one line out. Any future third path has the same obligation: call the
destructor, do not re-spell it.

The two ends of the bug meet inside a single function, seventy lines apart:
`dt_iop_gui_cleanup_module()` (`develop/imageop_gui.c:1090`) removes the module's accels at
:1110 — freeing the payload — and destroys the widget tree at :1162/:1171/:1179, at which point
GObject fires
`g_nullify_pointer()` and writes NULL sixteen bytes into a freed twenty-four-byte block. That
lands on glibc's chunk metadata, and the process dies at the next `malloc()` large enough to
trigger `malloc_consolidate()` — in a different, innocent caller every run
(`dt_preset_repository_list_for_upgrade`, `dt_image_from_stmt` and `dt_image_repository_load`
were all observed). It fires from `_init_module_so()`'s startup probe loop, which builds and
tears down every module's GUI once to register accelerators, so it presented as a plain
startup crash: the packaged build aborted four times in a row on the same library.

**AddressSanitizer cannot see this class of bug, and its silence means nothing here.** ASAN only
instruments code compiled with it; the faulting store executes inside libglib's
`g_nullify_pointer()`. A full ASAN startup reports zero errors while glibc aborts reliably —
ASAN also replaces the allocator outright, so the metadata checks that *were* catching it no
longer run. `valgrind --tool=memcheck` instruments the system libraries too and named the
allocation, the free and the write in a single pass; it was the only invalid write in the whole
startup. Reach for memcheck, not ASAN, whenever a corruption's likely writer is inside GTK,
GObject, GLib or sqlite3.

**`malloc_trim()` probes do NOT localise a heap overflow.** Breaking on a per-module function and
calling `malloc_trim(0)` looks like a clean bisect and is not one: `malloc_consolidate()` walks
**free** chunks only, so it fires when the *victim* is freed, not when the overflow happens.
Successive runs of the identical script blamed `atrous`, then `bilateral`, then `colorbalancergb`.
The module such a probe names tracks the heap layout, not the bug. For the same reason a hardware
watchpoint on the corrupted address does not survive a re-run: the worker threads make the layout
differ every time.

The reproduction trigger is worth keeping too, because the crash otherwise looks intermittent.
`dt_gui_presets_init()` (`gui/presets.c`) re-enables preset auto-generation whenever
`<version>|<UI language>` differs from `ui_last/presets_autogen_signature`, and that signature
only reaches `anselrc` on a **clean** exit — so a crash during startup loses it and every
relaunch replays the same path. Forcing that conf key to a bogus value in a throwaway
`--configdir` reproduces the whole startup on demand without touching the user's library.

## A pointer event's modifier state must reach the handlers whole

*Found `afa3b254fb`, 2026-09-07.*

`_button_pressed()`, `_button_released()` and `_mouse_moved()` (`gui/application.c`) pass
`event->state` to `dt_control_button_pressed()` / `_released()` / `dt_control_mouse_moved()`
without narrowing it, and `_scrolled()` does the same. That is not incidental tidiness: masking
the state to its low four bits keeps SHIFT, LOCK, CONTROL and MOD1 — every modifier that
matters on X11 and Win32, and none of the one that matters on Quartz. A physical Cmd is
reported there as `GDK_MOD2_MASK` (0x10), on button and motion events exactly as on key events
(`get_keyboard_modifiers_from_ns_flags()` in GDK's own `gdkevents-quartz.c`), and that bit is
what `DT_PRIMARY_MASK` resolves to and what every shortcut is registered and matched against.
Drop it and every primary+click and primary+drag gesture in the application is unreachable on
macOS — inserting a mask node, constraining a shape — while the same code keeps working
everywhere else, because CONTROL survives such a mask. It is a whole-platform failure with no
error anywhere, and it looks like a bug in whatever feature is reported first.

Nothing downstream reads those bits raw. Every consumer goes through `dt_modifier_is()` /
`dt_modifiers_include()` (`widgets/widget_settings.h`), which mask with
`gtk_accelerator_get_default_mod_mask()` — the button bits a drag adds are not in it, and
neither is `GDK_MOD2_MASK` on X11, where that bit is NumLock. So the narrowing buys nothing the
consumers do not already do correctly per platform. Note the modifier state travels as the
parameter spelled `which` on the `mouse_moved` chain (`dt_control_mouse_moved()` through every
IOP's `mouse_moved()`); it is modifiers there too, not a button number — `iop/vignette.c` reads
it with `dt_modifier_is(which, DT_PRIMARY_MASK)`.

## The `-d input` keystroke trace hooks the generic `event` signal, and spells the primary modifier itself

*Found `d17e1e95cd`, 2026-09-07.*

`_log_key_event()` (`gui/application.c`) is a GTK emission hook, installed by `dt_gui_gtk_init()`
only when that channel is on. It is on **`GtkWidget::event`, not `key-press-event`**: a widget
emits the generic signal first and the specific one only if nothing handled it, and
`dt_accels_dispatch()` is connected to `event` on the main window and returns TRUE for every
keystroke that fires a shortcut — so a hook on `key-press-event` prints every key the program
ignores and none of the ones it acts on. An emission hook is also what makes the trace global:
keys go to whichever toplevel has the focus, each handles its own, and no single handler sees
them all. One keystroke reaches the hook several times as `gtk_propagate_event()` walks the focus
chain with the same `GdkEvent`, so the first emission is printed and the repeats are skipped.

Two things about a key event that the trace has to state rather than pass through:

- **`state` holds the modifiers as they were BEFORE the event**, so a modifier key's own press
  carries none of its bit and its release carries it, with the same keyval either way. That is
  why the primary modifier is announced from the KEY (`Control_L`/`Control_R`, `Meta_L`/`Meta_R`
  on Quartz — Cmd is reported as the Meta keysym) and not from the state.
- **The primary token comes from `DT_PRIMARY_MASK`, not from `gtk_accelerator_name()`.** On
  Quartz one physical Cmd sets `GDK_MOD2_MASK` — the bit every shortcut is registered and matched
  against — plus GDK's virtual `GDK_META_MASK` duplicate, and GTK names the pair as two separate
  modifiers (`<Primary><Mod2>`), spelling one keystroke twice. Both bits come out before naming
  and `<Primary>` is printed once, the same duplicate `_accels_keys_decode()` and
  `dt_modifier_is()` drop before matching. The raw `state` is printed alongside, in hex.
- **A toplevel is named by its title as well as its type.** Every toplevel is a `GtkWindow`, so
  the type alone cannot say whether a key reached the main window or a panel holding the keyboard
  (the shape manager while a name is edited) — which is the question such a trace is read for.

## A shortcut that opens a window is released in that window

*Found `11b8d32061`, 2026-10-21.*

`dt_accels_dispatch()` (`src/widgets/accelerators.c`) listens on the main window only, and it
filters auto-repeat by remembering the key it last fired in `accels->active_key` until a release
clears it: a press equal to `active_key` counts as a repeat and fires nothing. That pairing holds
only while the release comes back to the window that saw the press. It does not when the shortcut
itself moves the focus. File → Import (Ctrl+Shift+I) and File → Export (Ctrl+Shift+E) open their
window from inside the press handler, and the key is released into that window.

Measured with `-d input` on X11 under KWin, in a Debug build, whose `[shortcuts]` lines show
whether an action ran. Of 17 openings of the export window, the release of E reached
"Ansel - Export images" 15 times. The two exceptions were released 73 and 108 ms after the press,
while another release at 101 ms reached the new window, so this is a race rather than a threshold.
With the release as the only thing that clears `active_key`, what happens next depends on how
the window was closed:

- **Escape** closes it on its press, and its release lands in the main window. Any release clears
  `active_key`, so the next Ctrl+Shift+E fires. Escape hides the problem.
- **The mouse** releases nothing in the main window. The next Ctrl+Shift+E is read as a repeat and
  dropped (traced as "Key pressed" with no "action executed"), its own release clears the state,
  and only the press after it fires. Both presses dropped in the measurement followed a close
  with the mouse.

The Windows report describes the double press as the rule rather than as a race. That fits Win32
assigning a queued keyboard message to whichever window has the focus when the message is read,
which is after the press handler has shown the new window. That reading of Win32 was not
measured.

`dt_accels_dispatch()` therefore clears `active_key` on every `GDK_FOCUS_CHANGE` the main window
receives. A key held when the focus leaves will be released elsewhere, and a key held when the
focus returns was pressed elsewhere, so a held key means something only within one stretch of
focus. The test comes first in the function, before anything reads `event->key`, because a focus
event is not a key event. In the measurement, "Focus out" arrives right after the export action
and before the release of E reaches the new window. The window was then closed with the mouse
three times and reopened on the first press each time. In two of those, the release of E had
gone to the export window, which is the case where the release alone drops the next press.
`_is_scroll_captured_by_widget()` (`views/darkroom.c`) reads the
same field; how it behaved with a stale value was not measured.

**A Windows build under wine cannot test shortcuts.** Under wine-staging, with a French X keyboard
layout, the GTK Win32 backend delivered every letter key with keyval `0xffffff` (VoidSymbol) and
state `0x0`, whether or not Ctrl and Shift were held, so no shortcut fires there at all
(2026-10-20, a Windows build of `99666b0d68`).

## A press read as auto-repeat goes on to the focused widget

*Found `7a35b47d25`, 2026-10-21.*

When `dt_accels_dispatch()` reads a press as auto-repeat, it fires nothing and returns FALSE, so
GTK carries the event on to the focused widget's `key-press-event`. Keys that no shortcut claims
need this, because the grid's arrow-key navigation runs on their repeats. But the focused
widget also sees the repeats of a key that did fire a shortcut, and it reads them its own way.

File → Delete from disk (Shift+Delete) and File → Remove from library (Delete) confirm through
`gtk_dialog_run()`, called from inside the press handler (`control/jobs/control_jobs.c`). Their
key is therefore released into the dialog, as with import and export above. The thumbnail grid,
`dt_thumbtable_key_pressed_grid()` (`gui/dtgtk/thumbtable.c`), implements the virtual shortcut
"Remove image from library", declared on Delete with no modifier. It matches Delete alone,
`dt_modifier_is(event->state, 0)`: a Shift+Delete that the dispatcher passes on removes nothing.

Measured with `-d input` in a Debug build on X11 under KWin, each dialog closed with the mouse.
The dialog that opened is the toplevel the release of Delete was traced to.

| `accelerators.c` | grid | Shift+Delete presses | Delete from disk fired | "Remove image from library ?" opened |
|---|---|---|---|---|
| without the focus-change reset (`5632537f6e^`) | any modifier | 4, then 3 | 1, then 1 | 3, then 2 |
| without the focus-change reset | Delete alone | 11 | 6 | 0 |
| with it (`7a35b47d25`) | any modifier | 3 | 3 | 0 |

Without the reset, every press after the first matched `active_key`, and the grid turned it into
a removal from the library. With the grid matching Delete alone, the dropped press does nothing,
its release reaches the main window, and the next press fires, so presses alternate. With the
reset, "Focus out, held key forgotten" is traced after each Delete from disk and before the
release reaches the dialog.

A held key still reaches the grid. With `ask_before_delete` off, holding Shift+Delete for 1.8 s
deleted the selected image, then sent 45 repeats past the dispatcher. They removed nothing,
because the deleted image was the whole selection and `dt_act_on_get_images()` had nothing left
to return. With an image still targeted, the grid's Delete-alone match is what keeps those
repeats from removing it; that case was not measured.

## A GUI label is one level of an accel path

*Found `ba2758e353`, 2026-10-23.*

An accel path is a list of levels separated by "/", and that separator is the only structure it
has. The preferences tree, the parent lookup `_find_parent_hashtable()` and the search all split
the path on it (`src/widgets/accelerators.c`). The levels are GUI labels, most of them
translated, and some are typed by the user: an IOP instance name, a style name. A "/" in one of
them adds a level that no caller asked for. The French catalogue translates the geotagging
module, "Datetime and GPS", as "Date/heure et GPS" (since `b7dcf716`). Of the 27 lighttable
modules and 89 IOPs whose `name()` was checked against `po/fr.po`, it is the only one. A Debug
build in French stopped on the assertion in `dt_lib_init_module()` (`libs/lib.c`) that forbade
this. A release build has no assertion, and registered the module one level too deep.

The rule is enforced in one place: `dt_accels_build_path(scope, feature)` treats `feature` as
**one** level and writes a "/" in it as "-". `scope` keeps its "/", because it is a hierarchy. A
caller that nests several labels builds the path one label at a time, passing the path built so
far as the next scope. A bauhaus control (module, then control label) and an IOP instance (module,
then instance name) are built that way, and `dt_gui_module_t.instance_accel_path` keeps the
finished instance path, so that removing the shortcut rebuilds nothing.
`tests/unittests/test_accel_build_path.c` pins the three cases.

Moving the rule changes no path that was valid before. A label that held a "/" registers its
shortcut under a new path, so a key bound to the old one is orphaned once, as described above for
a translation that moves.

## A slider's arrow-key step is 1 % of its range, rounded down on the displayed value

*Established on top of `9f5530e1be`, 2026-11-20.*

Left and Right on a focused bauhaus slider, and the wheel on it, go through `_slider_add_step()`
(`widgets/bauhaus.c`). It takes `dt_bauhaus_slider_get_step()`, divides it by 5 with the primary
modifier or multiplies it by 5 with Shift, and raises the result to one unit of the last displayed
digit, `1 / (|factor| × 10^digits)`. The step is added to the current value, which is not moved
onto a multiple of it first: a temperature at 5003 K goes to 5203 K.

A slider created with a step keeps it, and integer parameters get 1 from
`dt_bauhaus_slider_from_params()`. Float parameters get 0, which `get_step()` replaces by an
automatic step:

1. `top = min(soft_max − soft_min, max(|soft_min|, |soft_max|))`: the span, or the largest bound
   when that is smaller, so a range centred on 0 is stepped by its half-width;
2. `raw = top × |factor| / 100`, 1 % of `top` **as displayed**;
3. `raw` is rounded down to 1, 2 or 5 × 10ⁿ. A tenth of a decade of slack reads 0.099 as 0.1,
   and the thresholds at 2 and 5 give way by 0.1 %, so that a range starting just above 0
   (`[0.1, 500]`) steps like the round one (`[0, 500]`) and a float quotient an ulp under 2 or 5
   is not taken for the multiple below;
4. the result is divided by `|factor|` again, since the step moves the internal value.

darktable computes its step from the same `top`, on the displayed value too
(`src/bauhaus/bauhaus.c` on its master `dc00f87aa5`), but rounds to 1 or 5 × 10ⁿ only, going to 5
once the mantissa passes √10, and its modifiers are a configurable ×0.1 / ×10 instead of ×5.
For the white balance temperature that is 100 K where Ansel gives 200 K.

Each step of the rule answers a way the step went wrong in this tree's history:

| Rule | Without it |
|---|---|
| rounding (step 3) | a white-balance tint on [0.135, 2.326] moved by 0.02191, shown as +0.022, and Shift by +0.110; it now moves by 0.02, 0.004 and 0.1 |
| no ceiling | `top >= 100` used to set the step to 1, so the temperature, on [1901, 25000] K, moved by 1 K, and Ctrl by 1 K too (0.2 is raised to the 0-digit display's 1) |
| rounding on the displayed value (2, 4) | rounding the internal value gives round displayed steps only when `factor` is a power of ten |
| dividing back by `factor` (4) | a "%" slider on [0, 1] moves by its whole range in one step |

Removing the ceiling changes every float slider with an automatic step whose `top` passes 100. A
static survey of `src/iop`, `src/libs`, `src/views` and `src/gui` (constant `$MIN/$MAX`,
`new_with_range` bounds and soft ranges; about 90 of some 460 slider creations were out of its
reach) found 32, each of which went from 1 / 1 or 0.2 / 5 (step / primary / Shift) to:

| `top` | Sliders | Step / primary / Shift |
|---|---|---|
| 127.5–180 | angles on ±180, Lab C, channelmixerrgb `chroma_spot`, defringe `thresh` | 1 / 0.2 / 5 |
| ~200–360 | ranges of 200 (filmic saturations, colorzones `strength`, vignette, retouch `blur_radius`, colorchecker `scale_L`), Lab a/b on ±256, hues on 360 | 2 / 0.4 / 10 |
| ~500 | censorize, lowpass and shadhi radii | 5 / 1 / 25 |
| ~1000 | colorreconstruction `spatial`, ashift `f_length` | 10 / 2 / 50 |
| 23099 | white balance temperature | 200 / 40 / 1000 |

The channelmixerrgb and splittoningrgb temperatures, whose soft range of 3000–7000 K would give
20 K, are given 200 K with `dt_bauhaus_slider_set_step()`, so that every temperature slider steps
like the white balance one.

The 56 sliders whose `top` is exactly 100, and "%" sliders on round internal ranges (`[0, 1]`,
`[-0.5, 0.5]`), keep the step they had. The values come from `get_step()` and `_slider_add_step()`
compiled alone and run in `float` over these ranges, not from the GUI; the same program checked
that each of 1, 2 and 5 × 10ⁿ for n from −6 to 6, given as `raw`, comes back unchanged.

## A locked shortcut's keys are reserved in every group live alongside it

*Found on top of `73ec46a31b`, 2026-11-02, in review of #1551.*

A view declares the keys its widgets handle themselves — the lighttable grid's arrows, Space and
their modifiers, the darkroom sliders' arrows — as **locked virtual shortcuts**
(`dt_accels_new_virtual_shortcut()` always locks). Locking used to protect only the shortcut's
own keys: the dialog would not edit it, `_update_shortcut_state()` reset it if `keyboardrc` said
otherwise, and `_shortcut_edited()` refused its keys to another shortcut **of the same group**.
Nothing stopped a shortcut of the *global* group from taking them, and the global one then
always won: `_key_pressed()` tries the active view's group, then the global group, and skips
virtual shortcuts in both. A user who bound "Search actions..." to Ctrl+Space lost the grid's
toggle, with no warning from the dialog.

Two groups are live at once when they are the same group or one of them is the global group,
which is active in every view (`_groups_overlap()`). Within that overlap a locked shortcut's keys
are now reserved, in both places keys can arrive from:

- **The dialog.** After the same-group check, `_shortcut_edited()` looks for a locked rival in
  the overlap (`_find_rivals()`) and refuses the keys with "The key combination … is reserved
  for …" — not "Delete it first", since a locked shortcut cannot be deleted.
- **The config, at registration.** `_insert_accel()`, once the new shortcut's keys are final,
  unbinds the loser: a locked shortcut takes its keys from any unlocked one already holding them,
  and an unlocked one gives up keys a locked one already holds — both orders are needed, because
  menus and views register in no fixed order relative to each other. The loser's keys go to
  `(0, 0)` through the accel map, so the clearing is saved, and one line goes to stderr:
  `[shortcuts] '<path>' loses <keys>, which '<locked path>' reserves`. It is stderr rather than an
  alert window (rule 8) because no file in `widgets/` includes `control/`, and because shortcuts
  register throughout startup, some before the GUI installs the alert handler
  (`dt_control_set_alert_handler()`, `gui/application.c`), where `dt_control_alert()` would only
  print on stderr too. Which registrations come before it was not checked; a lost binding is
  lasting state, so an alert after startup would be the better home if this ever matters.

Measured on top of `73ec46a31b` with this change, RelWithDebInfo, Ubuntu 24.04 under Xvfb:

- **No default shortcut collides.** With an empty config directory, startup printed no `loses`
  line, so the rule unbinds nothing for a user who never edited a shortcut.
- **A conflicting `keyboardrc` is cleared.** With "Search actions..." on `<Primary>space` and
  "Import..." on `<Shift>Home`, startup printed one `loses` line for each, naming the grid's
  "Toogle the current thumbnail from selection" and "Expand the selection to the start". Driving
  the grid with `xdotool` afterwards, Ctrl+Space toggled the image under the cursor.
- **The dialog's refusal was not exercised**; it is the same lookup, read from the code.

Two locked shortcuts on the same keys in overlapping groups are not reported: both are virtual,
so neither is dispatched through the group, and each widget handles its own keys when focused.

---

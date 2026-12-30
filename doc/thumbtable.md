# Thumbtable: the filemanager grid and the filmstrip {#thumbtable}

[TOC]

> **First checked 2026-09-29.** This file was mechanically checked against `8f4638a04e` on 2026-09-29 — every `file:line` citation resolved, every backticked symbol looked up in the tree, every OPEN/planned status claim tested, and every gate or baseline number it quotes compared with `tools/check_module_boundaries.sh` and `tools/include_baseline.txt`. **No per-claim semantic read was done**: a citation that resolves can still describe the wrong thing, so this is a floor, not a verification. Nothing was found wrong by those checks.

The **thumbtable** is the widget that lays out image thumbnails for the whole application. A single
type, @ref dt_thumbtable_t, backs two visually and behaviourally different frontends:

- the **filemanager** — the multi-column, vertically-scrolling grid of the lighttable view;
- the **filmstrip** — the single-row, horizontally-scrolling strip shared by the darkroom, map and
  print views.

Both are built from the same low-level thumbnail widget (@ref dt_thumbnail_t, `gui/dtgtk/thumbnail.c`)
and share one engine, but their layout and scrolling are genuinely different. This page documents
how the responsibilities are split so the shared parts stay shared and the divergent parts stay
isolated.

## Why the split exists

Historically all of this lived in one `gui/dtgtk/thumbtable.c` with a `mode` field and ~35 inline
`if(mode == FILEMANAGER / FILMSTRIP)` branches. That mode-sharing was a recurring source of bugs:
a change for one consumer silently altered the other, and the two could not express the layout
policies they actually needed. The most visible symptom was
[issue #877](https://github.com/aurelienpierreeng/ansel/issues/877) — at the default filmstrip
height the shared scroll container degenerated and no thumbnail painted until it was hovered.

The code is now an **engine + two frontends** connected by a **layout-ops vtable**. There is no
`if(mode == …)` behaviour branch left; every former branch is a call through `table->ops`.

## File layout

| File | Role |
|------|------|
| `gui/dtgtk/thumbtable.h`          | Public API + the @ref dt_thumbtable_t struct (with an opaque `ops` pointer). This is the only header external callers include. |
| `gui/dtgtk/thumbtable_internal.h` | **Private** interface shared by the three thumbtable translation units: the @ref dt_thumbtable_layout_ops_t vtable typedef, the shared-static prototypes and the `CLAMP_ROW` / `IS_COLLECTION_EDGE` helpers. Not included by callers. |
| `gui/dtgtk/thumbtable.c`          | The **engine**: lifecycle, the collection LUT, the thumbnail hash, populate/resize, image refresh, drag-and-drop, selection, mouse-over dispatch, signal wiring, and the public API entry points that delegate to `ops`. |
| `gui/dtgtk/filemanager.c`         | The **FILEMANAGER** frontend: grid ops + the grid-only public API (`dt_thumbtable_set_zoom` / `dt_thumbtable_get_zoom` / `dt_thumbtable_offset_zoom` / `dt_thumbtable_apply_grid_configuration`). |
| `gui/dtgtk/filmstrip.c`           | The **FILMSTRIP** frontend: strip ops, backed by a GtkLayout scroll implementation. |
| `gui/dtgtk/thumbnail.{c,h}`       | The individual thumbnail widget. Shared, mode-agnostic, unchanged by the split. |

\htmlonly
<pre class="mermaid">
flowchart TD;
  subgraph Callers
    LT[lighttable view]
    DR[darkroom / map / print views]
    WM[window_manager.c]
  end
  subgraph Engine
    E[thumbtable.c<br/>engine + public API]
    S[dt_thumbtable_t<br/>+ ops pointer]
  end
  subgraph Frontends
    FM[filemanager.c<br/>grid ops]
    FS[filmstrip.c<br/>strip ops]
  end
  T[thumbnail.c<br/>dt_thumbnail_t]

  LT --new FILEMANAGER--> E
  DR --new FILMSTRIP--> E
  WM --parent_overlay / grid / scroll_window--> S
  E --owns--> S
  S --ops-.->FM
  S --ops-.->FS
  E --creates / resizes--> T
  FM --GtkFixed--> T
  FS --GtkLayout--> T
</pre>
\endhtmlonly

## The shared handle

The struct @ref dt_thumbtable_t stays in the public header, but every former branch site now reads
`table->ops`, a `const` pointer to the frontend's vtable, bound once at construction. The vtable
type is only *forward-declared* in the public header, so callers keep an intact struct without
seeing the strategy internals.

A handful of struct fields are read directly by external code and are therefore load-bearing public
surface:

- `parent_overlay` — the root widget the views pack into their panels (`window_manager.c`);
- `grid` — the content widget, used for focus grabs (`gui/dtgtk/thumbtable.c:1960-1972`);
- `scroll_window` — the `GtkScrolledWindow`, used to wire a scroll-event handler
  (`libs/tools/lighttable.c`);
- `thumb_width` / `thumb_height` — the current thumbnail size (`gui/actions/run.c`).

Everything else about a table is manipulated only through the `dt_thumbtable_*` API or, within the
three thumbtable translation units, through the engine internals declared in
`thumbtable_internal.h`.

## The layout-ops vtable

@ref dt_thumbtable_layout_ops_t is the strategy interface. Each frontend exposes one `const`
instance via `dt_thumbtable_grid_ops()` / `dt_thumbtable_filmstrip_ops()`; the engine selects one in
`_ops_for_mode()` (the single mode dispatch point) and stores it on `table->ops`.

| Op | Purpose | Filemanager | Filmstrip |
|----|---------|-------------|-----------|
| `create_content_widget`      | Build `table->grid` | `GtkFixed` | `GtkLayout` |
| `configure_dims`             | Viewport size, per-row count, thumbnail size from the parent allocation | columns from config, vertical scroll | 1 row, height driven by the panel |
| `rowid_to_position` / `position_to_rowid` | Map a collection index ↔ pixel position | row/column grid | linear along X |
| `get_row_ids` / `is_rowid_visible` | Visible collection range at the current scroll step | vertical | horizontal |
| `update_content_size`        | Declare the virtual content extent to the scrollbars | `gtk_widget_set_size_request` | `gtk_layout_set_size` |
| `group_borders`              | Group-membership border flags for a thumbnail | four-neighbour | top+bottom always, left/right |
| `place_child` / `move_child` | Put / move a thumbnail widget | `gtk_fixed_put/move` | `gtk_layout_put/move` |
| `wants_scroll_value` / `wants_page_size_notify` / `relevant_scrollbar_changed` | Scrollbar-event predicates (the engine does the scheduling) | vertical adjustment | horizontal adjustment |
| `is_thumb_highlighted`       | Source of the "selected"-looking highlight | the lighttable selection | the active / developed image(s) |
| `on_thumbnail_added`         | Per-thumb selection/action state when it enters the viewport | selection-driven, actions enabled | active-image-driven, actions disabled |
| `on_drag_begin`              | Commit the hovered image at drag-begin | extend the selection | raise the filmstrip-drag signal |
| `setup_parent`               | Build the overlay scroll stack, name, help link, scroll policy | overlay child, `NEVER`/`ALWAYS` | overlay main child, `ALWAYS`/`EXTERNAL`, vertical wheel → X |
| `grab_focus` *(nullable)*    | Grab keyboard focus for the content widget | grabs focus | — |
| `handle_key` *(nullable)*    | Consume a mode-specific navigation/selection key | Up/Down + space selection | — |
| `pre_activate` *(nullable)*  | Select an image before a Return/activate | select single | — |
| `on_keyboard_move` *(nullable)* | Update the selection after an arrow/Page/Home/End move | plain: select single; Shift: extend; any other modifier: none | — |

Nullable ops are only meaningful in one mode; the engine null-checks before dispatching. All other
ops must be provided by both frontends.

## Data model

The engine keeps a **double reference** to the current collection (see the long comment at the top
of `thumbtable.c`):

- a **LUT** (`table->lut`, an array of @ref dt_thumbtable_cache_t) indexed by *rowid* — the
  position of an image in the collection (equivalently, `rowid - 1` in the SQLite result). This
  gives O(1) position → imgid/thumbnail lookups in C without re-querying SQLite, and is rebuilt only
  when the collection itself changes (filter or sort). It can hold hundreds of thousands of entries.
- a **hash** (`table->list`, keyed by imgid) of the thumbnails that are actually *materialised* —
  i.e. have a widget attached to the content widget.

Only thumbnails inside (or near) the current viewport are materialised. `dt_thumbtable_update()`
attaches the visible range (`min_row_id`..`max_row_id`); `_evict_thumbnails()` destroys every
thumbnail further than one such range from it. Allocation and freeing always go through
`table->list`; the LUT only tracks references into it. `table->lock` guards the dynamically-sized
iterations so background signals and the GUI thread never mutate the lists concurrently.

**The bound is a stack budget, not only a speed concern** (established 2026-09-30 against
`73980c3cf0`, from a Windows crash backtrace and the GTK 3.24.52 DLL shipped in the nightly). GTK
restyles an appended child in `gtk_css_node_ensure_style()`, which recurses through every
*previous sibling* once appending has invalidated them all: one 144-byte frame per child already
attached. `ansel.exe` reserves 1 MiB for the main thread (lld's default; `dt_set_rlimits()` in
`resource_limits.c` does nothing there — since 2026-10-03 not even nominally, see
`unit-tests-windows.md`), and the crash overflowed it at 6995 children — 6995 × 144 =
1 007 280 bytes, leaving ~40 KiB for the rest of the stack. Before that date this section claimed
scrolling already detached widgets, and the header of `thumbtable.c` that the hash was "limited to
840 elements" and "garbage-collected": nothing destroyed a thumbnail short of a collection reset, so
paging through ~7000 images with Page Down kept all 7000 attached.

**Eviction runs in an idle, after the new page is drawn, with a synchronous cap at four ranges.**
Measured 2026-09-30 on Linux against `220e4b0137`, 3000 JPEGs, 12 per row
(108 per page), cold thumbnail cache, paging driven by an `LD_PRELOAD` shim that steps the vertical
adjustment one page at a time and times the first `after-paint` of the frame clock once the new rows
are populated:

- destroying a thumbnail costs ~1.7 ms, almost all of it in `gtk_container_remove()` tearing its
  widget tree down (interposed and timed); creating one costs ~3.5 ms;
- evicting inside `dt_thumbtable_update()` put that on the page's latency: median 0.62 s from
  scroll to paint, against **0.37–0.39 s** once deferred to an idle (`G_PRIORITY_LOW + 10`, after
  the `G_PRIORITY_LOW` update and the frame clock's paint);
- with one page every 60 ms (Page Down held), that idle **never** ran between two updates: only the
  cap bounds the widget count then. At six ranges it peaked at 684 children and froze up to 1.76 s
  per eviction burst; at four, 468 children and 0.93 s. Paging one page every 800 ms never reaches
  the cap (336 children at most).

**A thumbnail's image record exists only while the thumbnail does.**
`dt_thumbtable_get_thumbnail_info()` copies the `dt_image_t` a materialised thumbnail holds, and
answers FALSE for every image without one: off screen, behind a hidden filmstrip, or not built yet.
That last case includes the image just opened in the darkroom: established 2026-11-16 on top of
`85e45716be`, with a probe in `_metadata_view_update_values()` printing the image it looked for and
the answer, the image-information panel's first refresh after the image loaded found it in neither
table (`FALSE`), although it was the image to act on. The filmstrip builds its thumbnails after that
refresh, so the panel kept the previous image until the pointer moved. A reader that must show any
image therefore falls back to `dt_image_cache_get(imgid, 'r')`, which is where the thumbnails take
their own copy (`_add_thumbnail_at_rowid()`); `libs/metadata_view.c` does. With that fallback, the
same probe found the image on every open, including six switches by Alt+→ / Alt+← that leave the
pointer still.

## Thumbnail highlight

Both modes reuse the thumbnail's "selected" visual (a lighter frame plus a small triangle) but
drive it from **different sources**, expressed by the `is_thumb_highlighted` op:

- the **filemanager** highlights the lighttable **selection**;
- the **filmstrip** highlights the **active / developed** image(s) — the picture currently open in
  the darkroom — via `dt_view_active_images_has_imgid()`.

The engine repaints highlights from this op on *both* `DT_SIGNAL_SELECTION_CHANGED` and
`DT_SIGNAL_ACTIVE_IMAGES_CHANGE` (`_refresh_highlights`), so each mode follows whichever it cares
about and is not clobbered by the other. This matters because opening a new picture in the darkroom
**clears the selection** and **sets a new active image** in the same step: if the filmstrip tracked
the selection it would lose its developed-image marker on every navigation
([issue #954](https://github.com/aurelienpierreeng/ansel/issues/954)).

**The top bar's image line follows the highlight, and is emptied with it.** `_refresh_highlights`
writes the first highlighted thumbnail into the line (`dt_view_image_info_update()`). A scan that
finds none highlighted on screen keeps the image the line shows only while the visible table's
`is_thumb_highlighted` still holds for it: a selected image scrolled off screen stays; one no
longer highlighted empties the line. The selection loses its images without anyone deselecting
them when the collection changes: `_selection_update_collection()` drops every selected image the
new collection does not hold, and selects nothing in their place. Established 2026-11-17 on top of
`248dcec22b`, with a probe at the end of `_refresh_highlights` and one in
`_metadata_view_update_values()`: after selecting one image and switching to another folder, the
grid's scan reported `found=0 selection=0` while the line still named the old image, and the
image-information panel was asked for image `-1` and returned without updating. Both signals are
asynchronous and reach the tables after the view's own `enter()` has written the line, but a hidden
table returns before the scan, so in the darkroom only the filmstrip judges the line, and it
highlights the image the darkroom shows. With nothing hovered, selected or active, the
image-information panel likewise shows dashes instead of the last image it showed.

## Lifecycle

1. `dt_thumbtable_new(mode)` — allocates the table, binds `table->ops = _ops_for_mode(mode)`,
   builds the `GtkScrolledWindow`, creates the content widget through
   `ops->create_content_widget()`, wires all the shared signals to `table->grid`, then calls
   `dt_thumbtable_set_parent()`.
2. `dt_thumbtable_set_parent()` — creates `parent_overlay` and hands the mode-specific overlay/scroll
   assembly to `ops->setup_parent()`.
3. `dt_thumbtable_configure()` — on every size change, `ops->configure_dims()` derives the viewport
   and thumbnail geometry; the engine stores it and, when it changed, calls `_update_grid_area()`
   (→ `ops->update_content_size()`).
4. `dt_thumbtable_update()` — populates/resizes the visible thumbnails (`_populate_thumbnails`,
   `_resize_thumbnails`), placing them through `ops->place_child` / `ops->move_child`.

Layout and scroll updates are coalesced onto idle callbacks (`idle_update_id`, `focus_idle_id`) so
they never run inside draw handlers.

## Scrolling to an image

A scroll names a row; `dt_thumbtable_scroll_to_rowid()` turns it into the pixel position that
centres that row, from the table's geometry (`rowid_to_position`, the thumbnail size, the viewport
size), and the adjustments keep that position in pixels. Two consequences:

**A scroll asked before the table has a geometry waits for it.** While `configured` is FALSE the
thumbnail size is 0 and the position would be 0, the first thumbnail. The row is kept in
`scroll_pending_rowid`, and the `dt_thumbtable_configure()` that gives the table its geometry
centres it. The darkroom hits this on its first entry of a session: established 2026-12-01 on top
of `8178b1d02e`, with probes in `dt_thumbtable_scroll_to_rowid()` and `dt_thumbtable_configure()`
and an `LD_PRELOAD` shim double-clicking a lighttable thumbnail through `xdotool` on Xephyr, the
filmstrip received both its scroll requests (the focus idle of `dt_thumbtable_update_parent()` and
the darkroom's own `dt_thumbtable_scroll_to_selection` idle, both `G_PRIORITY_DEFAULT_IDLE`) with
`configured=0 thumb_width=0 view_width=0`, and its geometry only afterwards, in the
`G_PRIORITY_LOW` update queued by `dt_thumbtable_show()`. Without the pending row it stayed on the
first thumbnail (h = 0) for row 19 of 120 and for row 899 of 1000; with it, h = 1368 = 19 × 103 + 51
− 640 and h = 92008, the opened image centred. A later entry kept the geometry of the first and
always centred.

**A geometry change keeps the centred row.** Under a new thumbnail size, the same pixel position
shows other images, further away the further the row. The filmstrip changes size right after its
first configure (102 px wide, then 103 px once its horizontal scrollbar is allocated): row 899
centred at 102 px is row 890 at 103 px. `dt_thumbtable_configure()` therefore reads the centred row
with `position_to_rowid` under the geometry it replaces, and centres it again under the new one.
Measured the same day with `gtk_window_resize()` from a shim, six resizes each: the grid kept row
40 centred at 5 columns (thumbnails 182 ↔ 180 px) and at 1 column (737 ↔ 637 px), where the parent
commit kept the pixel position and showed row 46 at the smaller size. A scroll asked after the
configure still decides: a column change scrolls to the selection afterwards
(`_thumbtable_idle_apply_grid_configuration()`), the same with and without the re-centring.

Two conditions keep that re-centring honest, both measured on 2026-12-02 on top of `6a3887549d`
with the same shim on 120 images:

- **A view at either end of its scroll axis stays there** (`_scroll_anchor()`). At an end, the
  viewport is clamped and its centre is not a row anything centred on: re-centring the grid's top
  (centre row 2 at 5 columns) moved it down to v = 132 / 86 px over the resizes, and its bottom
  stopped 91 px short of the end. Now the top stays at v = 0, and the bottom re-centres on the last
  row, which clamps to the new end (v = 3635 = 4372 − 737). A page-size change on its own still
  keeps the top pixel, as GTK does: a window made shorter at the bottom is no longer at the end
  when `dt_thumbtable_configure()` reads it, and the row at its centre is kept instead.
- **The grid's scroll range follows its content size at once.** The grid is a `GtkFixed` inside a
  `GtkViewport`, which hands a new size request to the vertical adjustment only at its next
  allocation, after the re-centring has scrolled. A row near the end was then clamped to the old
  range: row 115 of 120 at one column landed on row 103 after a resize from 637 to 737 px.
  `_grid_update_content_size()` configures the adjustment with the new range itself, as
  `gtk_layout_set_size()` does for the filmstrip, and row 115 stays centred. The height it requests
  includes `dt_thumbtable_thumb_cell_decoration()`, the overhang of the last row of cells: without
  it, the range grew by those 4 px once the last row was populated, and a view at the end read as
  4 px short of it.

**`position_to_rowid` names the thumbnail under the centre of the viewport**, truncating the
position to a row first, since the re-centring above relies on it: a result one row off moves the
view by a row at every geometry change. Computed 2026-12-01 on top of `8178b1d02e`: a grid formula
that multiplies the fractional row by the column count before truncating, minus one, names the row
above the centre at one column (rows 10, 9, 8, 7 over four re-centrings). The same function
feeds `dt_thumbtable_set_active_rowid()` on every collection change.

## Content widget and the #877 fix

The single most important difference between the two frontends is the content widget:

- The **filemanager** uses a `GtkFixed`. It pins its width to the viewport (horizontal policy
  `NEVER`) and only scrolls vertically, so the implicit `GtkViewport` that a non-scrollable child
  gets inside a `GtkScrolledWindow` is harmless.
- The **filmstrip** uses a `GtkLayout`. `GtkLayout` implements `GtkScrollable`, so the
  `GtkScrolledWindow` drives it **directly, with no implicit `GtkViewport`**, and its content extent
  is declared explicitly via `gtk_layout_set_size(count * thumb_width, view_height)`.

That viewport was the root cause of #877. With the old `GtkFixed`, the filmstrip's row height plus
horizontal scrollbar very nearly fill the panel; around the default ~120px height, rounding tipped
the content one pixel over the viewport, the scrolled window degenerated, **collapsed the content to
the viewport width and disabled horizontal scrolling**. Every thumbnail positioned past the first
screen was then clipped and never drew (only a hover, which repaints an individual thumbnail window,
revealed them). Because a `GtkLayout`'s extent is declared rather than negotiated from child sizes,
it cannot collapse, and the strip paints at every panel height.

## Rendering and Wayland notes

The filmstrip's `scroll_window` is the **main** child of its `parent_overlay`
(`gtk_container_add`), not an overlay child. On Wayland/Nvidia an overlay child gets its own
offscreen `GdkWindow` that goes stale/blank until a pointer event invalidates it; drawing into the
overlay's own window avoids that. The related fix for the disappearing global menu and the stale
window top border ([issue #888](https://github.com/aurelienpierreeng/ansel/issues/888)) makes the
darkroom center canvas the overlay main child for the same reason
(`dt_ui_init_main_table`, `gui/window_manager.c`).

A `GtkLayout` requests ~0px of its own, so making it the scrolled window's content does not pin the
panel size; the filmstrip panel can still be freely shrunk by its resize handle, and its thumbnail
height is derived from the panel allocation in `configure_dims`.

## The wheel on the filmstrip

`GtkScrolledWindow` gives a vertical wheel, discrete or smooth, to its vertical axis only; the
horizontal axis takes it with Shift alone (`gtk_scrolled_window_scroll_event()`, read in the GTK
3.24.41 source). The strip scrolls along X, so a plain wheel does not move it, whatever the vertical
policy: `EXTERNAL` makes `may_vscroll()` TRUE and the vertical adjustment, whose range is its page,
swallows the wheel; `NEVER` would leave it unhandled. `_filmstrip_scroll()`, connected by
`_filmstrip_setup_parent()`, turns a vertical wheel without modifier into a horizontal scroll by
the step GTK gives Shift+wheel, page size^(2/3): 118 px on a 1280 px strip. Horizontal input and
wheels with a modifier keep GTK's handling.

Both kinds of wheel event matter. On Windows, GDK turns a notch into a smooth event plus an emulated
discrete one, and drops the emulated one for a window that selects smooth scrolling, as a
`GtkScrolledWindow` does (`gdkevents-win32.c`, `gdkwindow.c`, same source); libinput mice send smooth
events on Linux too. Established 2026-12-01 on top of `8178b1d02e` with a shim on Xephyr, with the
filmstrip at h = 1368: three discrete notches (`xdotool click 5`) moved it by 354 px, three smooth
events (`GDK_SCROLL_SMOOTH`, dy = 1, through `gtk_main_do_event()`) by 353 px. On the parent commit
neither moved it, the discrete notches reaching the vertical adjustment at 0/107 (page 107), and
Shift+wheel moved it by 354 px on both.

## Keyboard navigation

Key handling stays in the engine (`dt_thumbtable_key_pressed_grid`) because both modes share
Left/Right/Page/Home/End navigation and Return/activate. The engine first offers the event to
`ops->handle_key` (the filemanager consumes Up/Down row navigation and space selection; the
filmstrip has none), then handles the shared keys itself, delegating the pre-activate selection to
`ops->pre_activate`.

**A move updates the selection by its modifiers** (established 2026-11-02 on top of `73ec46a31b`;
every row of the table exercised with `xdotool` under Xvfb on a 12-image film roll, reading
`main.selected_images` after each step). Every arrow/Page/Home/End step lands in `dt_thumbtable_move_in_grid()`, which moves the
keyboard cursor (`dt_thumbtable_dispatch_over`) and then hands the modifiers to
`ops->on_keyboard_move`. The grid follows the usual file-manager convention:

| Keys | Selection |
|---|---|
| Arrow / Page / Home / End | only the image moved to |
| Shift + those keys | extended to the image moved to (`dt_thumbtable_select_range()`) |
| any other modifier (Ctrl, Ctrl+Shift, Alt, …) + those keys | unchanged: the cursor moves alone, and Ctrl+Space then adds or removes the image |
| Space / Ctrl+Space / Shift+Space | unchanged by this: select one / toggle / extend, at the cursor (`ops->handle_key`) |

Ctrl moving the cursor alone is what keeps keyboard multi-selection possible: if a Ctrl+move
changed anything, every image the cursor crossed would change state, and two images that are not
next to each other could not be selected without the ones between. "Plain" is tested for
(`dt_modifier_is(state, 0)`), not assumed: `dt_modifier_is()` matches the modifiers exactly, so a
plain-move `else` branch also catches Ctrl+Shift and Alt, and threw a three-image selection away
in the GUI test below.

Page Up/Down without a modifier select the image a page away, like the arrows, rather than only
scrolling the grid. That was a choice, made in review of #1551: it is what file managers do, and
the grid keeps to them. Scrolling without moving the cursor is the mouse wheel's job.

The filmstrip leaves `on_keyboard_move` NULL: it highlights the active image, not the selection
(#954).

**Shift+move only ever grows the selection.** `dt_thumbtable_select_range()` extends from the outer
bounds of the current selection rather than from a fixed anchor image, so moving back the other way
does not shrink it, and with nothing selected it does nothing. This is kept deliberately: the same
function serves Shift+click (`thumbnail.c`) and Shift+Space, and an anchor would change all three
together.

**Every key combination the grid handles is declared as a locked shortcut** of the lighttable
group (`dt_thumbtable_new()`): the plain move keys, Space with its modifiers, and since #1551 Shift
and Ctrl with each move key. Declaring them lists them in the shortcuts dialog, and locking them
keeps every other shortcut off them — including the global ones, which would otherwise win, because
`_key_pressed()` tries the global group but never a virtual shortcut. How that is enforced is in
[accelerators.md](accelerators.md).

Ctrl+Up/Down do not collide with module-control focus: `modulegroups.c` binds them through
`dt_accels_new_darkroom_locked_action()` and the module only loads in the darkroom
(`views()` returns `darkroom`).

**The cost of a plain move** (measured 2026-10-29 in review of #1551, on its head `173394a45c`, on
top of `73ec46a31b`; RelWithDebInfo, X11, a 51-image collection in a 14,762-image library, the
tagging module expanded). Each select-single is a `DELETE` plus an `INSERT` on
`main.selected_images` and two `DT_SIGNAL_SELECTION_CHANGED` emissions (clear, then select), counted
with `-d signal --d-signal-act raise --d-signal DT_SIGNAL_SELECTION_CHANGED`. Nine places connect to
the signal (the thumbtable itself, the disk storage, and the export, geotagging, metadata,
metadata_view, styles, tagging and map modules). Holding Right at a 30 ms key repeat, the grid kept
up: 31 ms per step on average over 33 repeats. The selection signals were raised 7.5 ms after the
key press (median of 37 presses, 17 ms at most). The key events were handled in bursts of 2 or 3
every 45 to 65 ms; with no baseline taken without the selection change, whether the selection causes
the bursts is **not known**. The timestamps are taken when the handler runs, not from the events.

Signals per press in the same test: 2 for a plain arrow, Home or End; 1 for Shift+Right; 0 for
Shift+Left after it (the selection does not shrink); 0 for a Ctrl+arrow, then 1 for Ctrl+Space; 0
for Left/Right in the darkroom filmstrip. Ctrl+Shift+Right gave 2 and replaced the selection — the
bug the `dt_modifier_is(state, 0)` test above fixes. Re-run on 2026-11-02 with the fix, under Xvfb:
Ctrl+Shift+Right and Alt+Right gave 0 and left a two-image selection as it was; Right, Page Down,
End and Home each gave 2 and selected one image.

## Extending

- **Add a per-mode behaviour**: add a function pointer to @ref dt_thumbtable_layout_ops_t, implement
  it in both `filemanager.c` and `filmstrip.c`, and replace the engine site with
  `table->ops->your_op(...)`. Keep shared logic in the engine and pass only the divergent part
  through the op.
- **Share an engine helper with a frontend**: give it external linkage and prototype it in
  `thumbtable_internal.h` (the existing examples are `dt_thumbtable_thumb_cell_decoration`,
  `dt_thumbtable_schedule_focus`, `dt_thumbtable_find_rowid_from_imgid`,
  `dt_thumbtable_move_in_grid`).
- **Add a third frontend**: provide a `dt_thumbtable_*_ops()` accessor and a new
  `dt_thumbtable_mode_t` case in `_ops_for_mode()`. No engine branch is needed anywhere else.

## See also

- @ref dt_thumbtable_t, @ref dt_thumbtable_layout_ops_t, @ref dt_thumbnail_t
- `reorganisation.md` — the codebase modularity goals this split follows.
- `resizing-scaling.md` — thumbnail sizing / scaling context.

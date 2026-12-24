## Preview Window Management

**Status:** Rewritten 2026-12-24 against `1d3797f20b` (session-RAM geometry, monitor keys, dedup).

## Geometry tracking model

Two regimes, by design, **both RAM-only for the current session**:

- **Main monitor** (the one hosting Ansel's main window): geometry lives in
  `_main_session_geo`. Every Ansel launch starts with the preview centered at
  the default 420×420 (DPI-scaled).
- **External monitors**: geometry lives in the `_external_geo[]` table
  (4 slots), keyed by an **in-session monitor key** built by
  `_preview_get_monitor_key()`: `model@x,y`. The GDK connector name would
  follow the physical port, but it is not exposed by all backends and
  headers, so model + current geometry is used instead; two identical panels
  side by side differ by their layout position.

Nothing is written to `anselrc`: closing Ansel resets everything, deliberately.
Persisting per-monitor state across sessions was rejected as luxury for simple
windowing, and to keep the multi-external-monitor case simple. (An earlier
design persisted external monitors under `ui_last/preview_geometry/<model>`;
those keys are now orphaned and unused.) No monitor index is ever stored;
lookups go through `_preview_monitor_by_key()`, so hot-plugging survives
re-enumeration. A monitor that is absent keeps its record untouched: fallback
opens never write to the absent monitor's slot, so its geometry restores when
it is re-plugged within the same session.

Known limits of the keying: changing a monitor's layout position or resolution
mid-session changes its key (benign: next open falls back to centered-default);
two identical panels physically swapped between ports inherit each other's
records (benign: crossed geometry, no crash).

## Window lifecycle

- Previews are tracked by `_preview_count` and `_last_opened_preview`. **Only the most
  recently opened preview updates geometry** (`window-state-event`, `configure-event`).
  Older previews still open are decoupled from tracking; there is no stack.
- Close paths: `Esc`, `delete-event`, or `DT_SIGNAL_IMAGE_REMOVED` for the displayed
  imgid — all through `_close_preview_popup()` → `_preview_window_prepare_close()`,
  which does a final authoritative `_preview_window_store_geometry()` for the tracked
  window, sets `close_prepared`, and clears `_last_opened_preview`.
- When the last preview closes (`_preview_count == 1`), the main window is re-presented.
- When the last preview on an external monitor closes and that monitor is then
  unplugged, the tracked-disconnected guard in `_preview_window_store_geometry()`
  prevents the main-monitor fallback from overwriting the external record — this
  avoids a crash-on-no-record that existed before, and makes the next open fall back
  to centered-default.

## Placement

`_resolve_target_monitor()` priority: (1) an external monitor used this
session, still connected (RAM table scan); (2) monitor hosting the last
preview, still connected; (3) main window's monitor; (4) primary monitor,
falling back to the first monitor. Priorities 1–2 are skipped on Wayland
(no client-side positioning).

`_apply_window_placement()` loads the resolved monitor's own session record;
on no match it centers at default size **without writing any record**. All
placement helpers only *record* the target position (`dt_preview_target_pos_t`,
a local struct — never module globals, so no stale coordinate from a previous
spawn can leak into an un-maximize restore); the single actual
`gtk_window_move()` happens in `dt_preview_window_spawn()` after mapping —
pre-map moves are unreliable on X11/Win32. Maximize is applied after
`gtk_window_present()` for the same reason; the pre-map maximize on Wayland is
only a compositor hint (`default_size` set to monitor dimensions).

`_preview_restore_frame()` repositions an un-maximized window inside its monitor
(clamped) or centers at default on an unusable record. It guards NULL `mon_geo` and
0×0 frames by construction — a NULL dereference there caused a real crash
(2026-12-21, `_preview_restore_frame.isra.0`, reading 0xC) and must not regress.

## Maximize handling

`PREVIEW_MAXIMIZE_WIDTH/HEIGHT_TOLERANCE` (20/40 px) ignore transitional sub-maximized
WM frames emitted before `GDK_WINDOW_STATE_MAXIMIZED` settles on X11/Win32, so they
are not recorded as real geometry. A maximized preview the OS deports onto the main
monitor (external unplugged) is not recorded: the guard in
`_preview_window_store_geometry()` skips it, so the next open stays centered-default.
Un-maximizing restores the pre-maximize frame from the monitor's record;
`_preview_window_store_geometry()` is the single authoritative write path for
geometry, and the un-maximize move uses a local target position.

## Deportation semantics (monitor unplug while preview is shown)

Each monitor's record is independent: geometry is stored per monitor, not per
window. When the OS deports a preview onto the main monitor after an external
unplug:


- The WM decides the deported geometry; the next configure-event records that
  live state into the **main monitor's** record — which is why the restored
  position on the main monitor can mimic the external monitor's one. The
  deported geometry itself is WM/OS-dependent (observed 2026-12-24: X11 WMs
  commonly keep the window's size, Windows reverts to a default one); what the
  code guarantees is only that each monitor's own record survives the unplug.
  Fighting the WM over this is accepted as out of scope: it would couple us to
  per-WM behaviours that may change between versions.
- The external monitor's record (including any intermediate size set just
  before the unplug) is left untouched by the tracked-disconnected guard, so
  re-plugging the monitor and opening a preview restores that intermediate
  size.

Consequence: what is restored on reopen is the size associated with the
monitor the window lands on, not the last size used anywhere. This is
deliberate — monitors with different resolutions/DPI keep sizes that fit
each of them.

## Hotplug

A single per-window `monitor-added`/`monitor-removed` handler on the
`GdkDisplay` (`_preview_window_monitor_changed`, disconnected at destroy)
re-maximizes a maximized preview after a monitor-set change, guarded by
`close_prepared` against close/hotplug races.

## Platform specifics

- **Win32**: `DWMWA_CLOAK` hides the window until first paint (no flash at open);
  minimize button removed via `gdk_window_set_decorations()` after mapping. All under
  `#ifdef GDK_WINDOWING_WIN32`, `DwmSetWindowAttribute` resolved dynamically.
- **Quartz**: `dt_osx_disallow_fullscreen()` so maximize targets the chosen monitor.
- **Wayland**: no client positioning; placement is `default_size` + maximize hint only.

## Known limitations

- Only one preview is geometry-tracked at a time; resizing an older window records
  nothing.
- Monitor keys use model + geometry, not the physical connector: two identical
  panels swapped between ports inherit each other's records, and a layout change
  mid-session invalidates the affected key (both benign, see above).
- The `_external_geo[]` table drops the record when full and the key is unknown —
  acceptable for window previews.
- Color management still assumes the preview sits on the main window's monitor
  (FIXME in `_thumb_draw_image()`).
- The position restore is not possible on Wayland (protocol forbids client-side
  positioning); size and target monitor are restored, position is
  compositor-dependent.
## Preview Window Management

**Status:** Rewritten 2026-12-21 against the preview-window refactor of `17fdc5aad5`.

## Geometry tracking model

Two regimes, by design:

- **Main monitor** (the one hosting Ansel's main window): geometry lives in session RAM
  only (`_main_session_geo`). It is never written to disk. Every Ansel launch therefore
  starts with the preview centered at the default 420×420 (DPI-scaled) — restarting
  Ansel resets single-screen placement.
- **External monitors**: geometry is persisted under
  `ui_last/preview_geometry/<monitor model>` (x, y, width, height, maximized). Model
  names are used, not Linux monitor indices, so hot-plugging survives re-enumeration.
  A monitor that is absent keeps its record untouched: fallback opens never write to
  the absent monitor's entry, so its geometry restores when it is re-plugged within
  the same session.

Closing Ansel resets everything to the single-screen behavior above, deliberately:
persisting per-monitor state across sessions was rejected to keep the multi-external-
monitor case simple.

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

`_resolve_target_monitor()` priority: (1) external monitor used this session, still
connected; (2) monitor hosting the last preview, still connected; (3) main window's
monitor; (4) primary monitor. Priorities 1–2 are skipped on Wayland (no client-side
positioning).

`_apply_window_placement()` loads the resolved monitor's own record; on no match it
centers at default size **without writing any record**. All placement helpers only
*record* the target position (`_preview_has_target_pos/_preview_target_x/y`); the
single actual `gtk_window_move()` happens in `dt_preview_window_spawn()` after
mapping — pre-map moves are unreliable on X11/Win32. Maximize is applied after
`gtk_window_present()` for the same reason; the pre-map maximize on Wayland is only
a compositor hint (`default_size` set to monitor dimensions).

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
Un-maximizing restores the pre-maximize frame from the monitor's record.

## Hotplug

Per-window `monitor-added`/`monitor-removed` handlers on the `GdkDisplay`
(disconnected at destroy) re-maximize a maximized preview after a monitor-set change,
guarded by `close_prepared` against close/hotplug races.

## Platform specifics

- **Win32**: `DWMWA_CLOAK` hides the window until first paint (no flash at open);
  minimize button removed via `gdk_window_set_decorations()` after mapping. All under
  `#ifdef GDK_WINDOWING_WIN32`, `DwmSetWindowAttribute` resolved dynamically.
- **Quartz**: `dt_osx_disallow_fullscreen()` so maximize targets the chosen monitor.
- **Wayland**: no client positioning; placement is `default_size` + maximize hint only.

## Known limitations

- Only one preview is geometry-tracked at a time; resizing an older window records
  nothing.
- Identical monitor model strings are indistinguishable; `_preview_monitor_by_name()`
  returns the first match, which may be the wrong physical panel of a matched pair.
- Color management still assumes the preview sits on the main window's monitor
  (FIXME in `_thumb_draw_image()`).
- The position restore is not possible on Wayland (protocol forbids client-side positioning);
size and target monitor are restored, position is compositor-dependent.
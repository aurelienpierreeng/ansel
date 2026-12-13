## Preview Window Management

**Status:** Audited on 2026-12-12 against commit `e406fa0d77` (plus uncommitted changes to `src/gui/dtgtk/preview_window.c`).

## Window Lifecycle and Geometry Persistence

Preview windows are managed across the application session and tracked by `_preview_count` and `_last_opened_preview`:

- **Opening a preview window:** Whenever session geometry has already been recorded (`_preview_geometry.valid == TRUE`):
  - If the last state was **unmaximized**, the new window restores the stored size and—on backends supporting explicit positioning—the stored `(x, y)` coordinates on the target monitor.
  - If the last state was **maximized**, the new window opens maximized on the target monitor. On non-Wayland backends, `_apply_window_placement()` initializes `default_size` to the default `420 × 420` (scaled by DPI) before maximizing; on Wayland, it sets `default_size` to the target monitor's dimensions as a placement hint. In `dt_preview_window_spawn()`, `gtk_window_present()` is called before `gtk_window_maximize()` so the window manager maps and activates the window on the target monitor prior to maximizing.
- **Unmaximizing a pre-maximized preview:** When a preview window that opened maximized without stored unmaximized dimensions (`_preview_geometry.width == 0`) is unmaximized by the user, `_preview_window_state_changed()` resizes it to `420 × 420` (scaled by DPI), centers it on its current monitor (on non-Wayland backends), and updates `_preview_geometry` accordingly.
- **First launch:** At the start of an Ansel session (`_preview_geometry.valid == FALSE`), the first preview window opens at a default size (`420 × 420` scaled by DPI). On backends supporting explicit positioning (X11 / Win32), it is centered on the target monitor; on Wayland, initial placement is left to the compositor.
- **Closing preview windows:**
  - There is no stack or linked list of open previews. Only the most recently opened preview (`_last_opened_preview`) updates `_preview_geometry`.
  - Preview windows close via `_close_preview_popup()` (triggered by `Esc`, window close `delete-event`, or `DT_SIGNAL_IMAGE_REMOVED` when the displayed `imgid` is deleted from the database), which calls `_preview_window_prepare_close()` before `gtk_widget_destroy()`.
  - When `_last_opened_preview` closes, `_preview_window_prepare_close()` preserves its target monitor in `_preview_geometry`, sets `preview->close_prepared = TRUE`, and clears `_last_opened_preview = NULL`:
    - If closed **unmaximized** while mapped (`gtk_widget_get_mapped(dialog) == TRUE`), its final `(x, y)` position and `(width, height)` size are stored (`has_custom_bounds = TRUE` when differing from the `420 × 420` DPI-scaled default).
    - If closed **maximized** (`_preview_geometry.is_maximized == TRUE`), `_preview_geometry.width` and `_preview_geometry.height` are cleared to `0` and `has_custom_bounds` is reset to `FALSE` so any subsequent preview unmaximized later falls back to the centered `420 × 420` default.
  - Any older previews that remain open after `_last_opened_preview` closes are decoupled from geometry tracking and will not update `_preview_geometry` when moved, resized, or closed later.
  - Closing an older preview while `_last_opened_preview` is still open leaves `_preview_geometry` untouched.
  - `_preview_geometry` is preserved across the entire Ansel session even after all preview windows are closed (`_preview_count == 0`), so reopening a preview later restores the exact final state of the last opened window.
- **Focus behavior after closing:**
  - When other preview windows remain open (`_preview_count > 1`), `_preview_window_prepare_close()` does not explicitly call `gtk_window_present_with_time()` on another preview window, leaving focus handling to the window manager.
  - When the last open preview window closes (`_preview_count == 1`), `_preview_window_prepare_close()` explicitly presents the main Ansel window (`dt_gui_main_window()`).
- **Resizing and state guards:** A window can be resized using the window handles, down to a minimal size (`350 × 350` scaled by DPI), or maximized via the title bar decoration. `_preview_window_state_changed()` ignores unmapped/teardown events (`!gtk_widget_get_mapped(dialog)` or `close_prepared`), and `_preview_window_configure()` ignores events while `_preview_geometry.is_maximized` is `TRUE` (and rejects transitional full-screen frames) so startup or teardown transitions cannot overwrite stored restore bounds.

## Target Monitor Resolution

`_resolve_target_monitor()` selects the target `GdkMonitor` using the following priority order:

1. **Stored session monitor** (`_preview_geometry.session_monitor`), if still connected.
2. **Monitor containing the stored `(x, y)` coordinates**, when valid session geometry exists.
3. **Main Ansel window's monitor** (`dt_gui_main_window()`).
4. **Primary monitor** (`gdk_display_get_primary_monitor()`), as a final fallback.

## Multi-Monitor and Backend Placement Strategy

Window placement and platform configuration are resolved at runtime depending on the active GDK backend:

- **Non-Wayland backends (X11 / Win32):** `_apply_window_placement()` uses `gtk_window_move()` to position the window at the target monitor's origin (when maximized) or at the stored `(x, y)` coordinates (when unmaximized) before mapping. (While other non-Wayland backends such as Quartz enter this code path, explicit coordinate positioning is only reliably supported on X11 and Win32.)
- **Wayland:** The Wayland protocol does not allow clients to set arbitrary top-level window coordinates. `_apply_window_placement()` sets only `default_size` for normal windows and leaves placement to the compositor. For maximized windows, `_apply_window_placement()` still invokes `gtk_window_move()` toward the target monitor's origin before `gtk_window_maximize()`, but under Wayland this call is ignored or treated strictly as a non-binding hint—actual size and placement are determined solely by `default_size` (monitor dimensions) and `gtk_window_maximize()`.
- **Platform helpers:** `_preview_window_configure_quartz()` disables macOS native fullscreen before mapping (`dt_osx_disallow_fullscreen()`), and `_preview_window_configure_win32()` removes the minimize button from the Win32 title bar after realization (`gdk_window_set_decorations()`).

## Monitor Hotplug Handling

Monitor hotplug signals on `GdkDisplay` are handled at two levels:

- **Global display handler (`_preview_global_monitor_removed`):** Active for the lifetime of the preview subsystem (from first spawn to last close). Connected to `monitor-removed`, it clears `_preview_geometry.session_monitor` (`NULL`) if the disconnected display matches the tracked monitor, preventing dangling pointer dereferences even when no preview window is currently open.
- **Per-window handlers (`_preview_window_monitor_added` / `_preview_window_monitor_removed`):** Installed on each open preview window and disconnected on destroy.
  - On `monitor-removed`, the handler also clears `_preview_geometry.session_monitor` if it matches the removed monitor and re-applies `gtk_window_maximize()` if that preview window is currently maximized.
  - On `monitor-added`, the handler re-applies `gtk_window_maximize()` when a monitor is reconnected while that preview window is in a maximized state.
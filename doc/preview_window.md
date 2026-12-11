<!-- Verified: 2026-12-10 | Commit: <b22412ca2a-dirty> -->

# Preview Window Management

**Status:** Verified on 2026-12-10 against commit `b22412ca2a` (`src/gui/dtgtk/preview_window.c`). All lifecycle, multi-monitor placement, and hotplug behaviors confirmed against implementation.

## Window Lifecycle and Geometry Persistence

Preview windows are managed across the application session and tracked by `_preview_count` and `_last_opened_preview`:

- **Opening a preview window:** Whenever session geometry has already been recorded (`_preview_geometry.valid == TRUE`):
  - If the last state was **unmaximized**, the new window restores the stored size and—on backends supporting explicit positioning—the stored `(x, y)` coordinates on the target monitor.
  - If the last state was **maximized**, the new window restores its maximized state on the target monitor (using the monitor's dimensions rather than stored unmaximized coordinates).
- **First launch:** At the start of an Ansel session (`_preview_geometry.valid == FALSE`), the first preview window opens at a default size (`420 × 420` scaled by DPI). On backends supporting explicit positioning (X11 / Win32), it is centered on the target monitor; on Wayland, initial placement is left to the compositor.
- **Closing preview windows:**
  - There is no stack or linked list of open previews. Only the most recently opened preview (`_last_opened_preview`) updates `_preview_geometry`.
  - When `_last_opened_preview` closes while mapped (`gtk_widget_get_mapped(dialog) == TRUE`), `_preview_window_prepare_close()` captures its final monitor, unmaximized position/size (if applicable), and maximized state in `_preview_geometry`, then sets `_last_opened_preview = NULL`. Any older previews that remain open are decoupled from geometry tracking and will not update `_preview_geometry` when moved, resized, or closed later.
  - Closing an older preview while `_last_opened_preview` is still open leaves `_preview_geometry` untouched.
  - `_preview_geometry` is preserved across the entire Ansel session even after all preview windows are closed (`_preview_count == 0`), so reopening a preview later restores the exact final state of the last opened window.
- **Focus behavior after closing:**
  - When other preview windows remain open (`_preview_count > 1`), `_preview_window_prepare_close()` does not explicitly call `gtk_window_present_with_time()` on another preview window, leaving focus handling to the window manager.
  - When the last open preview window closes (`_preview_count == 1`), `_preview_window_prepare_close()` explicitly presents the main Ansel window (`dt_gui_main_window()`).
- **Resizing a preview window:** A window can be resized using the window handles, down to a minimal size (`350 × 350` scaled by DPI), or maximized via the title bar decoration.

## Target Monitor Resolution

`_resolve_target_monitor()` selects the target `GdkMonitor` using the following priority order:

1. **Stored session monitor** (`_preview_geometry.session_monitor`), if still connected.
2. **Monitor containing the stored `(x, y)` coordinates**, when valid session geometry exists.
3. **Main Ansel window's monitor** (`dt_gui_main_window()`).
4. **Primary monitor** (`gdk_display_get_primary_monitor()`), as a final fallback.

## Multi-Monitor and Backend Placement Strategy

Window placement is resolved at runtime depending on the active GDK backend:

- **Non-Wayland backends (X11 / Win32):** `_apply_window_placement()` uses `gtk_window_move()` to position the window directly at the target monitor's origin (when maximized) or at the stored `(x, y)` coordinates (when unmaximized) before mapping. (While other non-Wayland backends such as Quartz enter this code path, explicit coordinate positioning is only reliably supported on X11 and Win32.)
- **Wayland:** The Wayland protocol does not allow clients to set arbitrary top-level window coordinates. `_apply_window_placement()` sets only `default_size` for normal windows and leaves placement to the compositor. For maximized windows, `_apply_window_placement()` still invokes `gtk_window_move()` toward the target monitor's origin before `gtk_window_maximize()`, but under Wayland this call is ignored or treated strictly as a non-binding hint—actual size and placement are determined solely by `default_size` (monitor dimensions) and `gtk_window_maximize()`.

## Monitor Hotplug Handling

Monitor hotplug signals on `GdkDisplay` are handled at two levels:

- **Global display handler (`_preview_global_monitor_removed`):** Active for the lifetime of the preview subsystem (from first spawn to last close). Connected to `monitor-removed`, it clears `_preview_geometry.session_monitor` (`NULL`) if the disconnected display matches the tracked monitor, preventing dangling pointer dereferences even when no preview window is currently open.
- **Per-window handlers (`_preview_window_monitor_added` / `_preview_window_monitor_removed`):** Installed on each open preview window and disconnected on destroy.
  - On `monitor-removed`, the handler also clears `_preview_geometry.session_monitor` if it matches the removed monitor and re-applies `gtk_window_maximize()` if that preview window is currently maximized.
  - On `monitor-added`, the handler re-applies `gtk_window_maximize()` when a monitor is reconnected while that preview window is in a maximized state.

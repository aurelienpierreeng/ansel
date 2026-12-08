# Preview Window Management

## Window Lifecycle and Geometry Persistence

Preview windows are managed as a session stack tracked by `_preview_count` and `_last_opened_preview`:

- **Opening a preview window:** If at least one preview window is already open in the current session (`_preview_geometry.valid == TRUE`), the new window inherits the position, size, and maximized state of the most recently active (opened) preview window.
- **First launch:** When no preview window is currently open (`_preview_geometry.valid == FALSE`), the window opens at a default size (`420 × 420` scaled by DPI) centered on the target monitor.
- **Closing preview windows:** Closing a window updates the geometry state from the remaining open preview. When the last open preview window is closed (`_preview_count == 0`), `_preview_geometry` is reset so the next session starts fresh.
- **Resizing a preview window:** a window can be size adjusted using the window handles, either down to a minimal size (`350 x 350` scaled by DPI) or maximized via the title bar decoration.

## Multi-Monitor and Backend Placement Strategy

Window placement is resolved at runtime depending on the active GDK backend:

- **X11 / Win32 / Quartz:** The backend supports absolute window coordinates. `_apply_window_placement()` moves the window directly to the target monitor's origin (when maximized) or to the stored `(x, y)` coordinates before mapping.
- **Wayland:** The Wayland protocol does not allow clients to set arbitrary top-level window coordinates. `_apply_window_placement()` sets only `default_size` for normal windows and leaves placement to the compositor. For maximized windows, gtk_window_move() places the window at the target monitor's origin (with default_size set to the monitor dimensions) as a hint before gtk_window_maximize().

## Monitor Hotplug Handling

The preview window listens to `monitor-added` and `monitor-removed` signals on `GdkDisplay`:

- **`monitor-removed`:** Nullifies the stored `GdkMonitor *` pointer if the disconnected display matches the tracked monitor, preventing dangling pointer dereferences.
- **`monitor-added`:** Re-applies maximization when a monitor is reconnected while the preview window is in a maximized state.

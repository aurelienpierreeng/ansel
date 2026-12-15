/*
    This file is part of the Ansel project.
    Copyright (C) 2025 Aurélien PIERRE.
    Copyright (C) 2026 Guillaume Stutin.
    Copyright (C) 2026 Roland Sahli.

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
#include "common/logging.h"
#include "colorprofiles/colorspaces.h"   // dt_colorprofiles_xyz_to_display()
#include "common/colorspaces_inline_conversions.h"   // dt_Lab_to_XYZ
#include "common/conf.h"
#include "system/macros.h"
#include "system/mem_alloc.h"
#include "system/simd.h"
#include "common/times.h"
#include "control/signal.h"
#include "gui/application.h"
#include "control/control.h"
#include "control/user_message.h"
#include "caches/image_cache.h"
#include "views/view.h"
#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>
#include "widgets/widget_settings.h"

#ifdef GDK_WINDOWING_QUARTZ
#include "osx/osx.h" // conditional-ok: only dt_osx_disallow_fullscreen(), called under the same #ifdef
#endif

#ifdef GDK_WINDOWING_WIN32
#include <gdk/gdkwin32.h>
#include <windows.h>

#ifndef DWMWA_CLOAK
#define DWMWA_CLOAK 13
#endif

typedef HRESULT (WINAPI *PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);

static void _win32_set_cloak(GtkWidget *dialog, BOOL cloak)
{
  GdkWindow *gdk_win = gtk_widget_get_window(dialog);
  if(IS_NULL_PTR(gdk_win)) return;

  HMODULE dwm = GetModuleHandleA("dwmapi.dll");
  if(IS_NULL_PTR(dwm)) dwm = LoadLibraryA("dwmapi.dll");
  if(IS_NULL_PTR(dwm)) return;

  PFN_DwmSetWindowAttribute set_attr =
      (PFN_DwmSetWindowAttribute)GetProcAddress(dwm, "DwmSetWindowAttribute");
  if(!IS_NULL_PTR(set_attr))
  {
    HWND hwnd = GDK_WINDOW_HWND(gdk_win);
    set_attr(hwnd, DWMWA_CLOAK, &cloak, sizeof(cloak));
  }
}

static void _win32_uncloak_after_paint(GdkFrameClock *clock, gpointer user_data)
{
  GtkWidget *dialog = GTK_WIDGET(user_data);
  _win32_set_cloak(dialog, FALSE);
  g_signal_handlers_disconnect_by_func(clock, _win32_uncloak_after_paint, user_data);
}

static void _win32_cloak_on_realize(GtkWidget *dialog, gpointer user_data __attribute__((unused)))
{
  _win32_set_cloak(dialog, TRUE);
  GdkFrameClock *clock = gtk_widget_get_frame_clock(dialog);
  if(!IS_NULL_PTR(clock))
    g_signal_connect(clock, "after-paint", G_CALLBACK(_win32_uncloak_after_paint), dialog);
}
#endif

/* Return TRUE if the active GDK display uses the Wayland backend. */
static gboolean _preview_backend_is_wayland(void)
{
#ifdef GDK_WINDOWING_WAYLAND
  GdkDisplay *display = gdk_display_get_default();
  if(!IS_NULL_PTR(display) && GDK_IS_WAYLAND_DISPLAY(display))
    return TRUE;
#endif
  return FALSE;
}

static void _preview_window_configure_quartz(GtkWidget *dialog __attribute__((unused)))
{
#ifdef GDK_WINDOWING_QUARTZ
  /* Disable macOS native fullscreen so window maximize targets the chosen monitor. */
  dt_osx_disallow_fullscreen(dialog);
#endif
}

static void _preview_window_configure_win32(GdkWindow *gdk_win __attribute__((unused)))
{
#ifdef GDK_WINDOWING_WIN32
  /* Win32: remove the minimize button from the title bar. */
  gdk_window_set_decorations(gdk_win,
      GDK_DECOR_BORDER | GDK_DECOR_TITLE | GDK_DECOR_RESIZEH

    | GDK_DECOR_MENU   | GDK_DECOR_MAXIMIZE);
#endif
}

typedef struct dt_preview_window_t
{
  int32_t imgid;
  cairo_surface_t *surface;
  dt_view_image_surface_fetcher_t fetcher;
  GtkWidget *area;
  GtkWidget *dialog;
  gboolean close_prepared;
  gboolean maximized;
  int width;
  int height;
} dt_preview_window_t;

typedef struct dt_preview_window_geometry_t
{
  int x;
  int y;
  int width;
  int height;
  gboolean is_maximized;
  GdkMonitor *session_monitor; /* Physical monitor identity — portable across all backends */
  gboolean valid;
  gboolean has_custom_bounds;
} dt_preview_window_geometry_t;

static dt_preview_window_geometry_t _preview_geometry = { 0 };
static dt_preview_window_t *_last_opened_preview = NULL;
static int _preview_count = 0;

/*signature compatible with VOID__VOID
 * Forward declaration*/
static void _preview_redraw(gpointer instance, gpointer user_data);

static inline void _preview_get_default_size(int *width, int *height)
{
  *width = DT_PIXEL_APPLY_DPI(420);
  *height = DT_PIXEL_APPLY_DPI(420);
}

/* Return the GdkMonitor currently hosting widget, or NULL if unrealized. */
static GdkMonitor *_preview_get_window_monitor(GtkWidget *widget)
{
  GdkWindow *gdk_win = gtk_widget_get_window(widget);
  if(IS_NULL_PTR(gdk_win))
    return NULL;

  GdkDisplay *display = gtk_widget_get_display(widget);
  return IS_NULL_PTR(display) ? NULL : gdk_display_get_monitor_at_window(display, gdk_win);
}

/* Update session_monitor to the monitor currently hosting widget, if valid. */
static GdkMonitor *_preview_geometry_update_monitor(GtkWidget *widget)
{
  GdkMonitor *mon = _preview_get_window_monitor(widget);
  if(!IS_NULL_PTR(mon))
    _preview_geometry.session_monitor = mon;
  return mon;
}

/* Center window on monitor geometry at the default 420x420 size. */
static void _center_default_window(GtkWindow *window, const GdkRectangle *geometry,
                                   const gboolean is_wayland, const gboolean resize_mapped)
{
  int def_w = 0;
  int def_h = 0;
  _preview_get_default_size(&def_w, &def_h);

  const int center_x = geometry->x + (geometry->width - def_w) / 2;
  const int center_y = geometry->y + (geometry->height - def_h) / 2;

  if(resize_mapped)
    gtk_window_resize(window, def_w, def_h);
  else
    gtk_window_set_default_size(window, def_w, def_h);

  if(!is_wayland)
    gtk_window_move(window, center_x, center_y);

  if(resize_mapped)
  {
    _preview_geometry.x = center_x;
    _preview_geometry.y = center_y;
    _preview_geometry.width = def_w;
    _preview_geometry.height = def_h;
  }
}

/* Record the window's monitor identity, plus position and size when not maximized. */
static void _preview_window_store_geometry(GtkWidget *dialog, const dt_preview_window_t *preview)
{
  GdkMonitor *mon = _preview_geometry_update_monitor(dialog);

  GdkWindow *gdk_win = gtk_widget_get_window(dialog);
  const gboolean live_maximized = !IS_NULL_PTR(gdk_win)
    && (gdk_window_get_state(gdk_win) & GDK_WINDOW_STATE_MAXIMIZED) != 0;

  if(preview->maximized || live_maximized)
  {
    _preview_geometry.valid = TRUE;
    return;
  }

  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  gtk_window_get_position(GTK_WINDOW(dialog), &x, &y);
  gtk_window_get_size(GTK_WINDOW(dialog), &width, &height);

  /* Ignore transitional full-screen/sub-maximized frames emitted before
   * GDK_WINDOW_STATE_MAXIMIZED settles on X11/Win32. */
  if(!IS_NULL_PTR(mon))
  {
    GdkRectangle mon_geo;
    gdk_monitor_get_geometry(mon, &mon_geo);
    if(width >= mon_geo.width - 20 && height >= mon_geo.height - 40)
    {
      _preview_geometry.valid = TRUE;
      return;
    }
  }

  int def_w = 0;
  int def_h = 0;
  _preview_get_default_size(&def_w, &def_h);

  _preview_geometry.x = x;
  _preview_geometry.y = y;
  _preview_geometry.width = width;
  _preview_geometry.height = height;
  _preview_geometry.valid = TRUE;
  if(width != def_w || height != def_h)
    _preview_geometry.has_custom_bounds = TRUE;
}

static gboolean _preview_window_state_changed(GtkWidget *dialog, GdkEventWindowState *event, gpointer user_data)
{
  dt_preview_window_t *preview = (dt_preview_window_t *)user_data;

  if(!gtk_widget_get_mapped(dialog)) return FALSE;
  const gboolean maximized = (event->new_window_state & GDK_WINDOW_STATE_MAXIMIZED) != 0;
  preview->maximized = maximized;

  if(preview != _last_opened_preview)
    return FALSE;

  GdkMonitor *mon = _preview_geometry_update_monitor(dialog);

  if(event->changed_mask & GDK_WINDOW_STATE_MAXIMIZED)
  {
    _preview_geometry.is_maximized = maximized;

    if(maximized && !_preview_geometry.has_custom_bounds)
    {
      _preview_geometry.width = 0;
      _preview_geometry.height = 0;
    }
    else if(!maximized && _preview_geometry.width == 0 && !IS_NULL_PTR(mon))
    {
      GdkRectangle geometry;
      gdk_monitor_get_geometry(mon, &geometry);
      _center_default_window(GTK_WINDOW(dialog), &geometry, _preview_backend_is_wayland(), TRUE);
    }
  }

  return FALSE;
}

/* Record geometry changes for the most recently opened preview window. */
static gboolean _preview_window_configure(GtkWidget *dialog,
                                          GdkEventConfigure *event __attribute__((unused)),
                                          gpointer user_data)
{
  const dt_preview_window_t *preview = (dt_preview_window_t *)user_data;

  if(preview->close_prepared || preview != _last_opened_preview
     || !gtk_widget_get_mapped(dialog) || _preview_geometry.is_maximized)
    return FALSE;

  _preview_window_store_geometry(dialog, preview);
  return FALSE;
}

/* Re-maximize a maximized preview window when a monitor is connected. */
static void _preview_window_monitor_added(GdkDisplay *display __attribute__((unused)),
                                          GdkMonitor *monitor __attribute__((unused)),
                                          gpointer user_data)
{
  dt_preview_window_t *preview = (dt_preview_window_t *)user_data;
  if(preview->maximized)
    gtk_window_maximize(GTK_WINDOW(preview->dialog));
}

/* Re-maximize the preview window on the fallback monitor if needed on monitor unplug. */
static void _preview_window_monitor_removed(GdkDisplay *display __attribute__((unused)),
                                            GdkMonitor *monitor __attribute__((unused)),
                                            gpointer user_data)
{
  dt_preview_window_t *preview = (dt_preview_window_t *)user_data;
  if(preview->maximized)
    gtk_window_maximize(GTK_WINDOW(preview->dialog));
}

/* Global handler: clears the stored monitor pointer if it matches the removed one.
 * Active for the entire lifetime of the preview subsystem (first spawn -> last close). */
static void _preview_global_monitor_removed(GdkDisplay *display __attribute__((unused)),
                                            GdkMonitor *monitor,
                                            gpointer user_data __attribute__((unused)))
{
  if(_preview_geometry.session_monitor == monitor)
    _preview_geometry.session_monitor = NULL;
}

static void _preview_window_prepare_close(GtkWidget *dialog, dt_preview_window_t *preview)
{
  if(preview->close_prepared) return;

  if(preview == _last_opened_preview)
  {
    _preview_geometry_update_monitor(dialog);

    if(preview->maximized || _preview_geometry.is_maximized)
    {
      /* Closed while maximized: preserve is_maximized = TRUE and session_monitor,
       * but clear unmaximized bounds so unmaximizing later centers at 420x420. */
      _preview_geometry.is_maximized = TRUE;
      _preview_geometry.width = 0;
      _preview_geometry.height = 0;
      _preview_geometry.has_custom_bounds = FALSE;
      _preview_geometry.valid = TRUE;
    }
    else if(gtk_widget_get_mapped(dialog))
    {
      _preview_window_store_geometry(dialog, preview);
    }
    _last_opened_preview = NULL;
  }

  /* Mark as closing before widget destruction so teardown events are ignored. */
  preview->close_prepared = TRUE;

  if(_preview_count == 1)
  {
    GtkWidget *main_window = dt_gui_main_window();
    if(!IS_NULL_PTR(main_window))
      gtk_window_present_with_time(GTK_WINDOW(main_window), gtk_get_current_event_time());
  }
}

static void _close_preview_popup(GtkWidget *dialog, gpointer data);

/* Destroy the preview window when its displayed image version is removed from the DB. */
static void _preview_image_removed(gpointer instance __attribute__((unused)),
                                   int32_t removed_id,
                                   gpointer user_data)
{
  dt_preview_window_t *preview = (dt_preview_window_t *)user_data;

  if(IS_NULL_PTR(preview) || preview->close_prepared) return;

  if(preview->imgid == removed_id)
    _close_preview_popup(preview->dialog, preview);
}

static void _preview_window_destroy(GtkWidget *dialog, gpointer user_data)
{
  dt_preview_window_t *preview = (dt_preview_window_t *)user_data;
#ifdef GDK_WINDOWING_WIN32
  GdkFrameClock *clock = gtk_widget_get_frame_clock(dialog);
  if(!IS_NULL_PTR(clock))
    g_signal_handlers_disconnect_by_func(clock, _win32_uncloak_after_paint, dialog);
#endif
  // Disconnect from DARKROOM_UI_CHANGED before freeing: otherwise the handler keeps
  // firing with a dangling `preview` pointer and crashes on the next UI change
  // (e.g. moving the border-size slider).
  DT_DEBUG_CONTROL_SIGNAL_DISCONNECT(dt_control_signal_get_global(), G_CALLBACK(_preview_redraw), preview);
  DT_DEBUG_CONTROL_SIGNAL_DISCONNECT(dt_control_signal_get_global(), G_CALLBACK(_preview_image_removed), preview);

  /* Disconnect both monitor handlers separately. */
  GdkDisplay *display = gtk_widget_get_display(dialog);
  g_signal_handlers_disconnect_by_func(display, G_CALLBACK(_preview_window_monitor_added), preview);
  g_signal_handlers_disconnect_by_func(display, G_CALLBACK(_preview_window_monitor_removed), preview);
  dt_view_image_surface_fetcher_cleanup(&preview->fetcher);

  dt_free(preview);

  _preview_count--;
  if(_preview_count == 0)
  {
    g_signal_handlers_disconnect_by_func(display,
                                         G_CALLBACK(_preview_global_monitor_removed), NULL);
    /* Redundant with prepare_close (head is always the last alive), but guards
     * against a dangling pointer if close/destroy ordering ever changes. */
    _last_opened_preview = NULL;
  }
}

static void _close_preview_popup(GtkWidget *dialog, gpointer data)
{
  dt_preview_window_t *preview = (dt_preview_window_t *)data;
  _preview_window_prepare_close(dialog, preview);
  gtk_widget_destroy(dialog);
}

static gboolean _preview_window_delete(GtkWidget *dialog, GdkEvent *event __attribute__((unused)), gpointer user_data)
{
  _close_preview_popup(dialog, user_data);
  return TRUE;
}

static gboolean _preview_key_press_handler(GtkWidget *widget, GdkEventKey *event, gpointer user_data)
{
  if(event->keyval == GDK_KEY_Escape)
  {
    _close_preview_popup(widget, user_data);
    return TRUE;
  }
  return FALSE;
}

static void _preview_window_size_allocate(GtkWidget *widget, GtkAllocation *allocation, gpointer user_data)
{
  dt_preview_window_t *preview = (dt_preview_window_t *)user_data;
  if(IS_NULL_PTR(preview) || IS_NULL_PTR(allocation)) return;
  if(allocation->width < 2 || allocation->height < 2) return;
  if(preview->width == allocation->width && preview->height == allocation->height) return;

  preview->width = allocation->width;
  preview->height = allocation->height;

  /* The async fetcher can stop its current pixelpipe through the request-owned
   * shutdown flag. Trigger that as soon as the popup size changes so we don't
   * keep rendering a surface for an obsolete allocation. */
  dt_view_image_surface_fetcher_invalidate(&preview->fetcher, &preview->surface);
  gtk_widget_queue_draw(widget);
}

// TODO: we color-manage the preview window assuming it sits on the same screen as the main window
// Will need to grab the color profile of the actual monitor where it sits.
static void _colormanage_ui_color(const float L, const float a, const float b, dt_aligned_pixel_t RGB)
{
  dt_aligned_pixel_t Lab = { L, a, b, 1.f };
  dt_aligned_pixel_t XYZ = { 0.f, 0.f, 0.f, 1.f };
  dt_Lab_to_XYZ(Lab, XYZ);
  dt_colorprofiles_xyz_to_display(XYZ, RGB);
}

static gboolean
_thumb_draw_image(GtkWidget *widget, cairo_t *cr, gpointer user_data)
{
  dt_preview_window_t *preview = (dt_preview_window_t *)user_data;
  if(IS_NULL_PTR(preview)) return TRUE;

  const double start = dt_get_wtime();

  int w = gtk_widget_get_allocated_width(widget);
  int h = gtk_widget_get_allocated_height(widget);

  // Paint background
  dt_aligned_pixel_t bg_color;
  _colormanage_ui_color((float)dt_conf_get_int("display/brightness"), 0.f, 0.f, bg_color);
  
  cairo_set_source_rgb(cr, (double)bg_color[0], (double)bg_color[1], (double)bg_color[2]);
  cairo_paint(cr);

  int borders = DT_PIXEL_APPLY_DPI(dt_conf_get_int("plugins/darkroom/ui/border_size"));
  w -= 2 * borders;
  h -= 2 * borders;
  if(w <= 0 || h <= 0)
    return TRUE;

  // FIXME: this gets the color-managed image surface using the color profile of the monitor
  // where the main window sits. Need to detect the monitor of the preview window instead.
  const dt_view_surface_value_t res =
      dt_view_image_get_surface_async(&preview->fetcher, preview->imgid, w, h, &preview->surface, widget, 0);

  if(!IS_NULL_PTR(preview->surface) && res == DT_VIEW_SURFACE_OK)
  {
    // The image is immediately available
    int width = cairo_image_surface_get_width(preview->surface);
    int height = cairo_image_surface_get_height(preview->surface);
    double sx = 1.0, sy = 1.0;
    cairo_surface_get_device_scale(preview->surface, &sx, &sy);
    const double logical_width = width / sx;
    const double logical_height = height / sy;

    // we draw the image
    cairo_save(cr);
    double x_offset = (w - logical_width) / 2. + borders;
    double y_offset = (h - logical_height) / 2. + borders;
    cairo_set_source_surface(cr, preview->surface, x_offset, y_offset);

    // get the transparency value
    GdkRGBA im_color;
    GtkStyleContext *context = gtk_widget_get_style_context(widget);
    gtk_style_context_get_color(context, gtk_widget_get_state_flags(widget), &im_color);
    cairo_paint_with_alpha(cr, im_color.alpha);

    // and eventually the image border
    gtk_render_frame(context, cr, borders, borders, w, h);
    cairo_restore(cr);
  }
  else
  {
    dt_control_draw_busy_msg(cr, w, h);
  }

  dt_print(DT_DEBUG_LIGHTTABLE, "Redrawing the preview window for %i in %0.04f sec\n", preview->imgid,
    dt_get_wtime() - start);

  return TRUE;
}

/* Definition, compatible with VOID__VOID */
static void _preview_redraw(gpointer instance __attribute__((unused)), gpointer user_data)
{
  dt_preview_window_t *preview = (dt_preview_window_t *)user_data;
  if(!IS_NULL_PTR(preview) && !IS_NULL_PTR(preview->area))
    gtk_widget_queue_draw(preview->area);
}

/* Resolve the target monitor from stored geometry, falling back to the main window or primary output. */
static GdkMonitor *_resolve_target_monitor(GtkWidget *window, const dt_preview_window_geometry_t *geo)
{
  GdkDisplay *display = gtk_widget_get_display(window);

  /* Priority 1: Stored monitor handle from the active session. */
  if(!IS_NULL_PTR(geo->session_monitor))
    return geo->session_monitor;

  /* Priority 2: Derive monitor from stored position (only meaningful on X11/Win32). */
  if(geo->valid && !_preview_backend_is_wayland())
  {
    GdkMonitor *m = gdk_display_get_monitor_at_point(display, geo->x, geo->y);
    if(!IS_NULL_PTR(m)) return m;
  }

  /* Priority 3: Monitor hosting the main application window. */
  GtkWidget *main_win = dt_gui_main_window();
  if(!IS_NULL_PTR(main_win))
  {
    GdkMonitor *m = _preview_get_window_monitor(main_win);
    if(!IS_NULL_PTR(m)) return m;
  }

  /* Priority 4: Primary monitor. */
  return gdk_display_get_primary_monitor(display);
}

/* Apply initial window position and default size before mapping (maximize is deferred until after mapping). */
static void _apply_window_placement(GtkWindow *window, const dt_preview_window_geometry_t *geo)
{
  GdkMonitor *target_monitor = _resolve_target_monitor(GTK_WIDGET(window), geo);
  if(IS_NULL_PTR(target_monitor)) return;

  GdkRectangle geometry;
  gdk_monitor_get_geometry(target_monitor, &geometry);

  const gboolean is_wayland = _preview_backend_is_wayland();

  if(geo->valid && geo->is_maximized && is_wayland)
  {
    /* Wayland: hint target monitor via full monitor dimensions before maximizing. */
    gtk_window_move(window, geometry.x, geometry.y);
    gtk_window_set_default_size(window, geometry.width, geometry.height);
  }
  else if(geo->valid && !geo->is_maximized)
  {
    if(!is_wayland)
      gtk_window_move(window, geo->x, geo->y);
    gtk_window_set_default_size(window, geo->width, geo->height);
  }
  else
  {
    /* Default placement or X11/Win32 unmaximize fallback: centered 420x420. */
    _center_default_window(window, &geometry, is_wayland, FALSE);
  }
}

void dt_preview_window_spawn(const int32_t imgid)
{
  const dt_image_t *img = dt_image_cache_get(imgid, 'r');
  if(IS_NULL_PTR(img))
  {
    dt_print(DT_DEBUG_CONTROL, "Preview window: image %d not found in cache\n", imgid);
    return;
  }

  gchar *name = g_strdup_printf(_("Ansel - Preview : %s [%d]"), img->filename, img->version);
  dt_image_cache_read_release(img);

  dt_preview_window_t *preview = g_malloc0(sizeof(dt_preview_window_t));
  preview->imgid = imgid;
  dt_view_image_surface_fetcher_init(&preview->fetcher);
  _preview_count++;
  if(_preview_count == 1)
  {
    GdkDisplay *display = gdk_display_get_default();
    if(!IS_NULL_PTR(display))
      g_signal_connect(display, "monitor-removed",
                       G_CALLBACK(_preview_global_monitor_removed), NULL);
  }

  _last_opened_preview = preview;

  GtkWidget *dialog = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  preview->dialog = dialog;
  gtk_window_set_title(GTK_WINDOW(dialog), name);
  dt_free(name);

  _preview_window_configure_quartz(dialog);

  gtk_window_set_transient_for(GTK_WINDOW(dialog), GTK_WINDOW(dt_gui_main_window()));

  /* Apply cross-platform placement strategy. */
  _apply_window_placement(GTK_WINDOW(dialog), &_preview_geometry);

  /* --- SIGNAL CONNECTIONS --- */
  g_signal_connect(G_OBJECT(dialog), "delete-event", G_CALLBACK(_preview_window_delete), preview);
  g_signal_connect(G_OBJECT(dialog), "destroy", G_CALLBACK(_preview_window_destroy), preview);
  g_signal_connect(G_OBJECT(dialog), "window-state-event", G_CALLBACK(_preview_window_state_changed), preview);
  g_signal_connect(G_OBJECT(dialog), "configure-event", G_CALLBACK(_preview_window_configure), preview);
  g_signal_connect(G_OBJECT(dialog), "key-press-event", G_CALLBACK(_preview_key_press_handler), preview);
#ifdef GDK_WINDOWING_WIN32
  g_signal_connect(G_OBJECT(dialog), "realize", G_CALLBACK(_win32_cloak_on_realize), NULL);
#endif

  GdkDisplay *display = gtk_widget_get_display(dialog);
  /* Split handlers: added re-maximizes, removed nullifies the stale monitor pointer. */
  g_signal_connect(display, "monitor-added", G_CALLBACK(_preview_window_monitor_added), preview);
  g_signal_connect(display, "monitor-removed", G_CALLBACK(_preview_window_monitor_removed), preview);

  GtkWidget *main_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_container_add(GTK_CONTAINER(dialog), main_box);

  preview->area = gtk_drawing_area_new();
  gtk_widget_set_hexpand(preview->area, TRUE);
  gtk_widget_set_vexpand(preview->area, TRUE);
  gtk_widget_set_halign(preview->area, GTK_ALIGN_FILL);
  gtk_widget_set_valign(preview->area, GTK_ALIGN_FILL);
  gtk_widget_set_size_request(preview->area, DT_PIXEL_APPLY_DPI(350), DT_PIXEL_APPLY_DPI(350));
  gtk_box_pack_start(GTK_BOX(main_box), preview->area, TRUE, TRUE, 0);
  g_signal_connect(G_OBJECT(preview->area), "draw", G_CALLBACK(_thumb_draw_image), preview);
  g_signal_connect(G_OBJECT(preview->area), "size-allocate", G_CALLBACK(_preview_window_size_allocate), preview);
  DT_DEBUG_CONTROL_SIGNAL_CONNECT(dt_control_signal_get_global(), DT_SIGNAL_DARKROOM_UI_CHANGED,
                                  G_CALLBACK(_preview_redraw), preview);
  DT_DEBUG_CONTROL_SIGNAL_CONNECT(dt_control_signal_get_global(), DT_SIGNAL_IMAGE_REMOVED,
                                  G_CALLBACK(_preview_image_removed), preview);

  gtk_widget_set_visible(preview->area, TRUE);

  /* Captures the restore state BEFORE displaying the window (mapping signals) */
  const gboolean restore_maximized = (_preview_geometry.valid && _preview_geometry.is_maximized);
  preview->maximized = restore_maximized;

  gtk_widget_show_all(dialog);

  /* After mapping, update the monitor identity from the realized window. */
  GdkWindow *gdk_win = gtk_widget_get_window(dialog);
  if(!IS_NULL_PTR(gdk_win))
    _preview_window_configure_win32(gdk_win);

  if(IS_NULL_PTR(_preview_geometry.session_monitor))
    _preview_geometry_update_monitor(dialog);

  gdk_display_flush(display);

  gtk_window_present(GTK_WINDOW(dialog));

  /* Maximize after presenting so the WM/compositor assigns the target monitor and honors maximize. */
  if(restore_maximized)
    gtk_window_maximize(GTK_WINDOW(dialog));
}

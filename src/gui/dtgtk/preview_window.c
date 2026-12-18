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
#include <gdk/gdkwin32.h> // conditional-ok: Win32-only header, used under the same #ifdef
#include <windows.h> // conditional-ok: Win32-only header, used under the same #ifdef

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
  const gboolean is_wayland_display = GDK_IS_WAYLAND_DISPLAY(display);
  if(!IS_NULL_PTR(display) && is_wayland_display)
    return TRUE;
#endif
  return FALSE;
}

typedef struct dt_preview_window_t
{
  int32_t imgid;
  cairo_surface_t *surface;
  dt_view_image_surface_fetcher_t fetcher;
  GtkWidget *area;
  GtkWidget *dialog;
  gboolean close_prepared;
  int width;
  int height;
} dt_preview_window_t;

/* Geometry remembered for ONE monitor. Persisted under
 * ui_last/preview_geometry/<monitor model>, so each monitor keeps its own
 * last-used placement across sessions; a monitor that is absent simply keeps
 * its entry untouched (stale entries are left on purpose, see
 * doc/preview_window.md). */
typedef struct dt_preview_window_geometry_t
{
  int x;
  int y;
  int width;
  int height;
  gboolean is_maximized;
  gboolean valid;   /* TRUE once a record has been loaded or measured. */
} dt_preview_window_geometry_t;

/* Margin under which a measured frame is considered a transitional
 * sub-maximized artifact (WM frame emitted before GDK_WINDOW_STATE_MAXIMIZED
 * settles on X11/Win32) and is not recorded as a real geometry. */
#define PREVIEW_MAXIMIZE_WIDTH_TOLERANCE 20
#define PREVIEW_MAXIMIZE_HEIGHT_TOLERANCE 40
#define PREVIEW_LAST_MONITOR_CONF "ui_last/preview_geometry/last_monitor"

/* Geometry of the monitor the CURRENT preview was placed for. */
static dt_preview_window_geometry_t _preview_geometry = { 0 };
static gchar _preview_monitor_name[64] = { 0 };
/* In-memory geometry for the main monitor during the current session only. */
static dt_preview_window_geometry_t _main_session_geo = { 0 };
/* TRUE when the current preview matched a saved or session geometry record. */
static gboolean _preview_placement_matched = FALSE;
static gboolean _preview_has_target_pos = FALSE;
static int _preview_target_x = 0;
static int _preview_target_y = 0;

static dt_preview_window_t *_last_opened_preview = NULL;
static int _preview_count = 0;

/* Signature compatible with VOID__VOID. Forward declaration. */
static void _preview_redraw(gpointer instance, gpointer user_data);

static inline void _preview_get_default_size(int *width, int *height)
{
  *width = (int)DT_PIXEL_APPLY_DPI(420.0);
  *height = (int)DT_PIXEL_APPLY_DPI(420.0);
}

/* Load a monitor's persisted geometry record. Returns TRUE if one exists. */
static gboolean _preview_geometry_conf_load(const gchar *monitor_name,
                                            dt_preview_window_geometry_t *geo)
{
  memset(geo, 0, sizeof(*geo));
  if(IS_NULL_PTR(monitor_name) || monitor_name[0] == '\0') return FALSE;

  gchar *tmp = g_strdup_printf("ui_last/preview_geometry/%s/width", monitor_name);
  geo->width = dt_conf_get_int(tmp);
  g_free(tmp);
  if(geo->width <= 0) return FALSE;   /* no record for this monitor */

  tmp = g_strdup_printf("ui_last/preview_geometry/%s/x", monitor_name);
  geo->x = dt_conf_get_int(tmp);
  g_free(tmp);
  tmp = g_strdup_printf("ui_last/preview_geometry/%s/y", monitor_name);
  geo->y = dt_conf_get_int(tmp);
  g_free(tmp);
  tmp = g_strdup_printf("ui_last/preview_geometry/%s/height", monitor_name);
  geo->height = dt_conf_get_int(tmp);
  g_free(tmp);
  tmp = g_strdup_printf("ui_last/preview_geometry/%s/maximized", monitor_name);
  geo->is_maximized = dt_conf_get_int(tmp) != 0;
  g_free(tmp);

  geo->valid = TRUE;
  return TRUE;
}

/* Persist a monitor's geometry record. */
static void _preview_geometry_conf_save(const gchar *monitor_name,
                                        const dt_preview_window_geometry_t *geo)
{
  if(IS_NULL_PTR(monitor_name) || monitor_name[0] == '\0') return;

  gchar *tmp = g_strdup_printf("ui_last/preview_geometry/%s/x", monitor_name);
  dt_conf_set_int(tmp, geo->x);
  g_free(tmp);
  tmp = g_strdup_printf("ui_last/preview_geometry/%s/y", monitor_name);
  dt_conf_set_int(tmp, geo->y);
  g_free(tmp);
  tmp = g_strdup_printf("ui_last/preview_geometry/%s/width", monitor_name);
  dt_conf_set_int(tmp, geo->width);
  g_free(tmp);
  tmp = g_strdup_printf("ui_last/preview_geometry/%s/height", monitor_name);
  dt_conf_set_int(tmp, geo->height);
  g_free(tmp);
  tmp = g_strdup_printf("ui_last/preview_geometry/%s/maximized", monitor_name);
  dt_conf_set_int(tmp, geo->is_maximized ? 1 : 0);
  g_free(tmp);
}

/* Return the GdkMonitor currently hosting widget, or NULL if unrealized. */
static GdkMonitor *_preview_get_window_monitor(GtkWidget *widget)
{
  GdkWindow *gdk_win = gtk_widget_get_window(widget);
  if(IS_NULL_PTR(gdk_win)) return NULL;

  GdkDisplay *display = gtk_widget_get_display(widget);
  return IS_NULL_PTR(display) ? NULL : gdk_display_get_monitor_at_window(display, gdk_win);
}

/**
 * Copy the display-model string of @p mon into @p buf, or set an empty string
 * when @p mon is unavailable. Model names are stored instead of Linux indices.
 */
static void _preview_get_monitor_name(GdkMonitor *mon, gchar *buf, const gsize len)
{
  buf[0] = '\0';
  if(IS_NULL_PTR(mon)) return;
  const gchar *model = gdk_monitor_get_model(mon);
  if(!IS_NULL_PTR(model))
    g_strlcpy(buf, model, len);
}

/**
 * Look up a connected monitor on @p display by model string @p name so
 * hot-plugging never relies on volatile Linux monitor indices.
 */
static GdkMonitor *_preview_monitor_by_name(GdkDisplay *display, const gchar *name)
{
  if(name[0] == '\0') return NULL;
  /* Loop over currently connected monitors, looking for the first output whose
   * GDK model name matches the persisted monitor name. */
  const int count = gdk_display_get_n_monitors(display);
  for(int i = 0; i < count; i++)
  {
    GdkMonitor *m = gdk_display_get_monitor(display, i);
    const gchar *model = IS_NULL_PTR(m) ? NULL : gdk_monitor_get_model(m);
    if(!IS_NULL_PTR(model) && g_strcmp0(model, name) == 0)
      return m;
  }
  return NULL;
}

/* Center window on monitor geometry at the default 420x420 size. */
static void _center_default_window(GtkWindow *window, const GdkRectangle *geometry,
                                   const gboolean is_wayland)
{
  int def_w = 0;
  int def_h = 0;
  _preview_get_default_size(&def_w, &def_h);

  gtk_window_set_default_size(window, def_w, def_h);
  if(!is_wayland)
  {
    const int center_x = geometry->x + (geometry->width - def_w) / 2;
    const int center_y = geometry->y + (geometry->height - def_h) / 2;
    _preview_target_x = center_x;
    _preview_target_y = center_y;
    _preview_has_target_pos = TRUE;
    gtk_window_move(window, center_x, center_y);
  }
}

/* Persist geometry on disk only when closing on an external monitor; keep the
 * main monitor's geometry in session RAM so each Ansel launch starts fresh. */
static void _preview_window_store_geometry(GtkWidget *dialog)
{
  GdkMonitor *mon = _preview_get_window_monitor(dialog);
  gchar mon_name[64];
  _preview_get_monitor_name(mon, mon_name, sizeof(mon_name));
  if(IS_NULL_PTR(mon) || mon_name[0] == '\0') return;

  GtkWidget *main_win = dt_gui_main_window();
  GdkMonitor *main_mon = IS_NULL_PTR(main_win) ? NULL : _preview_get_window_monitor(main_win);
  gchar main_name[64];
  _preview_get_monitor_name(main_mon, main_name, sizeof(main_name));
  const gboolean on_main = (mon == main_mon)
                        || (main_name[0] != '\0' && g_strcmp0(mon_name, main_name) == 0);

  dt_preview_window_geometry_t geo = { 0 };
  if(on_main)
  {
    if(_main_session_geo.valid)
      geo = _main_session_geo;
  }
  else
  {
    _preview_geometry_conf_load(mon_name, &geo);
  }

  GdkWindow *gdk_win = gtk_widget_get_window(dialog);
  const gboolean live_maximized = !IS_NULL_PTR(gdk_win)
    && (gdk_window_get_state(gdk_win) & GDK_WINDOW_STATE_MAXIMIZED) != 0;
  
  /* Ignore a maximized preview pushed onto the main monitor when an external
   * monitor is unplugged, so future fallback opens stay centered at default. */
  if(on_main && live_maximized && _preview_monitor_name[0] != '\0'
     && g_strcmp0(mon_name, _preview_monitor_name) != 0)
    return;
  
  geo.is_maximized = live_maximized;

  if(!live_maximized)
  {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    gtk_window_get_position(GTK_WINDOW(dialog), &x, &y);
    gtk_window_get_size(GTK_WINDOW(dialog), &width, &height);

    GdkRectangle mon_geo;
    gdk_monitor_get_geometry(mon, &mon_geo);
    if(width < mon_geo.width - PREVIEW_MAXIMIZE_WIDTH_TOLERANCE
       || height < mon_geo.height - PREVIEW_MAXIMIZE_HEIGHT_TOLERANCE)
    {
      geo.x = x - mon_geo.x;
      geo.y = y - mon_geo.y;
      geo.width = width;
      geo.height = height;
    }
  }

  geo.valid = TRUE;
  if(on_main)
  {
    _main_session_geo = geo;
  }
  else
  {
    _preview_geometry_conf_save(mon_name, &geo);
  }

  /* Remember whichever connected display last hosted the preview. */
  dt_conf_set_string(PREVIEW_LAST_MONITOR_CONF, mon_name);

  memcpy(&_preview_geometry, &geo, sizeof(geo));
  g_strlcpy(_preview_monitor_name, mon_name, sizeof(_preview_monitor_name));
  _preview_placement_matched = TRUE;
}

static gboolean _preview_window_state_changed(GtkWidget *dialog, GdkEventWindowState *event,
                                              gpointer user_data)
{
  const dt_preview_window_t *preview = (const dt_preview_window_t *)user_data;

  if(!gtk_widget_get_mapped(dialog)) return FALSE;
  if(preview != _last_opened_preview) return FALSE;

  if(event->changed_mask & GDK_WINDOW_STATE_MAXIMIZED)
  {
    const gboolean maximized = (event->new_window_state & GDK_WINDOW_STATE_MAXIMIZED) != 0;
    GdkMonitor *mon = _preview_get_window_monitor(dialog);
    gchar mon_name[64];
    _preview_get_monitor_name(mon, mon_name, sizeof(mon_name));

    GtkWidget *main_win = dt_gui_main_window();
    GdkMonitor *main_mon = IS_NULL_PTR(main_win) ? NULL : _preview_get_window_monitor(main_win);
    gchar main_name[64];
    _preview_get_monitor_name(main_mon, main_name, sizeof(main_name));
    const gboolean on_main = (mon == main_mon)
                          || (main_name[0] != '\0' && g_strcmp0(mon_name, main_name) == 0);

    dt_preview_window_geometry_t geo = { 0 };
    if(on_main)
    {
      if(_main_session_geo.valid)
        geo = _main_session_geo;
      geo.is_maximized = maximized;
      geo.valid = TRUE;
      _main_session_geo = geo;
      _preview_geometry = geo;
      if(mon_name[0] != '\0')
        g_strlcpy(_preview_monitor_name, mon_name, sizeof(_preview_monitor_name));
    }
    else if(mon_name[0] != '\0')
    {
      _preview_geometry_conf_load(mon_name, &geo);
      geo.is_maximized = maximized;
      geo.valid = TRUE;
      _preview_geometry_conf_save(mon_name, &geo);
      _preview_geometry = geo;
      g_strlcpy(_preview_monitor_name, mon_name, sizeof(_preview_monitor_name));
    }

    if(!maximized && geo.valid && !_preview_backend_is_wayland() && !IS_NULL_PTR(mon))
    {
      GdkRectangle mon_geo;
      gdk_monitor_get_geometry(mon, &mon_geo);
      if(geo.width <= 0 || geo.height <= 0)
      {
        _center_default_window(GTK_WINDOW(dialog), &mon_geo, FALSE);
      }
      else
      {
        const int max_x = MAX(0, mon_geo.width - geo.width);
        const int max_y = MAX(0, mon_geo.height - geo.height);
        const int target_x = mon_geo.x + CLAMP(geo.x, 0, max_x);
        const int target_y = mon_geo.y + CLAMP(geo.y, 0, max_y);
        gtk_window_move(GTK_WINDOW(dialog), target_x, target_y);
        gtk_window_resize(GTK_WINDOW(dialog), geo.width, geo.height);
      }
    }
  }

    return FALSE;
}

/* Record geometry changes for the most recently opened preview window. */
static gboolean _preview_window_configure(GtkWidget *dialog,
                                          GdkEventConfigure *event __attribute__((unused)),
                                          gpointer user_data)
{
  const dt_preview_window_t *preview = (const dt_preview_window_t *)user_data;

  if(preview->close_prepared || preview != _last_opened_preview
     || !gtk_widget_get_mapped(dialog))
    return FALSE;

  _preview_window_store_geometry(dialog);
  return FALSE;
}

/* Re-maximize a maximized preview window after a monitor change (hotplug or
 * unplug): the WM may drop the maximized state or move the window when the
 * monitor set changes. */
static void _preview_window_monitor_changed(GdkDisplay *display __attribute__((unused)),
                                            GdkMonitor *monitor __attribute__((unused)),
                                            gpointer user_data)
{
  dt_preview_window_t *preview = (dt_preview_window_t *)user_data;

  /* Guard against hotplug events racing a close: between close_prepared and
   * the destroy-time disconnect the preview pointer is still alive but the
   * window must not be touched. */
  if(IS_NULL_PTR(preview) || preview->close_prepared) return;
  if(preview != _last_opened_preview) return;

  const dt_preview_window_geometry_t geo = _preview_geometry;
  if(geo.valid && geo.is_maximized)
    gtk_window_maximize(GTK_WINDOW(preview->dialog));
}

static void _preview_window_prepare_close(GtkWidget *dialog, dt_preview_window_t *preview)
{
  if(preview->close_prepared) return;

  if(preview == _last_opened_preview)
  {
    /* Final live read before the last save: authoritative at close. */
    _preview_window_store_geometry(dialog);
    _last_opened_preview = NULL;
  }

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

  /* Disconnect both monitor-change signal subscriptions. */
  GdkDisplay *display = gtk_widget_get_display(dialog);
  g_signal_handlers_disconnect_by_func(display, G_CALLBACK(_preview_window_monitor_changed), preview);
  dt_view_image_surface_fetcher_cleanup(&preview->fetcher);

  g_free(preview);

  _preview_count--;
}

static void _close_preview_popup(GtkWidget *dialog, gpointer data)
{
  dt_preview_window_t *preview = (dt_preview_window_t *)data;
  _preview_window_prepare_close(dialog, preview);
  gtk_widget_destroy(dialog);
}

static gboolean _preview_window_delete(GtkWidget *dialog, GdkEvent *event __attribute__((unused)),
                                       gpointer user_data)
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

static void _preview_window_size_allocate(GtkWidget *widget, GtkAllocation *allocation,
                                          gpointer user_data)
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

static gboolean _thumb_draw_image(GtkWidget *widget, cairo_t *cr, gpointer user_data)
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

  const double raw_borders = (double)dt_conf_get_int("plugins/darkroom/ui/border_size");
  int borders = (int)DT_PIXEL_APPLY_DPI(raw_borders);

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
    double sx = 1.0;
    double sy = 1.0;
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

/**
 * Resolve the target monitor for a new preview window by matching the saved
 * monitor model name first, then falling back to the main window's monitor
 * and finally the primary output. No monitor indices are stored.
 */
static GdkMonitor *_resolve_target_monitor(GtkWidget *window)
{
  GdkDisplay *display = gtk_widget_get_display(window);
  if(!_preview_backend_is_wayland())
  {
    /* Priority 1: last-used monitor resolved by saved model name. */
    gchar *saved_last = dt_conf_get_string(PREVIEW_LAST_MONITOR_CONF);
    if(!IS_NULL_PTR(saved_last))
    {
      GdkMonitor *last_mon = _preview_monitor_by_name(display, saved_last);
      g_free(saved_last);
      if(!IS_NULL_PTR(last_mon))
        return last_mon;
    }
  }

  /* Priority 2: monitor hosting the main application window. */
  GtkWidget *main_win = dt_gui_main_window();
  if(!IS_NULL_PTR(main_win))
  {
    GdkMonitor *m = _preview_get_window_monitor(main_win);
    if(!IS_NULL_PTR(m)) return m;
  }

  /* Priority 3: primary monitor. */
  return gdk_display_get_primary_monitor(display);
}

/* Apply initial window position and size before mapping (maximize is deferred
 * until after mapping). Loads the resolved monitor's own record; when none is
 * found, centers on that monitor at default size — and, crucially, does NOT
 * write this fallback into any monitor's record, so an absent monitor's
 * geometry survives for when it is re-plugged. */
static void _apply_window_placement(GtkWindow *window)
{
  GdkMonitor *target_monitor = _resolve_target_monitor(GTK_WIDGET(window));
  if(IS_NULL_PTR(target_monitor)) return;

  GdkRectangle mon_geo;
  gdk_monitor_get_geometry(target_monitor, &mon_geo);

  gchar target_name[64];
  _preview_get_monitor_name(target_monitor, target_name, sizeof(target_name));
  const gboolean is_wayland = _preview_backend_is_wayland();

  GtkWidget *main_win = dt_gui_main_window();
  GdkMonitor *main_mon = IS_NULL_PTR(main_win) ? NULL : _preview_get_window_monitor(main_win);
  gchar main_name[64];
  _preview_get_monitor_name(main_mon, main_name, sizeof(main_name));
  const gboolean on_main = (target_monitor == main_mon)
                        || (main_name[0] != '\0' && g_strcmp0(target_name, main_name) == 0);

  gboolean matched = FALSE;
  if(on_main)
  {
    if(on_main && _main_session_geo.valid)
    {
      _preview_geometry = _main_session_geo;
      matched = TRUE;
    }
  }
  else
  {
    matched = _preview_geometry_conf_load(target_name, &_preview_geometry);
  }

  if(!matched)
    memset(&_preview_geometry, 0, sizeof(_preview_geometry));
  _preview_has_target_pos = FALSE;

  if(matched)
  {
    if(_preview_geometry.is_maximized)
    {
      if(is_wayland)
      {
        gtk_window_move(window, mon_geo.x, mon_geo.y);
        gtk_window_set_default_size(window, mon_geo.width, mon_geo.height);
      }
      else
      {
        _preview_target_x = mon_geo.x;
        _preview_target_y = mon_geo.y;
        _preview_has_target_pos = TRUE;
        gtk_window_move(window, mon_geo.x, mon_geo.y);
      }
    }
    else
    {
      gtk_window_set_default_size(window, _preview_geometry.width, _preview_geometry.height);
      if(!is_wayland)
      {
        const int max_x = MAX(0, mon_geo.width - _preview_geometry.width);
        const int max_y = MAX(0, mon_geo.height - _preview_geometry.height);
        const int target_x = mon_geo.x + CLAMP(_preview_geometry.x, 0, max_x);
        const int target_y = mon_geo.y + CLAMP(_preview_geometry.y, 0, max_y);
        _preview_target_x = target_x;
        _preview_target_y = target_y;
        _preview_has_target_pos = TRUE;
        gtk_window_move(window, target_x, target_y);
      }
    }
  }
  else
  {
    _center_default_window(window, &mon_geo, is_wayland);
  }

  _preview_placement_matched = matched;
  g_strlcpy(_preview_monitor_name, target_name, sizeof(_preview_monitor_name));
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

  _last_opened_preview = preview;

  GtkWidget *dialog = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  preview->dialog = dialog;
  gtk_window_set_title(GTK_WINDOW(dialog), name);
  g_free(name);

#ifdef GDK_WINDOWING_QUARTZ
  /* Disable macOS native fullscreen so window maximize targets the chosen monitor. */
  dt_osx_disallow_fullscreen(dialog);
#endif

  gtk_window_set_transient_for(GTK_WINDOW(dialog), GTK_WINDOW(dt_gui_main_window())); 
  
  /* Resolve the target monitor from the persisted model name, then place the
   * window accordingly. */
   _apply_window_placement(GTK_WINDOW(dialog));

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
  g_signal_connect(display, "monitor-added", G_CALLBACK(_preview_window_monitor_changed), preview);
  g_signal_connect(display, "monitor-removed", G_CALLBACK(_preview_window_monitor_changed), preview);

  GtkWidget *main_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_container_add(GTK_CONTAINER(dialog), main_box);

  preview->area = gtk_drawing_area_new();
  gtk_widget_set_hexpand(preview->area, TRUE);
  gtk_widget_set_vexpand(preview->area, TRUE);
  gtk_widget_set_halign(preview->area, GTK_ALIGN_FILL);
  gtk_widget_set_valign(preview->area, GTK_ALIGN_FILL);
  gtk_widget_set_size_request(preview->area, (int)DT_PIXEL_APPLY_DPI(350.0), (int)DT_PIXEL_APPLY_DPI(350.0));
  gtk_box_pack_start(GTK_BOX(main_box), preview->area, TRUE, TRUE, 0);
  g_signal_connect(G_OBJECT(preview->area), "draw", G_CALLBACK(_thumb_draw_image), preview);
  g_signal_connect(G_OBJECT(preview->area), "size-allocate", G_CALLBACK(_preview_window_size_allocate), preview);
  DT_DEBUG_CONTROL_SIGNAL_CONNECT(dt_control_signal_get_global(), DT_SIGNAL_DARKROOM_UI_CHANGED,
                                  G_CALLBACK(_preview_redraw), preview);
  DT_DEBUG_CONTROL_SIGNAL_CONNECT(dt_control_signal_get_global(), DT_SIGNAL_IMAGE_REMOVED,
                                  G_CALLBACK(_preview_image_removed), preview);

  gtk_widget_set_visible(preview->area, TRUE);

  /* Captures the restore state from the freshly loaded geometry. */
  const gboolean restore_maximized = (_preview_placement_matched && _preview_geometry.valid
                                      && _preview_geometry.is_maximized);

  gtk_widget_show_all(dialog);

#ifdef GDK_WINDOWING_WIN32
  /* After mapping, apply the Win32-specific decorations: remove the minimize
   * button from the title bar. */
  GdkWindow *gdk_win = gtk_widget_get_window(dialog);
  if(!IS_NULL_PTR(gdk_win))
    gdk_window_set_decorations(gdk_win,
        GDK_DECOR_BORDER | GDK_DECOR_TITLE | GDK_DECOR_RESIZEH
      | GDK_DECOR_MENU   | GDK_DECOR_MAXIMIZE);
#endif

  gdk_display_flush(display);

  if(_preview_has_target_pos)
    gtk_window_move(GTK_WINDOW(dialog), _preview_target_x, _preview_target_y);

  gtk_window_present(GTK_WINDOW(dialog));

  /* Maximize after presenting so the WM/compositor assigns the target monitor
   * and honors maximize (the pre-map maximize is only the Wayland hint). */
  if(restore_maximized)
    gtk_window_maximize(GTK_WINDOW(dialog));

  /* Sync the tracked monitor name with the output the WM actually granted when
   * placement matched a saved record. On fallback (remembered monitor absent),
   * leave the absent monitor's record untouched so it restores on re-plug. */
  if(_preview_placement_matched)
  {
    gchar granted_name[64];
    _preview_get_monitor_name(_preview_get_window_monitor(dialog),
                              granted_name, sizeof(granted_name));
    if(granted_name[0] != '\0' && g_strcmp0(granted_name, _preview_monitor_name) != 0)
      g_strlcpy(_preview_monitor_name, granted_name, sizeof(_preview_monitor_name));
  }
}

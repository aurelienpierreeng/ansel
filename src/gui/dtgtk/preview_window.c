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

#ifdef GDK_WINDOWING_WIN32
#include <gdk/gdkwin32.h> // conditional-ok: Win32-only header, used under the same #ifdef
#include <windows.h> // conditional-ok: Win32-only header, used under the same #ifdef

#ifndef DWMWA_CLOAK
#define DWMWA_CLOAK 13
#endif

typedef HRESULT (WINAPI *PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);

static void _win32_set_cloak(GtkWidget *dialog, BOOL cloak)
{
  GdkWindow *const gdk_win = gtk_widget_get_window(dialog);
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
  GtkWidget *const dialog = GTK_WIDGET(user_data);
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

#ifdef GDK_WINDOWING_QUARTZ
#include "osx/osx.h" // conditional-ok: only dt_osx_disallow_fullscreen(), called under the same #ifdef
#endif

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

typedef struct dt_preview_window_geometry_t
{
  int x;
  int y;
  int width;
  int height;
  gboolean is_maximized;
  gboolean valid;   /* TRUE once a record has been loaded or measured. */
} dt_preview_window_geometry_t;

/* Target position recorded by placement helpers, applied by the single
 * gtk_window_move() after mapping. */
typedef struct dt_preview_target_pos_t
{
  int x;
  int y;
  gboolean valid;
} dt_preview_target_pos_t;

/* Ignore transitional WM frames emitted before MAXIMIZED settles (X11/Win32); see doc/preview_window.md. */
#define PREVIEW_MAXIMIZE_WIDTH_TOLERANCE 20
#define PREVIEW_MAXIMIZE_HEIGHT_TOLERANCE 40

#define PREVIEW_MONITOR_KEY_LEN 64
#define PREVIEW_MAX_EXTERNALS 4

typedef struct dt_preview_external_geo_t
{
  gchar key[PREVIEW_MONITOR_KEY_LEN];   /* empty slot when '\0' */
  dt_preview_window_geometry_t geo;
} dt_preview_external_geo_t;

/* Monitor context: monitor + its in-session key + main/external flag. */
typedef struct dt_preview_monitor_ctx_t
{
  GdkMonitor *mon;
  gchar key[PREVIEW_MONITOR_KEY_LEN];
  gboolean on_main;
} dt_preview_monitor_ctx_t;

/* Geometry of the monitor the CURRENT preview was placed for. */
static dt_preview_window_geometry_t _preview_geometry = { 0 };
/* Key of the monitor hosting the last preview, this session only. */
static gchar _preview_monitor_key[PREVIEW_MONITOR_KEY_LEN] = { 0 };
/* Main monitor geometry, current session only. */
static dt_preview_window_geometry_t _main_session_geo = { 0 };
/* External monitors' session records, keyed by monitor key; never persisted. */
static dt_preview_external_geo_t _external_geo[PREVIEW_MAX_EXTERNALS] = { 0 };
/* TRUE when the current preview matched a session geometry record. */
static gboolean _preview_placement_matched = FALSE;

static dt_preview_window_t *_last_opened_preview = NULL;
static int _preview_count = 0;

/* Signature compatible with VOID__VOID. Forward declaration. */
static void _preview_redraw(gpointer instance, gpointer user_data);

static inline void _preview_get_default_size(int *width, int *height)
{
  *width = (int)DT_PIXEL_APPLY_DPI(420.0);
  *height = (int)DT_PIXEL_APPLY_DPI(420.0);
}

/* Build the in-session key of @p mon: model + current geometry. */
static void _preview_get_monitor_key(GdkMonitor *mon, gchar *buf, const gsize len)
{
  buf[0] = '\0';
  if(IS_NULL_PTR(mon)) return;

  const gchar *model = gdk_monitor_get_model(mon);
  GdkRectangle geo;
  gdk_monitor_get_geometry(mon, &geo);
  g_snprintf(buf, len, "%s@%d,%d", IS_NULL_PTR(model) ? "" : model, geo.x, geo.y);
}

/* Find the RAM record stored under @p key, or NULL. */
static dt_preview_window_geometry_t *_external_geo_find(const gchar *key)
{
  if(IS_NULL_PTR(key) || key[0] == '\0') return NULL;

  for(int i = 0; i < PREVIEW_MAX_EXTERNALS; i++)
    if(g_strcmp0(_external_geo[i].key, key) == 0)
      return &_external_geo[i].geo;

  return NULL;
}

/* Store @p geo under @p key, reusing the key's slot or the first free one. */
static void _external_geo_store(const gchar *key, const dt_preview_window_geometry_t *geo)
{
  if(IS_NULL_PTR(key) || key[0] == '\0') return;

  int slot = -1;
  for(int i = 0; i < PREVIEW_MAX_EXTERNALS && slot < 0; i++)
    if(_external_geo[i].key[0] == '\0' || g_strcmp0(_external_geo[i].key, key) == 0)
      slot = i;

  if(slot < 0) return;

  g_strlcpy(_external_geo[slot].key, key, sizeof(_external_geo[slot].key));
  _external_geo[slot].geo = *geo;
}

/* Look up a connected monitor on @p display by its in-session key, so
 * hot-plugging never relies on volatile Linux monitor indices. */
static GdkMonitor *_preview_monitor_by_key(GdkDisplay *display, const gchar *key)
{
  if(IS_NULL_PTR(display) || key[0] == '\0') return NULL;

  const int count = gdk_display_get_n_monitors(display);
  for(int i = 0; i < count; i++)
  {
    GdkMonitor *const m = gdk_display_get_monitor(display, i);
    gchar k[PREVIEW_MONITOR_KEY_LEN];
    _preview_get_monitor_key(m, k, sizeof(k));
    if(k[0] != '\0' && g_strcmp0(k, key) == 0)
      return m;
  }
  return NULL;
}

/* Return TRUE if the active GDK display uses the Wayland backend. */
static gboolean _preview_backend_is_wayland(void)
{
#ifdef GDK_WINDOWING_WAYLAND
  GdkDisplay *const display = gdk_display_get_default();
  if(!IS_NULL_PTR(display) && GDK_IS_WAYLAND_DISPLAY(display))
    return TRUE;
#endif
  return FALSE;
}

/* Return the GdkMonitor currently hosting widget, or NULL if unrealized. */
static GdkMonitor *_preview_get_window_monitor(GtkWidget *widget)
{
  GdkWindow *const gdk_win = gtk_widget_get_window(widget);
  if(IS_NULL_PTR(gdk_win)) return NULL;

  GdkDisplay *const display = gtk_widget_get_display(widget);
  return IS_NULL_PTR(display) ? NULL : gdk_display_get_monitor_at_window(display, gdk_win);
}

/* Resolve the main window's monitor and its in-session key. */
static GdkMonitor *_preview_get_main_monitor(gchar *key, const gsize len)
{
  GtkWidget *const main_win = dt_gui_main_window();
  GdkMonitor *const main_mon = IS_NULL_PTR(main_win) ? NULL : _preview_get_window_monitor(main_win);
  _preview_get_monitor_key(main_mon, key, len);
  return main_mon;
}

/* Resolve the monitor hosting @p dialog, its in-session key, and whether it
 * hosts the main application window. Returns FALSE if the monitor is unknown. */
static gboolean _preview_monitor_context(GtkWidget *dialog, dt_preview_monitor_ctx_t *ctx)
{
  memset(ctx, 0, sizeof(*ctx));

  gchar main_key[PREVIEW_MONITOR_KEY_LEN];
  GdkMonitor *const main_mon = _preview_get_main_monitor(main_key, sizeof(main_key));

  ctx->mon = _preview_get_window_monitor(dialog);
  _preview_get_monitor_key(ctx->mon, ctx->key, sizeof(ctx->key));

  if(IS_NULL_PTR(ctx->mon) || ctx->key[0] == '\0') return FALSE;

  /* Same physical output can yield distinct GdkMonitor objects across windows,
   *compare pointers first, then geometry overlap as a fallback. */
  if(ctx->mon == main_mon)
    ctx->on_main = TRUE;
  else if(!IS_NULL_PTR(main_mon))
  {
    GdkRectangle g1;
    GdkRectangle g2;
    gdk_monitor_get_geometry(ctx->mon, &g1);
    gdk_monitor_get_geometry(main_mon, &g2);
    ctx->on_main = g1.x == g2.x && g1.y == g2.y
                && g1.width == g2.width && g1.height == g2.height;
  }

  return TRUE;
}

/* Resolve the target monitor for a new preview window.
 * TODO(#1692): fold into the shared monitor-resolution helper once it exists. */
static GdkMonitor *_resolve_target_monitor(GtkWidget *window)
{
  GdkDisplay *const display = gtk_widget_get_display(window);

  if(!_preview_backend_is_wayland())
  {
    for(int i = 0; i < PREVIEW_MAX_EXTERNALS; i++)
    {
      GdkMonitor *const ext_mon = _preview_monitor_by_key(display, _external_geo[i].key);
      if(!IS_NULL_PTR(ext_mon))
        return ext_mon;
    }

    GdkMonitor *const last_mon = _preview_monitor_by_key(display, _preview_monitor_key);
    if(!IS_NULL_PTR(last_mon))
      return last_mon;
  }

gchar main_key[PREVIEW_MONITOR_KEY_LEN];
  _preview_get_main_monitor(main_key, sizeof(main_key));
  GtkWidget *main_win = dt_gui_main_window();
  GdkMonitor *main_mon = IS_NULL_PTR(main_win) ? NULL : _preview_get_window_monitor(main_win);
  if(!IS_NULL_PTR(main_mon)) return main_mon;

  GdkMonitor *primary = gdk_display_get_primary_monitor(display);
  if(!IS_NULL_PTR(primary)) return primary;
  return gdk_display_get_monitor(display, 0);
}

/* Center window on monitor geometry at the default 420x420 size. */
static void _center_default_window(GtkWindow *window, const GdkRectangle *geometry,
                                   const gboolean is_wayland, dt_preview_target_pos_t *target)
{
  int def_w = 0;
  int def_h = 0;
  _preview_get_default_size(&def_w, &def_h);

  gtk_window_set_default_size(window, def_w, def_h);
  if(!is_wayland)
  {
    target->x = geometry->x + (geometry->width - def_w) / 2;
    target->y = geometry->y + (geometry->height - def_h) / 2;
    target->valid = TRUE;
  }
}

/* Restore an un-maximized frame at its recorded position, clamped inside the
 * monitor, or center the default size when no usable frame is recorded. */
static void _preview_restore_frame(GtkWindow *window, const GdkRectangle *mon_geo,
                                   const dt_preview_window_geometry_t *geo,
                                   dt_preview_target_pos_t *target)
{
  if(IS_NULL_PTR(mon_geo)) return;

  if(IS_NULL_PTR(geo) || geo->width <= 0 || geo->height <= 0)
  {
    _center_default_window(window, mon_geo, FALSE, target);
    return;
  }

  const int max_x = MAX(0, mon_geo->width - geo->width);
  const int max_y = MAX(0, mon_geo->height - geo->height);
  target->x = mon_geo->x + CLAMP(geo->x, 0, max_x);
  target->y = mon_geo->y + CLAMP(geo->y, 0, max_y);
  target->valid = TRUE;
  gtk_window_resize(window, geo->width, geo->height);
}

/* Load the resolved monitor's session record, or center at default without
 * writing any record, so an absent monitor's geometry survives re-plug. All
 * placement helpers only record the target position: the single
 * gtk_window_move() happens in dt_preview_window_spawn() after mapping. */
static void _apply_window_placement(GtkWindow *window, dt_preview_target_pos_t *target)
{
  GdkMonitor *const target_monitor = _resolve_target_monitor(GTK_WIDGET(window));
  if(IS_NULL_PTR(target_monitor)) return;

  GdkRectangle mon_geo;
  gdk_monitor_get_geometry(target_monitor, &mon_geo);

  gchar target_key[PREVIEW_MONITOR_KEY_LEN];
  _preview_get_monitor_key(target_monitor, target_key, sizeof(target_key));
  const gboolean is_wayland = _preview_backend_is_wayland();

  gchar main_key[PREVIEW_MONITOR_KEY_LEN];
  GdkMonitor *const main_mon = _preview_get_main_monitor(main_key, sizeof(main_key));
  const gboolean on_main = (target_monitor == main_mon)
                        || (main_key[0] != '\0' && g_strcmp0(target_key, main_key) == 0);

  dt_preview_window_geometry_t geo = { 0 };
  gboolean matched = FALSE;
  if(on_main)
  {
    if(_main_session_geo.valid)
    {
      geo = _main_session_geo;
      matched = TRUE;
    }
  }
  else
  {
    const dt_preview_window_geometry_t *stored = _external_geo_find(target_key);
    if(!IS_NULL_PTR(stored))
    {
      geo = *stored;
      matched = TRUE;
    }
  }

  target->valid = FALSE;
  _preview_placement_matched = matched;

  dt_print(DT_DEBUG_CONTROL, "preview place: target='%s' matched=%d\n",
           target_key, matched);

  /* No record: keep the absent monitor's record untouched. */
  if(!matched)
  {
    _center_default_window(window, &mon_geo, is_wayland, target);
    if(_preview_monitor_key[0] == '\0')
      g_strlcpy(_preview_monitor_key, target_key, sizeof(_preview_monitor_key));
    return;
  }

  _preview_geometry = geo;

  if(geo.is_maximized)
  {
    /* Pre-map maximize is only a Wayland hint; X11/Win32 re-maximize after
     * presenting (see dt_preview_window_spawn). */
    if(is_wayland)
    {
      gtk_window_move(window, mon_geo.x, mon_geo.y);
      gtk_window_set_default_size(window, mon_geo.width, mon_geo.height);
    }
    else
    {
      target->x = mon_geo.x;
      target->y = mon_geo.y;
      target->valid = TRUE;
    }
  }
  else if(!is_wayland)
  {
    gtk_window_set_default_size(window, geo.width, geo.height);
    _preview_restore_frame(window, &mon_geo, &geo, target);
  }

  g_strlcpy(_preview_monitor_key, target_key, sizeof(_preview_monitor_key));
}

/* Record the current live geometry of the tracked preview dialog. When
 * @p out_ctx is non-NULL, receives the resolved monitor context. */
static void _preview_window_store_geometry(GtkWidget *dialog, dt_preview_monitor_ctx_t *out_ctx)
{
  dt_preview_monitor_ctx_t ctx;
  if(!_preview_monitor_context(dialog, &ctx))
  {
    if(!IS_NULL_PTR(out_ctx)) memset(out_ctx, 0, sizeof(*out_ctx));
    return;
  }
  if(!IS_NULL_PTR(out_ctx)) *out_ctx = ctx;

  /* Ignore a maximized preview pushed onto the main monitor when an external
   * monitor is unplugged, so future fallback opens stay centered at default. */
  const gboolean live_maximized =
      (gdk_window_get_state(gtk_widget_get_window(dialog)) & GDK_WINDOW_STATE_MAXIMIZED) != 0;
  if(ctx.on_main && live_maximized && _preview_monitor_key[0] != '\0'
     && g_strcmp0(ctx.key, _preview_monitor_key) != 0)
    return;

  dt_preview_window_geometry_t geo = { 0 };
  if(ctx.on_main)
  {
    if(_main_session_geo.valid)
      geo = _main_session_geo;
  }
  else
  {
    const dt_preview_window_geometry_t *stored = _external_geo_find(ctx.key);
    if(!IS_NULL_PTR(stored))
      geo = *stored;
  }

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
    gdk_monitor_get_geometry(ctx.mon, &mon_geo);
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
  if(ctx.on_main)
    _main_session_geo = geo;
  else
    _external_geo_store(ctx.key, &geo);

  /* Tracked external temporarily disconnected: keep its record. */
  const gboolean tracked_disconnected =
      (_preview_monitor_key[0] != '\0'
       && IS_NULL_PTR(_preview_monitor_by_key(gtk_widget_get_display(dialog),
                                              _preview_monitor_key)));

  if(!ctx.on_main || !tracked_disconnected)
  {
    _preview_geometry = geo;
    g_strlcpy(_preview_monitor_key, ctx.key, sizeof(_preview_monitor_key));
    _preview_placement_matched = TRUE;
  }
}

/* Track maximize transitions for the most recently opened preview window. */
static gboolean _preview_window_state_changed(GtkWidget *dialog, GdkEventWindowState *event,
                                              gpointer user_data)
{
  const dt_preview_window_t *preview = (const dt_preview_window_t *)user_data;

  if(!gtk_widget_get_mapped(dialog)) return FALSE;
  if(preview != _last_opened_preview) return FALSE;
  if(!(event->changed_mask & GDK_WINDOW_STATE_MAXIMIZED)) return FALSE;

  const gboolean maximized = (event->new_window_state & GDK_WINDOW_STATE_MAXIMIZED) != 0;

  dt_preview_monitor_ctx_t ctx;
  _preview_window_store_geometry(dialog, &ctx);

  /* Restore the un-maximized frame (X11/Win32 only; Wayland forbids moves). */
  if(!maximized && !_preview_backend_is_wayland() && _preview_geometry.valid
     && !IS_NULL_PTR(ctx.mon))
  {
    GdkRectangle mon_geo;
    gdk_monitor_get_geometry(ctx.mon, &mon_geo);
    dt_preview_target_pos_t target = { 0 };
    _preview_restore_frame(GTK_WINDOW(dialog), &mon_geo, &_preview_geometry, &target);
    if(target.valid)
      gtk_window_move(GTK_WINDOW(dialog), target.x, target.y);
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

  _preview_window_store_geometry(dialog, NULL);
  return FALSE;
}

/* Re-maximize a maximized preview window after a monitor change (hotplug or
 * unplug). */
static void _preview_window_monitor_changed(GdkDisplay *display __attribute__((unused)),
                                            GdkMonitor *monitor __attribute__((unused)),
                                            gpointer user_data)
{
  dt_preview_window_t *preview = (dt_preview_window_t *)user_data;

  /* Guard against hotplug events racing a close. */
  if(IS_NULL_PTR(preview) || preview->close_prepared) return;
  if(preview != _last_opened_preview) return;

  if(_preview_geometry.valid && _preview_geometry.is_maximized)
    gtk_window_maximize(GTK_WINDOW(preview->dialog));
}

static void _preview_window_prepare_close(GtkWidget *dialog, dt_preview_window_t *preview)
{
  if(preview->close_prepared) return;

  if(preview == _last_opened_preview)
  {
    /* Final live read before the last save: authoritative at close. */
    _preview_window_store_geometry(dialog, NULL);
    _last_opened_preview = NULL;
  }

  preview->close_prepared = TRUE;

  if(_preview_count == 1)
  {
    GtkWidget *const main_window = dt_gui_main_window();
    if(!IS_NULL_PTR(main_window))
      gtk_window_present_with_time(GTK_WINDOW(main_window), gtk_get_current_event_time());
  }
}

static void _close_preview_popup(GtkWidget *dialog, gpointer data)
{
  dt_preview_window_t *preview = (dt_preview_window_t *)data;
  _preview_window_prepare_close(dialog, preview);
  gtk_widget_destroy(dialog);
}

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
  // Disconnect before freeing: the handler would otherwise fire with a dangling
  // `preview` pointer and crash on the next UI change.
  DT_DEBUG_CONTROL_SIGNAL_DISCONNECT(dt_control_signal_get_global(), G_CALLBACK(_preview_redraw), preview);
  DT_DEBUG_CONTROL_SIGNAL_DISCONNECT(dt_control_signal_get_global(), G_CALLBACK(_preview_image_removed), preview);

  GdkDisplay *const display = gtk_widget_get_display(dialog);
  g_signal_handlers_disconnect_by_func(display, G_CALLBACK(_preview_window_monitor_changed), preview);
  dt_view_image_surface_fetcher_cleanup(&preview->fetcher);

  dt_free(preview);

  _preview_count--;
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

  /* Invalidate the current pixelpipe when the popup size changes. */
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
  const int borders = (int)DT_PIXEL_APPLY_DPI(raw_borders);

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
    const int width = cairo_image_surface_get_width(preview->surface);
    const int height = cairo_image_surface_get_height(preview->surface);
    double sx = 1.0;
    double sy = 1.0;
    cairo_surface_get_device_scale(preview->surface, &sx, &sy);
    const double logical_width = width / sx;
    const double logical_height = height / sy;

    // we draw the image
    cairo_save(cr);
    const double x_offset = (w - logical_width) / 2. + borders;
    const double y_offset = (h - logical_height) / 2. + borders;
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

/** Open a preview window showing image @p imgid. */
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

  GtkWidget *const dialog = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  preview->dialog = dialog;
  gtk_window_set_title(GTK_WINDOW(dialog), name);
  g_free(name);

#ifdef GDK_WINDOWING_QUARTZ
  /* Disable macOS native fullscreen so window maximize targets the chosen monitor. */
  dt_osx_disallow_fullscreen(dialog);
#endif

  gtk_window_set_transient_for(GTK_WINDOW(dialog), GTK_WINDOW(dt_gui_main_window()));

  dt_preview_target_pos_t target = { 0 };
  _apply_window_placement(GTK_WINDOW(dialog), &target);

  g_signal_connect(G_OBJECT(dialog), "delete-event", G_CALLBACK(_preview_window_delete), preview);
  g_signal_connect(G_OBJECT(dialog), "destroy", G_CALLBACK(_preview_window_destroy), preview);
  g_signal_connect(G_OBJECT(dialog), "window-state-event", G_CALLBACK(_preview_window_state_changed), preview);
  g_signal_connect(G_OBJECT(dialog), "configure-event", G_CALLBACK(_preview_window_configure), preview);
  g_signal_connect(G_OBJECT(dialog), "key-press-event", G_CALLBACK(_preview_key_press_handler), preview);
#ifdef GDK_WINDOWING_WIN32
  g_signal_connect(G_OBJECT(dialog), "realize", G_CALLBACK(_win32_cloak_on_realize), NULL);
#endif

  GdkDisplay *const display = gtk_widget_get_display(dialog);
  g_signal_connect(display, "monitor-added", G_CALLBACK(_preview_window_monitor_changed), preview);
  g_signal_connect(display, "monitor-removed", G_CALLBACK(_preview_window_monitor_changed), preview);

  GtkWidget *const main_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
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

  const gboolean restore_maximized = (_preview_placement_matched && _preview_geometry.valid
                                      && _preview_geometry.is_maximized);

  gtk_widget_show_all(dialog);

#ifdef GDK_WINDOWING_WIN32
  
/* Remove the minimize button from the title bar. */
  GdkWindow *const gdk_win = gtk_widget_get_window(dialog);
  if(!IS_NULL_PTR(gdk_win))
    gdk_window_set_decorations(gdk_win,
        GDK_DECOR_BORDER | GDK_DECOR_TITLE | GDK_DECOR_RESIZEH
      | GDK_DECOR_MENU   | GDK_DECOR_MAXIMIZE);
#endif

  gdk_display_flush(display);

  if(target.valid)
    gtk_window_move(GTK_WINDOW(dialog), target.x, target.y);

  gtk_window_present(GTK_WINDOW(dialog));

  if(restore_maximized)
    gtk_window_maximize(GTK_WINDOW(dialog));

  /* Sync the tracked key with the monitor the WM actually granted. */
  if(_preview_placement_matched)
  {
    gchar granted_key[PREVIEW_MONITOR_KEY_LEN];
    _preview_get_monitor_key(_preview_get_window_monitor(dialog),
                             granted_key, sizeof(granted_key));
    if(granted_key[0] != '\0' && g_strcmp0(granted_key, _preview_monitor_key) != 0)
      g_strlcpy(_preview_monitor_key, granted_key, sizeof(_preview_monitor_key));
  }
}
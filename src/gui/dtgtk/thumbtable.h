/*
    This file is part of darktable,
    Copyright (C) 2009-2011 johannes hanika.
    Copyright (C) 2012 Christian Tellefsen.
    Copyright (C) 2012 Richard Wonka.
    Copyright (C) 2013-2014, 2016 Tobias Ellinghaus.
    Copyright (C) 2016 Roman Lebedev.
    Copyright (C) 2020-2021 Aldric Renaudin.
    Copyright (C) 2020 Bill Ferguson.
    Copyright (C) 2020, 2022 Philippe Weyland.
    Copyright (C) 2021-2022 Diederik Ter Rahe.
    Copyright (C) 2021 domosbg.
    Copyright (C) 2021 Erkan Ozgur Yilmaz.
    Copyright (C) 2021 luzpaz.
    Copyright (C) 2021 Pascal Obry.
    Copyright (C) 2022-2023, 2025-2026 Aurélien PIERRE.
    Copyright (C) 2022 Martin Bařinka.
    Copyright (C) 2026 Guillaume Stutin.

    darktable is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.
    
    darktable is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.
    
    You should have received a copy of the GNU General Public License
    along with darktable.  If not, see <http://www.gnu.org/licenses/>.
*/
/**
 * @file thumbtable.h
 * @brief A widget to manage and display image thumbnails in Ansel's lighttable and filmstrip views
 *
 * This implements an efficient thumbnail grid/table with support for:
 * - Dynamic loading/unloading of thumbnails based on visibility
 * - Drag and drop for reordering and file import
 * - Keyboard navigation
 * - Multiple selection modes
 * - Group management
 * - Custom overlays and zooming
 */


#include "gui/dtgtk/thumbnail.h"
#include "common/collection.h"
#include "common/debug.h"
#include "common/logging.h"

#include <gtk/gtk.h>
#include <gdk/gdk.h>
#include <stdint.h>

#ifndef DT_GUI_DTGTK_THUMBTABLE_H
#define DT_GUI_DTGTK_THUMBTABLE_H


/**
 * @enum dt_thumbtable_mode_t
 * @brief Display modes for the thumbnail table
 */
typedef enum dt_thumbtable_mode_t
{
  DT_THUMBTABLE_MODE_NONE,       /**< Invalid/uninitialized mode */
  DT_THUMBTABLE_MODE_FILEMANAGER,/**< Grid layout for lighttable view */
  DT_THUMBTABLE_MODE_FILMSTRIP   /**< Horizontal strip layout */
} dt_thumbtable_mode_t;



/**
 * @enum dt_thumbtable_zoom_t
 * @brief Zoom levels for thumbnail display
 */
typedef enum dt_thumbtable_zoom_t
{
  DT_THUMBTABLE_ZOOM_FIT = 0,    /**< Fit thumbnails to available space */
  DT_THUMBTABLE_ZOOM_HALF = 1,   /**< Display at 50% size */
  DT_THUMBTABLE_ZOOM_FULL = 2,   /**< Display at 100% size */
  DT_THUMBTABLE_ZOOM_TWICE = 3   /**< Display at 200% size */
} dt_thumbtable_zoom_t;


/**
 * @struct dt_thumbtable_cache_t
 * @brief Cache entry for a single thumbnail
 */
typedef struct dt_thumbtable_cache_t
{
  dt_thumbnail_t *thumb; /**< Pointer to thumbnail object */
  int32_t imgid; /**< ID of the image */
  int32_t groupid; /**< ID of the group */
} dt_thumbtable_cache_t;


// Per-mode layout strategy; defined privately in dtgtk/thumbtable_internal.h and set once in
// dt_thumbtable_new(). Stored here as an opaque pointer so external callers keep an intact struct
// without seeing the vtable internals.
typedef struct dt_thumbtable_layout_ops_t dt_thumbtable_layout_ops_t;

typedef struct dt_thumbtable_t
{
  dt_thumbtable_mode_t mode;

  // Layout strategy selected from `mode` at construction (grid vs. filmstrip frontend).
  const dt_thumbtable_layout_ops_t *ops;

  dt_thumbnail_overlay_t overlays;

  GtkWidget *grid; // GtkGrid

  // Store the current number of columns in grid
  int grid_cols;

  // Hash table of thumbnails loaded inside main widget (dt_thumbnail_t), keyed by imgid
  // for filmstrip and filemanager, this is all the images drawn at screen (even partially)
  // for zoommable, this is all the images in the row drawn at screen. We don't load laterals images on fly.
  GHashTable *list;

  int thumbs_per_row; // number of image in a row (1 for filmstrip ; MAX_ZOOM for zoomable)
  int thumb_width;              // demanded thumb size (real size can differ of 1 due to rounding)
  int thumb_height;
  int view_width, view_height; // last main widget size

  gboolean dragging;
  int last_x, last_y;         // last position of cursor during move
  int drag_dx, drag_dy;       // distance of move of the current dragging session
  dt_thumbnail_t *drag_thumb; // thumb currently dragged (under the mouse)

  // when performing a drag, we store the list of items to drag here
  // as this can change during the drag and drop (esp. because of the image_over_id)
  GList *drag_list;

  // nb of thumbnails loaded
  uint32_t thumb_nb;

  // Set to TRUE once the current collection has been loaded into thumbnails,
  // reset to FALSE on collection changed events.
  // When TRUE, we bypass (re)-init of the thumbnails.
  gboolean collection_inited;
  gboolean thumbs_inited;
  gboolean configured;

  // Checksum of the collection query for caching
  uint64_t collection_hash;
  int collection_count;

  int min_row_id;
  int max_row_id;

  // Our LUT of collection, mapping rowid (index) to imgid (content)
  dt_thumbtable_cache_t *lut;

  GtkWidget *scroll_window;

  // References to the scrollbar adjustments belonging to the parent widget
  GtkAdjustment *v_scrollbar;
  GtkAdjustment *h_scrollbar;
  double x_position;
  double y_position;

  // Overlay in which we insert the grid, in central view and filmstrip
  GtkWidget *parent_overlay;

  // Since GUI and background signals can init/delete/populate/iterate over the same stuff,
  // ensure iterations don't happen on stuff being deleted at the same time.
  // Protect only the loops of dynamic size
  dt_pthread_mutex_t lock;

  // signal that the current collection needs to be entirely flushed unconditionnaly
  gboolean reset_collection;

  // show extended overlays while holding alt key
  gboolean alternate_mode;

  // The rowid (aka index in thumbnail sequence) of the last active thumbnail
  // used as a fallback for missing imgid to sync scrolling when an image is evicted
  // from current collection
  int rowid;

  // The row a scroll asked to centre before the table was configured, -1 if none.
  // dt_thumbtable_configure() centres it once the geometry is known.
  int scroll_pending_rowid;

  // Set to TRUE to only display the group leader image
  gboolean collapse_groups;

  int32_t expanded_group_id; /**< The one group temporarily expanded in the Light Table, or UNKNOWN_IMAGE. */

  // Thumbnails inner zoom level
  dt_thumbtable_zoom_t zoom;

  // Show focus regions on thumbnails
  gboolean focus_regions;
  gboolean focus_peaking;

  gboolean draw_group_borders;

  // Coalesce layout/scroll updates outside of draw handlers.
  guint idle_update_id;
  guint focus_idle_id;
  // Destroys the thumbnails scrolled away from, once the current page is drawn.
  guint evict_idle_id;

  // Last parent overlay allocation (used to ignore no-op size-allocate signals).
  int last_parent_width;
  int last_parent_height;

  // Last known scrollbar allocation (used to ignore no-op size-allocate signals).
  int last_h_scrollbar_height;
  int last_v_scrollbar_width;

} dt_thumbtable_t;


/**
 * @brief Create a new thumbnail table widget
 * @param mode The display mode (filemanager or filmstrip)
 * @return New thumbtable instance or NULL on error
 *
 * Creates and initializes a new thumbnail table widget with drag-and-drop support,
 * keyboard navigation, and configurable overlays. The widget automatically handles
 * thumbnail loading/unloading as the view scrolls.
 */
dt_thumbtable_t *dt_thumbtable_new(dt_thumbtable_mode_t mode);
void dt_thumbtable_cleanup(dt_thumbtable_t *table);
void dt_thumbtable_stop(dt_thumbtable_t *table);
void dt_thumbtable_configure(dt_thumbtable_t *table);
void dt_thumbtable_update(dt_thumbtable_t *table);
void dt_thumbtable_set_parent(dt_thumbtable_t *table, dt_thumbtable_mode_t mode);
void dt_thumbtable_update_parent(dt_thumbtable_t *table);
void dt_thumbtable_queue_update(dt_thumbtable_t *table);

/**
 * @brief Apply grid configuration changes with proper event synchronization
 * @param table The thumbnail table
 *
 * This function should be called when grid properties like column count change.
 * It properly coalesces and orders the necessary updates:
 * 1. Configures the grid based on current column settings
 * 2. Updates and resizes all visible thumbnails
 * 3. Scrolls to maintain the active selection in view
 *
 * Unlike calling the functions separately, this ensures all operations happen
 * together in the correct order within a single idle callback, preventing
 * partial updates or out-of-sync scroll positions.
 */
void dt_thumbtable_apply_grid_configuration(dt_thumbtable_t *table);

/**
 * @brief Handle drag-and-drop data received
 * @param widget The widget receiving the drop
 * @param context The drag context
 * @param x Drop x coordinate
 * @param y Drop y coordinate
 * @param selection_data The dropped data
 * @param target_type Target type ID
 * @param time Timestamp
 * @param user_data User data (thumbtable instance)
 *
 * Handles drops of files/URIs onto the thumbtable. Files are imported into
 * the current film roll.
 */
void dt_thumbtable_event_dnd_received(GtkWidget *widget, GdkDragContext *context, gint x, gint y, GtkSelectionData *selection_data, guint target_type, guint time, gpointer user_data);

/**
 * @brief Set the overlay display mode for thumbnails
 * @param table The thumbnail table
 * @param over New overlay mode to use
 *
 * Changes how overlays (text, icons etc) are displayed on thumbnails.
 * Updates all visible thumbnails immediately.
 */
void dt_thumbtable_set_overlays_mode(dt_thumbtable_t *table, dt_thumbnail_overlay_t over);

// set zoom level
void dt_thumbtable_set_zoom(dt_thumbtable_t *table, dt_thumbtable_zoom_t level);
dt_thumbtable_zoom_t dt_thumbtable_get_zoom(dt_thumbtable_t *table);

// offset all the zoomed thumbnails by the same amount
void dt_thumbtable_offset_zoom(dt_thumbtable_t *table, const double delta_x, const double delta_y);

void dt_thumbtable_set_focus_regions(dt_thumbtable_t *table, gboolean enable);
gboolean dt_thumbtable_get_focus_regions(dt_thumbtable_t *table);

void dt_thumbtable_set_focus_peaking(dt_thumbtable_t *table, gboolean enable);
gboolean dt_thumbtable_get_focus_peaking(dt_thumbtable_t *table);

void dt_thumbtable_set_draw_group_borders(dt_thumbtable_t *table, gboolean enable);
gboolean dt_thumbtable_get_draw_group_borders(dt_thumbtable_t *table);

/**
 * @brief Toggle one temporarily expanded Light Table group.
 * @param table The Light Table thumbtable.
 * @param group_id The group representative ID.
 * @return TRUE when @p group_id is expanded after the call.
 *
 * A second call for the same group clears the expansion; a different group replaces it. A populated
 * table rebuilds its LUT and layout before this function returns.
 * Filmstrip tables do not own expansion state and return FALSE without changing state.
 */
gboolean dt_thumbtable_toggle_expanded_group(dt_thumbtable_t *table, int32_t group_id);

/**
 * @brief Clear the temporarily expanded Light Table group and rebuild its populated LUT.
 * @param table The Light Table thumbtable.
 */
void dt_thumbtable_clear_expanded_group(dt_thumbtable_t *table);

/**
 * @brief Clear Light Table expansion when a collection change invalidates its membership.
 * @details Representative-only reloads preserve expansion; the initiating GUI updates its group ID before reloading.
 * @return TRUE when an expanded group was cleared.
 */
gboolean dt_thumbtable_update_expanded_group_for_collection_change(dt_thumbtable_t *table,
                                                                    dt_collection_change_t query_change,
                                                                    dt_collection_properties_t changed_property,
                                                                    gboolean hash_changed,
                                                                    gboolean collapse_groups);

// signal that the current collection needs to be flushed entirely before being reloaded
void dt_thumbtable_reset_collection(dt_thumbtable_t *table);

gboolean dt_thumbtable_key_released_grid(GtkWidget *self, GdkEventKey *event, gpointer user_data);
gboolean dt_thumbtable_key_pressed_grid(GtkWidget *self, GdkEventKey *event, gpointer user_data);

// call this when the history of an image is changed and mipmap cache needs updating.
// reinit = TRUE will force-flush the existing thumbnail. imgid = -1 applies on all thumbnails in thumbtable.
void dt_thumbtable_refresh_thumbnail_real(dt_thumbtable_t *table, int32_t imgid, gboolean reinit);
/** @warning GUI THREAD ONLY. This ends in gtk_widget_queue_draw() on the thumbnail widgets,
  * which edits the toplevel's invalidation region -- calling it from a job, a pipeline
  * callback or an import worker corrupts structures the GUI thread is reading (Sentry
  * 142561119). Off-thread callers go through dt_thumbnail_notify_image_changed(), which
  * marshals onto the main loop. dt_widget_on_gui_thread() answers the question. */
#define dt_thumbtable_refresh_thumbnail(table, imgid, reinit) DT_DEBUG_TRACE_WRAPPER(DT_DEBUG_LIGHTTABLE, dt_thumbtable_refresh_thumbnail_real, (table), (imgid), (reinit))

// Copy cached thumbnail metadata by image id. Returns TRUE on success.
gboolean dt_thumbtable_get_thumbnail_info(dt_thumbtable_t *table, int32_t imgid, dt_image_t *out);

/**
 * @brief Select all images in the current grid
 * @param table The thumbnail table
 *
 * Selects all images currently displayed in the thumbnail table through the GUI.
 */
void dt_thumbtable_select_all(dt_thumbtable_t *table);

/**
 * @brief Select a range of images in the collection
 * @param table The thumbnail table
 * @param rowid Target row index to extend selection to
 *
 * Selects all images between the closest current selection bound and the specified rowid.
 * Used for shift-click selection behavior.
 */
void dt_thumbtable_select_range(dt_thumbtable_t *table, const int rowid);

/**
 * @brief Invert the current selection
 * @param table The thumbnail table
 *
 * Inverts the selection state of all images in the current collection.
 */
void dt_thumbtable_invert_selection(dt_thumbtable_t *table);

/**
 * @brief Update the mouse-over image ID with conflict resolution
 * @param table The thumbnail table
 * @param type The event type triggering the update
 * @param imgid Image ID the mouse is over
 *
 * Updates which image is considered "under the mouse", resolving conflicts
 * between mouse and keyboard events.
 */
void dt_thumbtable_dispatch_over(dt_thumbtable_t *table, GdkEventType type, int32_t imgid);

/**
 * @brief Scroll the view to show a specific image
 * @param table The thumbnail table
 * @param imgid The image ID to scroll to
 * @return 1 if successful, 0 if image not found
 */
int dt_thumbtable_scroll_to_imgid(dt_thumbtable_t *table, int32_t imgid);

/**
 * @brief Scroll to show the active row
 * @param table The thumbnail table
 * @return 1 if successful, 0 if no active row
 */
int dt_thumbtable_scroll_to_active_rowid(dt_thumbtable_t *table);

/**
 * @brief Scroll to show selected content
 * @param table The thumbnail table
 * @return 1 if successful, 0 if nothing to scroll to
 *
 * Scrolls to the first-selected image. If none selected, tries keyboard "over",
 * then mouse "over", then last active image, in this order.
 */
int dt_thumbtable_scroll_to_selection(dt_thumbtable_t *table);

/**
 * @brief Update internal active row tracking
 * @param table The thumbnail table
 *
 * Updates the internal first visible thumbnail index based on current scroll position.
 */
void dt_thumbtable_set_active_rowid(dt_thumbtable_t *table);

// Scroll to the first-selected image, or default to keyboard "over" then mouse "over", then last active image,
// in this order.
int dt_thumbtable_scroll_to_selection(dt_thumbtable_t *table);

/**
 * Gtk quick wrappers/helpers
 */

static inline void dt_thumbtable_redraw_real(dt_thumbtable_t *table)
{
  dt_thumbtable_queue_update(table);
  gtk_widget_queue_draw(table->grid);
}

#define dt_thumbtable_redraw(table) DT_DEBUG_TRACE_WRAPPER(DT_DEBUG_LIGHTTABLE, dt_thumbtable_redraw_real, (table))

/**
 * @brief Show the thumbnail table widget
 * @param table The thumbnail table
 *
 * Makes the widget visible and forces an update of the display.
 */
static inline void dt_thumbtable_show(dt_thumbtable_t *table)
{
  gtk_widget_show(table->parent_overlay);
  gtk_widget_show(table->scroll_window);
  gtk_widget_show(table->grid);

  // Thumbtable is prevented to configure and update, for
  // as long as it's hidden. We need to force the update now.
  dt_thumbtable_queue_update(table);
}

/**
 * @brief Hide the thumbnail table widget
 * @param table The thumbnail table
 */
static inline void dt_thumbtable_hide(dt_thumbtable_t *table)
{
  gtk_widget_hide(table->parent_overlay);
  gtk_widget_hide(table->scroll_window);
  gtk_widget_hide(table->grid);
}

#endif // DT_GUI_DTGTK_THUMBTABLE_H

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

/*
    This file is part of the Ansel project.
    Copyright (C) 2026 Guillaume Stutin.

    Ansel is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    Ansel is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
    GNU General Public License for more details.
*/

/** Studio Capture: the light, in the right panel, where what is used while shooting sits. A light
    is one of several kinds of device, a film-scanning light or studio flashes, each with its own page
    behind dt_lib_light_device_t (studio_light_device.h). This module lets the user choose the kind
    and shows its page; only the page chosen holds its hardware. doc/studio-capture.md has how a new
    kind is added. */

#include "common/conf.h"
#include "common/module_versioning.h"
#include "gui/window_manager.h"
#include "libs/lib.h"
#include "libs/lib_api.h"
#include "libs/studio_light_device.h"
#include "system/macros.h"
#include "system/mem_alloc.h"
#include "widgets/bauhaus.h"
#include "widgets/widget_settings.h"

#include <string.h>

DT_MODULE(1)

static const dt_lib_light_device_t *const _devices[] = { &dt_lib_light_scanlight };
#define LIGHT_DEVICES ((int)G_N_ELEMENTS(_devices))

typedef struct dt_lib_studio_light_t
{
  GtkWidget *device;   // which kind of light
  GtkWidget *stack;    // one page a kind
  void *data[LIGHT_DEVICES];
  int current;
} dt_lib_studio_light_t;

const char *name(__attribute__((unused)) dt_lib_module_t *self)
{
  return _("Light");
}

const char **views(__attribute__((unused)) dt_lib_module_t *self)
{
  static const char *v[] = { "studio_capture", NULL };
  return v;
}

uint32_t container(__attribute__((unused)) dt_lib_module_t *self)
{
  return DT_UI_CONTAINER_PANEL_RIGHT_CENTER;
}

int position()
{
  return 990;
}

static int _find_device(const char *name)
{
  for(int k = 0; k < LIGHT_DEVICES; k++)
    if(!g_strcmp0(_devices[k]->name, name)) return k;
  return -1;
}

static void _show_device(dt_lib_studio_light_t *d, const int k)
{
  if(k < 0 || k >= LIGHT_DEVICES || k == d->current) return;
  if(d->current >= 0 && d->current < LIGHT_DEVICES) _devices[d->current]->release(d->data[d->current]);
  d->current = k;
  gtk_stack_set_visible_child_name(GTK_STACK(d->stack), _devices[k]->name);
  dt_conf_set_string("studio_capture/light/device", _devices[k]->name);
}

static void _device_changed(GtkWidget *combo, dt_lib_studio_light_t *d)
{
  _show_device(d, dt_bauhaus_combobox_get(combo));
}

void gui_init(dt_lib_module_t *self)
{
  dt_lib_studio_light_t *d = (dt_lib_studio_light_t *)g_malloc0(sizeof(dt_lib_studio_light_t));
  self->data = d;
  d->current = -1;

  self->widget = gtk_box_new(GTK_ORIENTATION_VERTICAL, DT_GUI_BOX_SPACING);

  // No module, as in the other utility modules: a module would make it a processing module's control.
  d->device = dt_bauhaus_combobox_new(dt_bauhaus_get_global(), DT_GUI_MODULE(NULL));
  dt_bauhaus_widget_set_label(d->device, _("Device"));
  gtk_widget_set_tooltip_text(d->device, _("The kind of light to drive"));
  gtk_box_pack_start(GTK_BOX(self->widget), d->device, FALSE, FALSE, 0);

  // Each page takes its own height: a flash's page has nothing of a scanning light's.
  d->stack = gtk_stack_new();
  gtk_stack_set_homogeneous(GTK_STACK(d->stack), FALSE);
  gtk_box_pack_start(GTK_BOX(self->widget), d->stack, FALSE, FALSE, 0);

  for(int k = 0; k < LIGHT_DEVICES; k++)
  {
    dt_bauhaus_combobox_add(d->device, _(_devices[k]->label));
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, DT_GUI_BOX_SPACING);
    d->data[k] = _devices[k]->gui_init(page);
    // A stack shows only a visible child: shown now, before the frame's gtk_widget_show_all().
    gtk_widget_show(page);
    gtk_stack_add_named(GTK_STACK(d->stack), page, _devices[k]->name);
  }

  const int chosen = MAX(_find_device(dt_conf_get_string_const("studio_capture/light/device")), 0);
  dt_bauhaus_combobox_set(d->device, chosen);
  _show_device(d, chosen);
  g_signal_connect(G_OBJECT(d->device), "value-changed", G_CALLBACK(_device_changed), d);
}

void view_enter(struct dt_lib_module_t *self, __attribute__((unused)) struct dt_view_t *old_view,
                __attribute__((unused)) struct dt_view_t *new_view)
{
  const dt_lib_studio_light_t *d = (const dt_lib_studio_light_t *)self->data;
  _devices[d->current]->view_enter(d->data[d->current]);
}

void gui_cleanup(dt_lib_module_t *self)
{
  // Leaving the view at quit cleans up first, then dt_lib_cleanup() calls again.
  if(IS_NULL_PTR(self->data)) return;
  const dt_lib_studio_light_t *d = (const dt_lib_studio_light_t *)self->data;
  for(int k = 0; k < LIGHT_DEVICES; k++) _devices[k]->gui_cleanup(d->data[k]);
  dt_free(self->data);
}

/* A preset is the name of its kind of light, its NUL, then that kind's own settings: applied, it
 * chooses that kind. */
void *get_params(dt_lib_module_t *self, int *size)
{
  const dt_lib_studio_light_t *d = (const dt_lib_studio_light_t *)self->data;
  const dt_lib_light_device_t *device = _devices[d->current];
  int device_size = 0;
  void *device_params = device->get_params(d->data[d->current], &device_size);
  const size_t name_size = strlen(device->name) + 1;
  char *params = g_malloc(name_size + device_size);
  memcpy(params, device->name, name_size);
  memcpy(params + name_size, device_params, device_size);
  dt_free(device_params);
  *size = (int)name_size + device_size;
  return params;
}

int set_params(dt_lib_module_t *self, const void *params, int size)
{
  dt_lib_studio_light_t *d = (dt_lib_studio_light_t *)self->data;
  const char *name = (const char *)params;
  const char *end = memchr(name, '\0', size);
  if(IS_NULL_PTR(end)) return 1;
  const int k = _find_device(name);
  if(k < 0) return 1;
  const int name_size = (int)(end - name) + 1;
  if(_devices[k]->set_params(d->data[k], name + name_size, size - name_size)) return 1;
  // The combobox's own callback shows the page.
  dt_bauhaus_combobox_set(d->device, k);
  return 0;
}

// clang-format off
// modelines: These editor modelines have been set for all relevant files by tools/update_modelines.py
// vim: shiftwidth=2 expandtab tabstop=2 cindent
// kate: tab-indents: off; indent-width 2; replace-tabs on; indent-mode cstyle; remove-trailing-spaces modified;
// clang-format on

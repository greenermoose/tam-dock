/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_POWER_WIDGET_H
#define DOCK_POWER_WIDGET_H

#include <atom/atom.h>
#include <json-c/json.h>
#include <stdbool.h>

#define POWER_ID "tamlinux.power"

void power_start(void (*changed)(void));
void power_stop(void);
void power_update(json_object *settings, bool enabled);
bool power_visible(void);
const char *power_label(void);
const char *power_tooltip(void);
void power_refresh(void);
void power_toggle_percentage(void);
bool power_panel(atom_widget *parent, void (*close_cb)(void));

/* Persisted by main.c, mirroring tray_request_save. */
bool power_request_save(void);
json_object *power_settings_values(void);
bool power_save_settings(const char *path, json_object *doc,
	json_object *values);

#endif

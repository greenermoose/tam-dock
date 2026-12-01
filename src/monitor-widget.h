/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_MONITOR_WIDGET_H
#define DOCK_MONITOR_WIDGET_H

#include <atom/atom.h>
#include <json-c/json.h>
#include <stdbool.h>

#define MONITOR_ID "fred.monitor"
#define MONITOR_GLYPH "\xf3\xb0\x8d\xb9" /* 󰍹 */
#define MONITOR_VERSION "2.0.6"

void monitor_start(void (*changed)(void));
void monitor_stop(void);
void monitor_update(json_object *settings, bool active);
const char *monitor_label(void);
const char *monitor_tooltip(void);
void monitor_refresh(void);
bool monitor_panel(atom_widget *parent, void (*close_cb)(void));

#endif

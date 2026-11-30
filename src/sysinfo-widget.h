/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_SYSINFO_WIDGET_H
#define DOCK_SYSINFO_WIDGET_H

#include <atom/atom.h>
#include <json-c/json.h>
#include <stdbool.h>

#define SYSINFO_ID "fred.sysinfo"
#define SYSINFO_GLYPH "\xf3\xb0\x8d\x9b"

void sysinfo_start(void (*changed)(void));
void sysinfo_stop(void);
void sysinfo_update(json_object *settings, bool enabled);
const char *sysinfo_tooltip(void);
void sysinfo_refresh(void);
bool sysinfo_panel(atom_widget *parent, void (*close_cb)(void));

#endif

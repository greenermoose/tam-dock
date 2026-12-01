/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_DISPLAY_WIDGET_H
#define DOCK_DISPLAY_WIDGET_H

#include <atom/atom.h>
#include <json-c/json.h>
#include <stdbool.h>

#define DISPLAY_ID "tamlinux.display"
#define DISPLAY_GLYPH "\xf3\xb0\x8d\xb9" /* 󰍹 */

void display_start(void (*changed)(void));
void display_stop(void);
void display_update(json_object *settings, bool enabled);
bool display_visible(void);
const char *display_label(void);
const char *display_tooltip(void);
void display_refresh(void);
void display_toggle_nightlight(void);
bool display_panel(atom_widget *parent, void (*close_cb)(void));

#endif

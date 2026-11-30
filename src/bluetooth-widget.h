/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_BLUETOOTH_WIDGET_H
#define DOCK_BLUETOOTH_WIDGET_H

#include <atom/atom.h>
#include <json-c/json.h>
#include <stdbool.h>

#define BLUETOOTH_ID "tamlinux.bluetooth"
#define BLUETOOTH_GLYPH_OFF "\xf3\xb0\x82\xb2"       /* 󰂲 */
#define BLUETOOTH_GLYPH_CONNECTED "\xf3\xb0\x82\xb1" /* 󰂱 */
#define BLUETOOTH_GLYPH_ON "\xf3\xb0\x82\xaf"        /* 󰂯 */

void bluetooth_start(void (*changed)(void));
void bluetooth_stop(void);
void bluetooth_update(json_object *settings, bool enabled);
bool bluetooth_visible(void);
const char *bluetooth_label(void);
const char *bluetooth_tooltip(void);
void bluetooth_refresh(void);
void bluetooth_toggle_power(void);
bool bluetooth_panel(atom_widget *parent, void (*close_cb)(void));

#endif

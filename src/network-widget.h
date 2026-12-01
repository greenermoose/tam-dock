/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_NETWORK_WIDGET_H
#define DOCK_NETWORK_WIDGET_H

#include <atom/atom.h>
#include <json-c/json.h>
#include <stdbool.h>

#define NETWORK_ID "tamlinux.network"
#define NETWORK_GLYPH_ETHERNET "\xf3\xb0\x88\x80"
#define NETWORK_GLYPH_DISCONNECTED "\xf3\xb0\xa4\xae"

void network_start(void (*changed)(void));
void network_stop(void);
void network_update(json_object *settings, bool enabled);
const char *network_label(void);
const char *network_tooltip(void);
void network_refresh(void);
void network_show_qr(void);
void network_speed_test(void);
bool network_panel(atom_widget *parent, void (*close_cb)(void));

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_TIDES_WIDGET_H
#define DOCK_TIDES_WIDGET_H
#include <atom/atom.h>
#include <json-c/json.h>
#include <stdbool.h>

#define TIDES_ID "fred.tides"
void tides_start(void (*changed)(void));
void tides_stop(void);
void tides_update(json_object *settings, bool enabled);
void tides_refresh(void);
void tides_notify(void);
const char *tides_label(void);
const char *tides_tooltip(void);
bool tides_panel(atom_widget *parent);

#endif

/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_AGENTS_WIDGET_H
#define DOCK_AGENTS_WIDGET_H

#include <atom/atom.h>
#include <json-c/json.h>
#include <stdbool.h>

#define AGENTS_ID "fred.agents"
#define AGENTS_GLYPH "\xf3\xb1\x9a\xa3"

void agents_start(void (*changed)(void));
void agents_stop(void);
void agents_update(json_object *settings, bool enabled);
bool agents_visible(void);
bool agents_alarming(void);
const char *agents_tooltip(void);
void agents_refresh(void);
void agents_next(void);
void agents_launch(atom_widget *anchor);
bool agents_panel(atom_widget *parent, void (*close_cb)(void));

#endif

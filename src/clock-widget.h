/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_CLOCK_WIDGET_H
#define DOCK_CLOCK_WIDGET_H

#include <atom/atom.h>
#include <glib.h>
#include <json-c/json.h>
#include <stdbool.h>
#include <time.h>

char *clock_format(GDateTime *date, const char *pattern);
const char *clock_next_format(json_object *entry);
char *clock_countdown(json_object *events, time_t now, int minutes);
bool clock_event_on_day(json_object *event, const char *day);
int clock_week_start(json_object *entry);
json_object *clock_read_cache(const char *dir);
bool clock_save_format(const char *path, json_object *doc, const char *format);

void clock_start(void);
void clock_stop(void);
bool clock_update(json_object *entry, bool enabled);
void clock_refresh_on_open(void);
const char *clock_label(void);
const char *clock_tooltip(void);
bool clock_agenda(atom_widget *parent, json_object *entry);
bool clock_timezone(atom_widget *parent);

#endif

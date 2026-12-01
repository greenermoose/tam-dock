/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_CLOCK_WIDGET_H
#define DOCK_CLOCK_WIDGET_H

#include <atom/atom.h>
#include <glib.h>
#include "dock-json.h"
#include <stdbool.h>
#include <time.h>

char *clock_format(GDateTime *date, const char *pattern);
const char *clock_next_format(dock_json *entry);
char *clock_countdown(dock_json *events, time_t now, int minutes);
dock_json *clock_read_cache(const char *dir);
bool clock_save_format(const char *path, dock_json *doc, const char *format);
bool clock_save_settings(const char *path, dock_json *doc, dock_json *values);

void clock_start(void);
void clock_stop(void);
bool clock_update(dock_json *entry, bool enabled);
const char *clock_label(void);
const char *clock_tooltip(void);
bool clock_timezone(atom_widget *parent);

#endif

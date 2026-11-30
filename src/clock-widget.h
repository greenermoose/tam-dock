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
bool clock_save_settings(const char *path, json_object *doc, json_object *values);

/* Stock Model.js rules. 0 means unset; expectancy defaults to 90. */
int clock_birth_year(json_object *value, int current_year);
int clock_life_expectancy(json_object *value);
double clock_year_progress(int year, int month, int day);
double clock_life_progress(int age, int expectancy);
bool clock_journal_args(const char *day, bool quick, const char *argv[4]);
bool clock_meeting_url_ok(const char *url);
bool clock_time_ok(const char *hhmm);
char *clock_agenda_markdown(json_object *events, const char *day, const char *account);
/* NULL-terminated argv after the helper path, or NULL when invalid. */
GPtrArray *clock_add_args(const char *helper, const char *day, const char *title,
	bool all_day, const char *start, const char *end, const char *location);

void clock_start(void);
void clock_stop(void);
bool clock_update(json_object *entry, bool enabled);
void clock_refresh_on_open(void);
const char *clock_label(void);
const char *clock_tooltip(void);
/* Writes fred.clock settings; values is borrowed. Returns true when saved. */
typedef bool (*clock_save_fn)(json_object *values);
bool clock_agenda(atom_widget *parent, json_object *entry, clock_save_fn save,
	void (*close)(void));
bool clock_timezone(atom_widget *parent);

#endif

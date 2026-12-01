/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_CLOCK_PRIVATE_H
#define DOCK_CLOCK_PRIVATE_H

#include "calendar-widget.h"
#include "dock-util.h"
#include <tam.h>

static const char *const weekdays[] = {
	"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"
};

/* Internal clock and calendar helpers. Cache data is borrowed. */
dock_json *clock_cached_events(void);
const char *clock_local_ics(void);
void clock_refetch_agenda(void);
void clock_refresh_on_open(void);
void calendar_refresh(void);
void calendar_stop(void);
bool clock_offline(void);
char *clock_plugin_helper(const char *name);
char *clock_tam_helper(const char *command);
char **clock_closed_environment(const char *const keys[]);
tam_exec_proc_t *clock_run(const char *const env_keys[], const char *const args[],
	int deadline, tam_exec_done_fn done, void *data);
void clock_finish_job(tam_exec_proc_t **job);

static inline dock_json *member(dock_json *obj, const char *key)
{
	dock_json *value = NULL;
	dock_json_object_get_ex(obj, key, &value);
	return value;
}

static inline const char *string(dock_json *obj, const char *key, const char *fallback)
{
	dock_json *value = member(obj, key);
	if (!dock_json_is_type(value, DOCK_JSON_STRING) ||
	    (size_t)dock_json_get_string_len(value) > 4096)
		return fallback;
	const char *str = dock_json_get_string(value);
	return strlen(str) == (size_t)dock_json_get_string_len(value) ? str : fallback;
}

static inline size_t event_count(dock_json *events)
{
	return dock_json_is_type(events, DOCK_JSON_ARRAY) ?
		MIN(dock_json_array_length(events), 5000) : 0;
}

static inline atom_widget *button_add(atom_widget *parent, const char *text, atom_cb action, void *data)
{
	return dock_button_add(parent, text, action, data);
}

#endif

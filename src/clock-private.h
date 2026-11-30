/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_CLOCK_PRIVATE_H
#define DOCK_CLOCK_PRIVATE_H

#include "calendar-widget.h"
#include <tam.h>

static const char *const weekdays[] = {
	"Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"
};

/* Internal clock and calendar helpers. Cache data is borrowed. */
json_object *clock_cached_events(void);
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

static inline json_object *member(json_object *obj, const char *key)
{
	json_object *value = NULL;
	json_object_object_get_ex(obj, key, &value);
	return value;
}

static inline const char *string(json_object *obj, const char *key, const char *fallback)
{
	json_object *value = member(obj, key);
	if (!json_object_is_type(value, json_type_string) ||
	    (size_t)json_object_get_string_len(value) > 4096)
		return fallback;
	const char *str = json_object_get_string(value);
	return strlen(str) == (size_t)json_object_get_string_len(value) ? str : fallback;
}

static inline size_t event_count(json_object *events)
{
	return json_object_is_type(events, json_type_array) ?
		MIN(json_object_array_length(events), 5000) : 0;
}

static inline atom_widget *button_add(atom_widget *parent, const char *text, atom_cb action, void *data)
{
	atom_widget *button = atom_button_add(parent, text);
	if (!button || atom_on(button, ATOM_CLICKED, action, data) != 0)
		return NULL;
	return button;
}

#endif

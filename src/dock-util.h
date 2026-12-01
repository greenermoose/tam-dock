/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_UTIL_H
#define DOCK_UTIL_H

#include <atom/atom.h>
#include <glib.h>
#include "dock-json.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>

static inline dock_json *dock_json_member(dock_json *obj, const char *key)
{
	dock_json *value = NULL;
	dock_json_object_get_ex(obj, key, &value);
	return value;
}

static inline const char *dock_json_str(dock_json *obj, const char *key,
	const char *fallback)
{
	dock_json *value = dock_json_member(obj, key);
	if (!dock_json_is_type(value, DOCK_JSON_STRING))
		return fallback;
	size_t len = (size_t)dock_json_get_string_len(value);
	const char *str = dock_json_get_string(value);
	return str && strlen(str) == len ? str : fallback;
}

static inline bool dock_same_file(const struct stat *a, const struct stat *b)
{
	return a->st_dev == b->st_dev && a->st_ino == b->st_ino &&
		a->st_size == b->st_size &&
		a->st_mtim.tv_sec == b->st_mtim.tv_sec &&
		a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
		a->st_ctim.tv_sec == b->st_ctim.tv_sec &&
		a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

static inline atom_widget *dock_button_add(atom_widget *parent, const char *text,
	atom_cb cb, void *data)
{
	atom_widget *button = atom_button_add(parent, text);
	if (!button || atom_on(button, ATOM_CLICKED, cb, data) != 0) {
		atom_del(button);
		return NULL;
	}
	return button;
}

double dock_json_num(dock_json *obj, const char *key, double fallback);
dock_json *dock_json_parse_strict(const char *bytes, size_t len, enum dock_json_kind expected);
dock_json *dock_json_read_file(const char *path, size_t limit,
	enum dock_json_kind expected, struct stat *stamp);

/* Progressive bar rows keep the center anchor plus the last keep other
 * controls in layout order. Fills kept[] for count controls; anchor ==
 * SIZE_MAX (or out of range) keeps no anchor. Pure: unit-tested. */
void prog_keep(size_t count, size_t anchor, size_t keep, bool *kept);

char **dock_closed_env(const char *const keys[]);
char *dock_plugin_helper(const char *plugin_id, const char *rel_path);
char *dock_tam_helper(const char *command);

#endif

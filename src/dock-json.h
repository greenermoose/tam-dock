/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_JSON_H
#define DOCK_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct dock_json dock_json;
enum dock_json_kind {
	DOCK_JSON_NULL, DOCK_JSON_BOOL, DOCK_JSON_DOUBLE, DOCK_JSON_INT,
	DOCK_JSON_OBJECT, DOCK_JSON_ARRAY, DOCK_JSON_STRING,
};

dock_json *dock_json_parse(const char *text);
dock_json *dock_json_parse_n(const char *text, size_t size, size_t max_depth);
dock_json *dock_json_from_file(const char *path);
dock_json *dock_json_new_null(void);
dock_json *dock_json_new_boolean(bool value);
dock_json *dock_json_new_double(double value);
dock_json *dock_json_new_int(int value);
dock_json *dock_json_new_int64(int64_t value);
dock_json *dock_json_new_object(void);
dock_json *dock_json_new_array(void);
dock_json *dock_json_new_string(const char *value);

dock_json *dock_json_get(dock_json *node);
void dock_json_put(dock_json *node);
bool dock_json_is_type(const dock_json *node, enum dock_json_kind kind);
const char *dock_json_get_string(const dock_json *node);
size_t dock_json_get_string_len(const dock_json *node);
int dock_json_get_int(const dock_json *node);
int64_t dock_json_get_int64(const dock_json *node);
double dock_json_get_double(const dock_json *node);
bool dock_json_get_boolean(const dock_json *node);

size_t dock_json_object_length(const dock_json *node);
bool dock_json_object_get_ex(const dock_json *node, const char *key, dock_json **value);
dock_json *dock_json_object_get(const dock_json *node, const char *key);
/* Successful insertion takes ownership of the supplied reference. */
int dock_json_object_add(dock_json *node, const char *key, dock_json *value);
void dock_json_object_del(dock_json *node, const char *key);
bool dock_json_member_at(const dock_json *node, size_t index, const char **key, dock_json **value);

#define dock_json_object_foreach(node, key, value) \
	for (const char *key = NULL; !key; key = "") \
		for (dock_json *value = NULL; !key; key = "") \
			for (size_t dock_json_index = 0; \
			     dock_json_member_at(node, dock_json_index, &key, &value); ++dock_json_index)

size_t dock_json_array_length(const dock_json *node);
dock_json *dock_json_array_get_idx(const dock_json *node, size_t index);
int dock_json_array_add(dock_json *node, dock_json *value);
int dock_json_array_put_idx(dock_json *node, size_t index, dock_json *value);
int dock_json_array_del_idx(dock_json *node, size_t index, size_t count);

bool dock_json_equal(const dock_json *left, const dock_json *right);
dock_json *dock_json_clone(const dock_json *node);
/* Borrowed until the next serialization of this node or its release. */
enum dock_json_style { DOCK_JSON_COMPACT, DOCK_JSON_PRETTY, DOCK_JSON_PRETTY_SPACED };
const char *dock_json_format(dock_json *node, enum dock_json_style style);

#endif

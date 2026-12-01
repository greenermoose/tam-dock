/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "dock-json.h"

#include <tam.h>
#include <inttypes.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FILE_LIMIT = 16 * 1024 * 1024, TREE_DEPTH = 64 };

struct member {
	char *key;
	dock_json *value;
};

struct dock_json {
	enum dock_json_kind kind;
	size_t references;
	tam_vec_t children;
	tam_map_t *keys;
	char *text;
	size_t length;
	double real;
	int64_t integer;
	tam_str_t formatted;
};

static dock_json *create(enum dock_json_kind kind)
{
	dock_json *node = calloc(1, sizeof *node);
	if (node) {
		node->kind = kind;
		node->references = 1;
		if (kind == DOCK_JSON_OBJECT) {
			node->keys = tam_map_new(0);
			if (!node->keys) {
				free(node);
				return NULL;
			}
		}
		if (kind == DOCK_JSON_OBJECT || kind == DOCK_JSON_ARRAY)
			tam_vec_init(&node->children, sizeof(struct member));
	}
	return node;
}

dock_json *dock_json_get(dock_json *node)
{
	if (node)
		++node->references;
	return node;
}

void dock_json_put(dock_json *node)
{
	if (!node || --node->references)
		return;
	for (size_t i = 0; i < node->children.len; ++i) {
		struct member *child = tam_vec_at(&node->children, i);
		free(child->key);
		dock_json_put(child->value);
	}
	tam_vec_free(&node->children);
	tam_map_free(node->keys);
	free(node->text);
	tam_str_free(node->formatted);
	free(node);
}

bool dock_json_is_type(const dock_json *node, enum dock_json_kind kind)
{
	return (node ? node->kind : DOCK_JSON_NULL) == kind;
}

dock_json *dock_json_new_null(void) { return create(DOCK_JSON_NULL); }
dock_json *dock_json_new_object(void) { return create(DOCK_JSON_OBJECT); }
dock_json *dock_json_new_array(void) { return create(DOCK_JSON_ARRAY); }

dock_json *dock_json_new_int64(int64_t value)
{
	dock_json *node = create(DOCK_JSON_INT);
	if (node)
		node->integer = value;
	return node;
}

dock_json *dock_json_new_int(int value) { return dock_json_new_int64(value); }

dock_json *dock_json_new_boolean(bool value)
{
	dock_json *node = create(DOCK_JSON_BOOL);
	if (node)
		node->integer = value;
	return node;
}

dock_json *dock_json_new_double(double value)
{
	dock_json *node = create(DOCK_JSON_DOUBLE);
	if (node)
		node->real = value;
	return node;
}

static dock_json *take_text(enum dock_json_kind kind, char *text, size_t length)
{
	dock_json *node = text ? create(kind) : NULL;
	if (node) {
		node->text = text;
		node->length = length;
	} else {
		free(text);
	}
	return node;
}

dock_json *dock_json_new_string(const char *value)
{
	return value ? take_text(DOCK_JSON_STRING, strdup(value), strlen(value)) : NULL;
}

const char *dock_json_get_string(const dock_json *node)
{
	return node && node->kind == DOCK_JSON_STRING ? node->text : NULL;
}

size_t dock_json_get_string_len(const dock_json *node)
{
	return dock_json_get_string(node) ? node->length : 0;
}

double dock_json_get_double(const dock_json *node)
{
	if (dock_json_is_type(node, DOCK_JSON_DOUBLE))
		return node->real;
	if (dock_json_is_type(node, DOCK_JSON_STRING)) {
		double value;
		tam_sv_t text = {node->text, node->length};
		return tam_parse_sv_f64(text, 0, &value) == 0 ? value : 0;
	}
	return node ? (double)node->integer : 0;
}

int64_t dock_json_get_int64(const dock_json *node)
{
	if (dock_json_is_type(node, DOCK_JSON_DOUBLE)) {
		if (isnan(node->real))
			return 0;
		if (node->real >= (double)INT64_MAX)
			return INT64_MAX;
		if (node->real <= (double)INT64_MIN)
			return INT64_MIN;
		return (int64_t)node->real;
	}
	if (dock_json_is_type(node, DOCK_JSON_STRING)) {
		int64_t value;
		tam_sv_t text = {node->text, node->length};
		return tam_parse_sv_i64(text, 10, 0, &value) == 0 ? value : 0;
	}
	return node ? node->integer : 0;
}

int dock_json_get_int(const dock_json *node)
{
	int64_t value = dock_json_get_int64(node);
	return value > INT_MAX ? INT_MAX : value < INT_MIN ? INT_MIN : (int)value;
}

bool dock_json_get_boolean(const dock_json *node)
{
	if (dock_json_is_type(node, DOCK_JSON_STRING))
		return node->length != 0;
	return dock_json_get_double(node) != 0;
}

size_t dock_json_object_length(const dock_json *node)
{
	return dock_json_is_type(node, DOCK_JSON_OBJECT) ? node->children.len : 0;
}

bool dock_json_member_at(const dock_json *node, size_t index, const char **key, dock_json **value)
{
	if (index >= dock_json_object_length(node))
		return false;
	struct member *child = tam_vec_at(&node->children, index);
	*key = child->key;
	*value = child->value;
	return true;
}

static size_t key_index(const dock_json *node, const char *key)
{
	void *index;
	return node && tam_map_get_cstr(node->keys, key, &index) ?
		(size_t)(uintptr_t)index - 1 : dock_json_object_length(node);
}

bool dock_json_object_get_ex(const dock_json *node, const char *key, dock_json **value)
{
	size_t index = key_index(node, key);
	const char *found;
	if (dock_json_member_at(node, index, &found, value))
		return true;
	*value = NULL;
	return false;
}

dock_json *dock_json_object_get(const dock_json *node, const char *key)
{
	dock_json *value;
	dock_json_object_get_ex(node, key, &value);
	return value;
}

static void replace(struct member *child, dock_json *value)
{
	dock_json_put(child->value);
	child->value = value;
}

int dock_json_object_add(dock_json *node, const char *key, dock_json *value)
{
	if (!dock_json_is_type(node, DOCK_JSON_OBJECT) || !key || node == value)
		return -1;
	size_t index = key_index(node, key);
	struct member *existing = tam_vec_at(&node->children, index);
	if (existing) {
		replace(existing, value);
		return 0;
	}
	struct member child = {strdup(key), value};
	if (child.key && tam_vec_push(&node->children, &child) == 0) {
		if (tam_map_put_cstr(node->keys, key, (void *)(uintptr_t)(index + 1), NULL) >= 0)
			return 0;
		tam_vec_pop(&node->children, NULL);
	}
	free(child.key);
	return -1;
}

void dock_json_object_del(dock_json *node, const char *key)
{
	if (!dock_json_is_type(node, DOCK_JSON_OBJECT))
		return;
	size_t index = key_index(node, key);
	struct member child;
	if (tam_vec_remove(&node->children, index, &child) != 0)
		return;
	tam_map_del_cstr(node->keys, key, NULL);
	free(child.key);
	dock_json_put(child.value);
	for (size_t i = index; i < node->children.len; ++i) {
		struct member *shifted = tam_vec_at(&node->children, i);
		tam_map_put_cstr(node->keys, shifted->key, (void *)(uintptr_t)(i + 1), NULL);
	}
}

size_t dock_json_array_length(const dock_json *node)
{
	return dock_json_is_type(node, DOCK_JSON_ARRAY) ? node->children.len : 0;
}

dock_json *dock_json_array_get_idx(const dock_json *node, size_t index)
{
	if (index >= dock_json_array_length(node))
		return NULL;
	struct member *child = tam_vec_at(&node->children, index);
	return child->value;
}

int dock_json_array_add(dock_json *node, dock_json *value)
{
	if (!dock_json_is_type(node, DOCK_JSON_ARRAY) || node == value)
		return -1;
	struct member child = {NULL, value};
	return tam_vec_push(&node->children, &child);
}

int dock_json_array_put_idx(dock_json *node, size_t index, dock_json *value)
{
	if (node == value || index >= dock_json_array_length(node))
		return -1;
	replace(tam_vec_at(&node->children, index), value);
	return 0;
}

int dock_json_array_del_idx(dock_json *node, size_t index, size_t count)
{
	size_t length = dock_json_array_length(node);
	if (index > length || count > length - index)
		return -1;
	for (size_t i = 0; i < count; ++i) {
		struct member child;
		tam_vec_remove(&node->children, index, &child);
		dock_json_put(child.value);
	}
	return 0;
}

static dock_json *read_value(tam_json_t *reader, tam_json_type_t event);

static dock_json *read_children(tam_json_t *reader, bool object)
{
	dock_json *node = object ? dock_json_new_object() : dock_json_new_array();
	if (!node)
		return NULL;
	tam_json_type_t end = object ? TAM_JSON_OBJECT_END : TAM_JSON_ARRAY_END;
	tam_json_type_t event;
	while ((event = tam_json_next(reader)) != end) {
		char *key = NULL;
		if (object) {
			size_t length;
			if (event != TAM_JSON_KEY)
				break;
			key = tam_json_string_dup(reader, &length);
			if (!key || memchr(key, 0, length)) {
				free(key);
				break;
			}
			event = tam_json_next(reader);
		}
		dock_json *value = read_value(reader, event);
		int status = !value ? -1 : object ? dock_json_object_add(node, key, value) :
			dock_json_array_add(node, value);
		free(key);
		if (status != 0) {
			dock_json_put(value);
			break;
		}
	}
	if (event == end)
		return node;
	dock_json_put(node);
	return NULL;
}

static dock_json *read_value(tam_json_t *reader, tam_json_type_t event)
{
	switch (event) {
	case TAM_JSON_OBJECT_START: return read_children(reader, true);
	case TAM_JSON_ARRAY_START: return read_children(reader, false);
	case TAM_JSON_NULL: return dock_json_new_null();
	case TAM_JSON_TRUE: return dock_json_new_boolean(true);
	case TAM_JSON_FALSE: return dock_json_new_boolean(false);
	case TAM_JSON_STRING: {
		size_t length = 0;
		char *text = tam_json_string_dup(reader, &length);
		return take_text(DOCK_JSON_STRING, text, length);
	}
	case TAM_JSON_NUMBER: {
		tam_sv_t number = tam_json_raw(reader);
		bool fraction = memchr(number.ptr, '.', number.len) ||
			memchr(number.ptr, 'e', number.len) || memchr(number.ptr, 'E', number.len);
		dock_json *node = take_text(fraction ? DOCK_JSON_DOUBLE : DOCK_JSON_INT,
			strndup(number.ptr, number.len), number.len);
		if (node && fraction && tam_json_f64(reader, &node->real) != 0) {
			locale_t locale = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
			if (!locale) {
				dock_json_put(node);
				return NULL;
			}
			node->real = strtod_l(node->text, NULL, locale);
			freelocale(locale);
		}
		if (node && !fraction && tam_json_i64(reader, &node->integer) != 0)
			node->integer = number.ptr[0] == '-' ? INT64_MIN : INT64_MAX;
		return node;
	}
	default: return NULL;
	}
}

dock_json *dock_json_parse_n(const char *text, size_t size, size_t max_depth)
{
	tam_json_t reader;
	tam_json_opts_t options = {.max_depth = max_depth && max_depth < TREE_DEPTH ? max_depth : TREE_DEPTH};
	if (!text || size > FILE_LIMIT || tam_json_init(&reader, text, size, &options) != 0)
		return NULL;
	dock_json *node = read_value(&reader, tam_json_next(&reader));
	if (node && tam_json_next(&reader) != TAM_JSON_END) {
		dock_json_put(node);
		return NULL;
	}
	return node;
}

dock_json *dock_json_parse(const char *text)
{
	return text ? dock_json_parse_n(text, strlen(text), 0) : NULL;
}

dock_json *dock_json_from_file(const char *path)
{
	size_t size;
	char *text = tam_fs_read(path, FILE_LIMIT, &size);
	if (!text)
		return NULL;
	dock_json *node = dock_json_parse_n(text, size, 0);
	free(text);
	return node;
}

dock_json *dock_json_clone(const dock_json *node)
{
	if (!node)
		return dock_json_new_null();
	dock_json *copy = create(node->kind);
	if (!copy)
		return NULL;
	copy->integer = node->integer;
	copy->real = node->real;
	copy->length = node->length;
	if (node->text && !(copy->text = malloc(node->length + 1))) {
		dock_json_put(copy);
		return NULL;
	}
	if (copy->text)
		memcpy(copy->text, node->text, node->length + 1);
	for (size_t i = 0; i < node->children.len; ++i) {
		struct member *child = tam_vec_at(&node->children, i);
		dock_json *value = dock_json_clone(child->value);
		int status = !value ? -1 : child->key ?
			dock_json_object_add(copy, child->key, value) :
			dock_json_array_add(copy, value);
		if (status != 0) {
			dock_json_put(value);
			dock_json_put(copy);
			return NULL;
		}
	}
	return copy;
}

bool dock_json_equal(const dock_json *left, const dock_json *right)
{
	if (left == right)
		return true;
	if (!left || !right)
		return dock_json_is_type(left, DOCK_JSON_NULL) && dock_json_is_type(right, DOCK_JSON_NULL);
	if (left->kind != right->kind || left->children.len != right->children.len)
		return false;
	switch (left->kind) {
	case DOCK_JSON_NULL: return true;
	case DOCK_JSON_BOOL:
	case DOCK_JSON_INT: return left->integer == right->integer;
	case DOCK_JSON_DOUBLE: return left->real == right->real;
	case DOCK_JSON_STRING:
		return left->length == right->length && memcmp(left->text, right->text, left->length) == 0;
	case DOCK_JSON_ARRAY:
	case DOCK_JSON_OBJECT:
		break;
	}
	for (size_t i = 0; i < left->children.len; ++i) {
		struct member *child = tam_vec_at(&left->children, i);
		dock_json *match;
		if (child->key && !dock_json_object_get_ex(right, child->key, &match))
			return false;
		if (!child->key)
			match = dock_json_array_get_idx(right, i);
		if (!dock_json_equal(child->value, match))
			return false;
	}
	return true;
}

static bool append(tam_str_t *out, const char *text)
{
	tam_str_t next = tam_str_cat(*out, text);
	if (!next)
		return false;
	*out = next;
	return true;
}

static bool append_json_string(tam_str_t *out, const char *text, size_t size)
{
	if (!append(out, "\""))
		return false;
	size_t offset = 0;
	while (offset < size) {
		tam_str_t next = tam_str_cat_json(*out, text + offset);
		if (!next)
			return false;
		*out = next;
		offset += strlen(text + offset);
		if (offset < size && !append(out, "\\u0000"))
			return false;
		++offset;
	}
	return append(out, "\"");
}

static bool write_json(tam_str_t *out, const dock_json *node, enum dock_json_style style, unsigned depth)
{
	if (depth > TREE_DEPTH)
		return false;
	if (dock_json_is_type(node, DOCK_JSON_NULL))
		return append(out, "null");

	char number[64];
	switch (node->kind) {
	case DOCK_JSON_BOOL: return append(out, node->integer ? "true" : "false");
	case DOCK_JSON_STRING: return append_json_string(out, node->text, node->length);
	case DOCK_JSON_INT:
		if (node->text)
			return append(out, node->text);
		snprintf(number, sizeof number, "%" PRId64, node->integer);
		return append(out, number);
	case DOCK_JSON_DOUBLE:
		if (node->text)
			return append(out, node->text);
		if (!isfinite(node->real))
			return append(out, "null");
		snprintf(number, sizeof number, "%.17g", node->real);
		return append(out, number) &&
			(strpbrk(number, ".eE") || append(out, ".0"));
	default: break;
	}
	bool object = node->kind == DOCK_JSON_OBJECT;
	if (!append(out, object ? "{" : "["))
		return false;
	for (size_t i = 0; i < node->children.len; ++i) {
		struct member *child = tam_vec_at(&node->children, i);
		if (i && !append(out, ","))
			return false;
		if (style != DOCK_JSON_COMPACT) {
			if (!append(out, "\n"))
				return false;
			for (unsigned j = 0; j <= depth; ++j)
				if (!append(out, "  "))
					return false;
		}
		if (object && (!append_json_string(out, child->key, strlen(child->key)) ||
		    !append(out, style == DOCK_JSON_PRETTY_SPACED ? ": " : ":")))
			return false;
		if (!write_json(out, child->value, style, depth + 1))
			return false;
	}
	if (style != DOCK_JSON_COMPACT && node->children.len) {
		if (!append(out, "\n"))
			return false;
		for (unsigned j = 0; j < depth; ++j)
			if (!append(out, "  "))
				return false;
	}
	return append(out, object ? "}" : "]");
}

const char *dock_json_format(dock_json *node, enum dock_json_style style)
{
	if (!node)
		return "null";
	locale_t locale = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
	if (!locale)
		return NULL;
	locale_t previous = uselocale(locale);
	tam_str_t next = tam_str_new("");
	bool written = next && write_json(&next, node, style, 0);
	uselocale(previous);
	freelocale(locale);
	if (!written) {
		tam_str_free(next);
		return NULL;
	}
	tam_str_free(node->formatted);
	node->formatted = next;
	return next;
}

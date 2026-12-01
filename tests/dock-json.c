/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "dock-json.h"

#include <assert.h>
#include <math.h>
#include <string.h>

int main(void)
{
	const char document[] = "{\"first\":1,\"nested\":[null,\"a\\u0000b\"],\"first\":2}";
	dock_json *root = dock_json_parse_n(document, sizeof document - 1, 0);
	assert(root && dock_json_object_length(root) == 2);
	assert(dock_json_get_int(dock_json_object_get(root, "first")) == 2);
	dock_json *array = dock_json_object_get(root, "nested");
	assert(dock_json_array_length(array) == 2);
	assert(dock_json_is_type(dock_json_array_get_idx(array, 0), DOCK_JSON_NULL));
	dock_json *text = dock_json_array_get_idx(array, 1);
	assert(dock_json_get_string_len(text) == 3);
	assert(!memcmp(dock_json_get_string(text), "a\0b", 3));

	dock_json *copy = dock_json_clone(root);
	assert(copy && dock_json_equal(root, copy));
	const char *formatted = dock_json_format(copy, DOCK_JSON_COMPACT);
	assert(formatted && !strcmp(formatted, "{\"first\":2,\"nested\":[null,\"a\\u0000b\"]}"));
	assert(dock_json_object_add(copy, "last", dock_json_new_double(2.0)) == 0);
	dock_json_object_del(copy, "first");
	assert(!dock_json_object_get(copy, "first"));
	assert(dock_json_is_type(dock_json_object_get(copy, "last"), DOCK_JSON_DOUBLE));
	assert(dock_json_get_double(dock_json_object_get(copy, "last")) == 2.0);
	assert(dock_json_array_length(dock_json_object_get(copy, "nested")) == 2);
	dock_json_put(copy);
	dock_json_put(root);

	assert(!dock_json_parse_n(document, sizeof document - 1, 1));
	assert(!dock_json_parse("{} extra"));
	assert(!dock_json_parse("{\"key\\u0000suffix\":true}"));
	assert(!dock_json_parse("[\"\xff\"]"));
	assert(!dock_json_parse("[1,]"));

	dock_json *large = dock_json_parse("1e999");
	assert(large && isinf(dock_json_get_double(large)));
	assert(!strcmp(dock_json_format(large, DOCK_JSON_COMPACT), "1e999"));
	dock_json_put(large);
	return 0;
}

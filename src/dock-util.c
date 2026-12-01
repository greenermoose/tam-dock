/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "dock-util.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

double dock_json_num(json_object *obj, const char *key, double fallback)
{
	json_object *value = dock_json_member(obj, key);
	if (!json_object_is_type(value, json_type_double) &&
	    !json_object_is_type(value, json_type_int))
		return fallback;
	double n = json_object_get_double(value);
	return isfinite(n) ? n : fallback;
}

json_object *dock_json_parse_strict(const char *bytes, size_t len, enum json_type expected)
{
	if (!bytes || memchr(bytes, 0, len) || len >= (size_t)INT_MAX)
		return NULL;
	json_tokener *parser = json_tokener_new();
	if (!parser)
		return NULL;
	json_tokener_set_flags(parser, JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
	json_object *doc = json_tokener_parse_ex(parser, bytes, (int)len + 1);
	bool ok = json_tokener_get_error(parser) == json_tokener_success &&
		(expected == json_type_null || json_object_is_type(doc, expected));
	json_tokener_free(parser);
	if (!ok) {
		json_object_put(doc);
		return NULL;
	}
	return doc;
}

json_object *dock_json_read_file(const char *path, size_t limit,
	enum json_type expected, struct stat *stamp)
{
	if (!path || !*path)
		return NULL;
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return NULL;
	struct stat info;
	char *bytes = NULL;
	json_object *doc = NULL;
	if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size > (off_t)limit)
		goto out;
	if (stamp && dock_same_file(stamp, &info))
		goto out;
	bytes = g_malloc(limit + 1);
	size_t len = 0;
	while (len <= limit) {
		ssize_t n = read(fd, bytes + len, limit + 1 - len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			goto out;
		if (n == 0)
			break;
		len += (size_t)n;
	}
	if (len > limit)
		goto out;
	if (stamp) {
		struct stat after;
		if (fstat(fd, &after) != 0 || !dock_same_file(&info, &after))
			goto out;
		*stamp = info;
	}
	bytes[len] = 0;
	doc = dock_json_parse_strict(bytes, len, expected);
out:
	g_free(bytes);
	close(fd);
	return doc;
}

char **dock_closed_env(const char *const keys[])
{
	GPtrArray *env = g_ptr_array_new();
	g_ptr_array_add(env, g_strdup("/usr/bin/env"));
	g_ptr_array_add(env, g_strdup("-i"));
	g_ptr_array_add(env, g_strdup("PATH=/usr/bin:/bin"));
	for (size_t i = 0; keys && keys[i]; i++) {
		const char *value = g_getenv(keys[i]);
		if (value && *value)
			g_ptr_array_add(env, g_strdup_printf("%s=%s", keys[i], value));
	}
	g_ptr_array_add(env, NULL);
	return (char **)g_ptr_array_free(env, false);
}

char *dock_plugin_helper(const char *plugin_id, const char *rel_path)
{
	const char *root = g_getenv("TAMLINUX_PLUGINS_DIR");
	if (!root || !*root)
		root = "/usr/lib/tamlinux/current/share/tamlinux/plugins";
	if (!g_path_is_absolute(root))
		return NULL;
	char *path = g_build_filename(root, plugin_id, rel_path, NULL);
	if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
		g_free(path);
		return NULL;
	}
	return path;
}

void prog_keep(size_t count, size_t anchor, size_t keep, bool *kept)
{
	/* From the right: the status end outlives left pins, so a narrow
	 * bar keeps the anchor plus the last keep other controls. */
	size_t kept_others = 0;
	for (size_t i = count; i-- > 0;) {
		if (i == anchor) {
			kept[i] = true;
			continue;
		}
		kept[i] = kept_others < keep;
		kept_others += kept[i] ? 1 : 0;
	}
}

char *dock_tam_helper(const char *command)
{
	const char *bin = g_getenv("TAMLINUX_BIN");
	if (bin && *bin)
		return g_path_is_absolute(bin) ? g_build_filename(bin, command, NULL) : NULL;
	char *system = g_build_filename("/usr/bin/tamlinux", command, NULL);
	if (g_file_test(system, G_FILE_TEST_IS_EXECUTABLE))
		return system;
	g_free(system);
	char *local = g_build_filename(g_get_home_dir(), ".local", "bin", command, NULL);
	if (g_file_test(local, G_FILE_TEST_IS_EXECUTABLE))
		return local;
	g_free(local);
	return g_find_program_in_path(command);
}

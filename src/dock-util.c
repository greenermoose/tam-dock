/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "dock-util.h"
#include "dock-data.h"
#include <limits.h>

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

double dock_json_num(dock_json *obj, const char *key, double fallback)
{
	dock_json *value = dock_json_member(obj, key);
	if (!dock_json_is_type(value, DOCK_JSON_DOUBLE) &&
	    !dock_json_is_type(value, DOCK_JSON_INT))
		return fallback;
	double n = dock_json_get_double(value);
	return isfinite(n) ? n : fallback;
}

dock_json *dock_json_parse_strict(const char *bytes, size_t len, enum dock_json_kind expected)
{
	if (!bytes || memchr(bytes, 0, len) || len >= (size_t)INT_MAX)
		return NULL;
	dock_json *doc = dock_json_parse_n(bytes, len, 0);
	bool ok = doc && (expected == DOCK_JSON_NULL || dock_json_is_type(doc, expected));
	if (!ok) {
		dock_json_put(doc);
		return NULL;
	}
	return doc;
}

dock_json *dock_json_read_file(const char *path, size_t limit,
	enum dock_json_kind expected, struct stat *stamp)
{
	if (!path || !*path)
		return NULL;
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return NULL;
	struct stat info;
	char *bytes = NULL;
	dock_json *doc = NULL;
	if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size > (off_t)limit)
		goto out;
	if (stamp && dock_same_file(stamp, &info))
		goto out;
	if (limit == SIZE_MAX || !(bytes = malloc(limit + 1)))
		goto out;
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
	free(bytes);
	close(fd);
	return doc;
}

char **dock_closed_env(const char *const keys[])
{
	const char *const prefix[] = { "/usr/bin/env", "-i", "PATH=/usr/bin:/bin" };
	size_t count = 0;
	while (keys && keys[count])
		++count;
	char **env = calloc(count + TAM_ARRAY_LEN(prefix) + 1, sizeof *env);
	if (!env)
		return NULL;
	size_t used = 0;
	for (; used < TAM_ARRAY_LEN(prefix); ++used) {
		env[used] = strdup(prefix[used]);
		if (!env[used])
			goto fail;
	}
	for (size_t i = 0; i < count; ++i) {
		const char *value = getenv(keys[i]);
		if (value && *value) {
			env[used] = dock_format("%s=%s", keys[i], value);
			if (!env[used++])
				goto fail;
		}
	}
	return env;
fail:
	dock_strings_free(env);
	return NULL;
}

char *dock_plugin_helper(const char *plugin_id, const char *rel_path)
{
	const char *root = getenv("TAMLINUX_PLUGINS_DIR");
	if (!root || !*root)
		root = "/usr/lib/tamlinux/current/share/tamlinux/plugins";
	if (*root != '/')
		return NULL;
	char *path = dock_path(root, plugin_id, rel_path, NULL);
	struct stat info;
	if (!path || stat(path, &info) < 0 || !S_ISREG(info.st_mode)) {
		free(path);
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
	const char *bin = getenv("TAMLINUX_BIN");
	if (bin && *bin)
		return *bin == '/' ? tam_path_join(bin, command) : NULL;
	char *system = tam_path_join("/usr/bin/tamlinux", command);
	if (system && access(system, X_OK) == 0)
		return system;
	free(system);
	char *home = dock_home_dir();
	char *local = dock_path(home, ".local", "bin", command, NULL);
	free(home);
	if (local && access(local, X_OK) == 0)
		return local;
	free(local);
	return tam_which(command);
}

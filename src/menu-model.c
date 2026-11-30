/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include "menu-model.h"

#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { FILE_BYTES = 262144, MAX_ROWS = 2048, MAX_DEPTH = 32 };

struct source {
	char *path;
	struct stat stamp;
	bool seen, missing;
	json_object *rows;
};

struct menu_model {
	struct source defaults, extension;
	json_object *rows;
};

json_object *menu_member(json_object *object, const char *key)
{
	json_object *value = NULL;
	json_object_object_get_ex(object, key, &value);
	return value;
}

const char *menu_string(json_object *object, const char *key)
{
	json_object *value = menu_member(object, key);
	return json_object_is_type(value, json_type_string) ? json_object_get_string(value) : "";
}

static bool same_stamp(const struct stat *a, const struct stat *b)
{
	return a->st_dev == b->st_dev && a->st_ino == b->st_ino && a->st_size == b->st_size &&
		a->st_mtim.tv_sec == b->st_mtim.tv_sec && a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
		a->st_ctim.tv_sec == b->st_ctim.tv_sec && a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

/* Remove comments and trailing commas outside quoted strings before strict JSON parsing. */
static bool strip_jsonc(char *bytes)
{
	bool quoted = false;
	for (char *p = bytes; *p; p++) {
		if (quoted && *p == '\\' && p[1]) {
			p++;
		} else if (*p == '"') {
			quoted = !quoted;
		} else if (!quoted && p[0] == '/' && p[1] == '/') {
			while (*p && *p != '\n' && *p != '\r')
				*p++ = ' ';
			if (!*p)
				break;
		} else if (!quoted && p[0] == '/' && p[1] == '*') {
			char *end = strstr(p + 2, "*/");
			if (!end)
				return false;
			memset(p, ' ', (size_t)(end + 2 - p));
			p = end + 1;
		}
	}
	if (quoted)
		return false;
	char previous = 0;
	for (char *p = bytes; *p; p++) {
		if (quoted && *p == '\\' && p[1]) {
			p++;
			continue;
		}
		if (*p == '"')
			quoted = !quoted;
		if (!quoted && *p == ',' && previous && !strchr("{[,:", previous)) {
			const char *next = p + 1;
			while (g_ascii_isspace(*next))
				next++;
			if (*next == '}' || *next == ']')
				*p = ' ';
		}
		if (!g_ascii_isspace(*p))
			previous = *p;
	}
	return true;
}

static bool valid_id(const char *id)
{
	if (!*id || strlen(id) > 256)
		return false;
	const char *part = id;
	for (const char *p = id;; p++) {
		if (*p == '.' || !*p) {
			size_t n = (size_t)(p - part);
			if (!n || (n == 9 && !strncmp(part, "__proto__", n)) ||
			    (n == 11 && !strncmp(part, "constructor", n)) ||
			    (n == 9 && !strncmp(part, "prototype", n)))
				return false;
			if (!*p)
				return true;
			part = p + 1;
		} else if (!g_ascii_isalnum(*p) && *p != '-' && *p != '_') {
			return false;
		}
	}
}

static bool valid_string(json_object *value, size_t limit)
{
	return json_object_is_type(value, json_type_string) &&
		(size_t)json_object_get_string_len(value) <= limit &&
		strlen(json_object_get_string(value)) == (size_t)json_object_get_string_len(value);
}

static bool valid_row(const char *id, json_object *row)
{
	static const char *const fields[] = {
		"parent", "icon", "iconFont", "label", "title", "target", "description",
		"action", "provider", "when", "checked", NULL
	};
	if (!valid_id(id) || !json_object_is_type(row, json_type_object))
		return false;
	json_object_object_foreach(row, field, value) {
		if (strcmp(field, "aliases") == 0 && json_object_is_type(value, json_type_array)) {
			size_t count = json_object_array_length(value);
			if (count > 32)
				return false;
			for (size_t i = 0; i < count; i++)
				if (!valid_string(json_object_array_get_idx(value, i), 256))
					return false;
		} else if (strcmp(field, "aliases") == 0) {
			if (!valid_string(value, 256))
				return false;
		} else if (!g_strv_contains(fields, field) || !valid_string(value, 16384)) {
			return false;
		}
	}
	const char *parent = menu_string(row, "parent"), *target = menu_string(row, "target");
	return (!*parent || valid_id(parent)) && (!*target || valid_id(target)) &&
		(*target != 0) + (*menu_string(row, "action") != 0) +
		(*menu_string(row, "provider") != 0) <= 1;
}

static json_object *parse_rows(char *bytes, size_t len)
{
	if (memchr(bytes, 0, len) || !strip_jsonc(bytes))
		return NULL;
	struct json_tokener *parser = json_tokener_new_ex(MAX_DEPTH + 1);
	if (!parser)
		return NULL;
	json_tokener_set_flags(parser, JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
	json_object *doc = json_tokener_parse_ex(parser, bytes, (int)len + 1);
	bool valid = json_tokener_get_error(parser) == json_tokener_success;
	json_tokener_free(parser);
	json_object *rows;
	if (!json_object_object_get_ex(doc, "items", &rows))
		rows = doc;
	valid = valid && json_object_is_type(rows, json_type_object) &&
		json_object_object_length(rows) <= MAX_ROWS;
	if (valid) {
		json_object_object_foreach(rows, id, row) {
			if (!valid_row(id, row)) {
				valid = false;
				break;
			}
		}
	}
	if (valid)
		json_object_get(rows);
	json_object_put(doc);
	return valid ? rows : NULL;
}

static bool refresh_source(struct source *source)
{
	if (!source->path)
		return false;
	int fd = open(source->path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		bool missing = errno == ENOENT || errno == ENOTDIR;
		if (!source->seen && !source->missing && !missing)
			fprintf(stderr, "tam-dock: cannot read menu source %s\n", source->path);
		source->missing = true;
		return false;
	}
	struct stat stamp, after;
	if (fstat(fd, &stamp) != 0 ||
	    (source->seen && !source->missing && same_stamp(&stamp, &source->stamp))) {
		close(fd);
		return false;
	}
	source->seen = true;
	source->missing = false;
	source->stamp = stamp;
	g_autofree char *bytes = g_malloc(FILE_BYTES + 2);
	size_t len = 0;
	bool valid = S_ISREG(stamp.st_mode) && stamp.st_size <= FILE_BYTES;
	while (valid && len <= FILE_BYTES) {
		ssize_t n = read(fd, bytes + len, FILE_BYTES + 1 - len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			valid = n == 0;
			break;
		}
		len += (size_t)n;
	}
	valid = valid && len <= FILE_BYTES && fstat(fd, &after) == 0 && same_stamp(&stamp, &after);
	close(fd);
	bytes[len] = 0;
	json_object *rows = valid ? parse_rows(bytes, len) : NULL;
	if (!rows) {
		fprintf(stderr, "tam-dock: retaining last valid menu source after invalid read of %s\n",
			source->path);
		return false;
	}
	json_object_put(source->rows);
	source->rows = rows;
	return true;
}

static void copy_rows(json_object *dst, json_object *src, bool skip_quicklaunch)
{
	if (!src)
		return;
	json_object_object_foreach(src, id, row) {
		if (skip_quicklaunch && g_str_has_prefix(id, "quicklaunch."))
			continue;
		json_object *entry = menu_member(dst, id);
		if (!entry) {
			entry = json_object_new_object();
			json_object_object_add(dst, id, entry);
		}
		json_object_object_foreach(row, key, value) {
			json_object_object_add(entry, key, json_object_get(value));
		}
	}
}

static bool is_menu(json_object *row)
{
	return row && !*menu_string(row, "action") && !*menu_string(row, "target");
}

static bool valid_tree(json_object *rows)
{
	if (json_object_object_length(rows) > MAX_ROWS ||
	    !is_menu(menu_member(rows, "root")) || *menu_string(menu_member(rows, "root"), "provider"))
		return false;
	json_object_object_foreach(rows, id, row) {
		if (!valid_row(id, row))
			return false;
		if (strcmp(id, "root") == 0)
			continue;
		const char *target = menu_string(row, "target");
		if (!is_menu(menu_member(rows, menu_string(row, "parent"))) ||
		    (*target && !is_menu(menu_member(rows, target))))
			return false;
		for (int follow_links = 0; follow_links <= 1; follow_links++) {
			const char *node = id;
			for (int depth = 0; strcmp(node, "root") != 0; depth++) {
				json_object *entry = menu_member(rows, node);
				if (!entry || depth >= MAX_DEPTH)
					return false;
				const char *link = menu_string(entry, "target");
				node = follow_links && *link ? link : menu_string(entry, "parent");
			}
		}
	}
	return true;
}

struct menu_model *menu_model_new(const char *defaults, const char *extension)
{
	struct menu_model *model = g_new0(struct menu_model, 1);
	model->defaults.path = g_strdup(defaults);
	model->extension.path = g_strdup(extension);
	return model;
}

void menu_model_free(struct menu_model *model)
{
	if (!model)
		return;
	json_object_put(model->rows);
	json_object_put(model->defaults.rows);
	json_object_put(model->extension.rows);
	g_free(model->defaults.path);
	g_free(model->extension.path);
	g_free(model);
}

bool menu_model_refresh(struct menu_model *model)
{
	bool changed = refresh_source(&model->defaults);
	changed |= refresh_source(&model->extension);
	if (!changed || !model->defaults.rows)
		return false;
	json_object *next = json_object_new_object();
	copy_rows(next, model->defaults.rows, menu_member(model->extension.rows, "quicklaunch") != NULL);
	copy_rows(next, model->extension.rows, false);
	if (!menu_member(next, "root"))
		json_object_object_add(next, "root", json_object_new_object());
	json_object_object_foreach(next, id, row) {
		bool root = strcmp(id, "root") == 0;
		if (root || !menu_member(row, "parent")) {
			const char *dot = strrchr(id, '.');
			g_autofree char *parent = dot ? g_strndup(id, (size_t)(dot - id)) : NULL;
			json_object_object_add(row, "parent", json_object_new_string(root ? "" : parent ? parent : "root"));
		}
		if (!*menu_string(row, "label"))
			json_object_object_add(row, "label", json_object_new_string(root ? "Go" : id));
	}
	if (!valid_tree(next)) {
		fputs("tam-dock: retaining last valid merged menu after invalid edit\n", stderr);
		json_object_put(next);
		return false;
	}
	json_object_put(model->rows);
	model->rows = next;
	return true;
}

json_object *menu_model_rows(const struct menu_model *model)
{
	return model->rows;
}

static char *route_key(const char *value)
{
	char *key = g_utf8_casefold(value, -1);
	for (char *p = key; *p; p++)
		if (*p == '_')
			*p = '-';
	return key;
}

static bool alias_matches(json_object *aliases, const char *key)
{
	if (json_object_is_type(aliases, json_type_string)) {
		g_autofree char *alias = route_key(json_object_get_string(aliases));
		return *alias && strcmp(alias, key) == 0;
	}
	if (!json_object_is_type(aliases, json_type_array))
		return false;
	for (size_t i = 0; i < json_object_array_length(aliases); i++) {
		g_autofree char *alias = route_key(json_object_get_string(json_object_array_get_idx(aliases, i)));
		if (*alias && strcmp(alias, key) == 0)
			return true;
	}
	return false;
}

const char *menu_resolve(json_object *rows, const char *input)
{
	g_autofree char *key = route_key(input);
	if (!*key || !strcmp(key, "go") || !strcmp(key, "menu"))
		return "root";
	if (!rows) {
		if (!strcmp(key, "apps"))
			return "apps";
		if (!strcmp(key, "start"))
			return "start";
		if (!strcmp(key, "quicklaunch"))
			return "quicklaunch";
		return "root";
	}
	/* Resolve real IDs before aliases. Return keys owned by the catalog. */
	{
		const char *exact = menu_member(rows, input) ? input : key;
		json_object_object_foreach(rows, id, row) {
			(void)row;
			if (strcmp(id, exact) == 0)
				return id;
		}
	}
	json_object_object_foreach(rows, id, row) {
		if (alias_matches(menu_member(row, "aliases"), key))
			return id;
	}
	return "root";
}

bool menu_descendant(json_object *rows, const char *id, const char *parent)
{
	for (int depth = 0; depth < MAX_DEPTH; depth++) {
		id = menu_string(menu_member(rows, id), "parent");
		if (!*id)
			return false;
		if (strcmp(id, parent) == 0)
			return true;
	}
	return false;
}

static void append_search_token(GString *text, const char *value)
{
	g_string_append_c(text, ' ');
	for (const char *p = value; *p; p++)
		g_string_append_c(text, strchr("._-", *p) ? ' ' : *p);
}

bool menu_matches(json_object *row, const char *id, const char *label, const char *query)
{
	if (!*query)
		return true;
	GString *name = g_string_new(label);
	const char *leaf = strrchr(id, '.');
	append_search_token(name, leaf ? leaf + 1 : id);
	json_object *aliases = menu_member(row, "aliases");
	if (json_object_is_type(aliases, json_type_string))
		append_search_token(name, json_object_get_string(aliases));
	else if (json_object_is_type(aliases, json_type_array))
		for (size_t i = 0; i < json_object_array_length(aliases); i++)
			append_search_token(name, json_object_get_string(json_object_array_get_idx(aliases, i)));
	g_autofree char *joined = g_string_free(name, FALSE);
	g_autofree char *folded = g_utf8_casefold(joined, -1);
	g_autofree char *description = g_utf8_casefold(menu_string(row, "description"), -1);
	g_auto(GStrv) words = g_strsplit_set(description, " \t\n\r", -1);
	g_auto(GStrv) terms = g_strsplit_set(query, " \t\n\r", -1);
	for (size_t i = 0; terms[i]; i++)
		if (*terms[i] && !strstr(folded, terms[i]) &&
		    !g_strv_contains((const char *const *)words, terms[i]))
			return false;
	return true;
}

static bool visible(json_object *rows, json_object *guards, const char *id, int depth, GHashTable *seen)
{
	json_object *row = menu_member(rows, id);
	json_object *result = menu_member(guards, id);
	if (!row || (result && !json_object_get_boolean(result)))
		return false;
	if (*menu_string(row, "action") || *menu_string(row, "provider") || !strcmp(id, "start"))
		return true;
	if (depth >= MAX_DEPTH || !g_hash_table_add(seen, (void *)id))
		return false;
	const char *target = menu_string(row, "target");
	if (!*target)
		target = id;
	json_object_object_foreach(rows, child, item) {
		if (!strcmp(menu_string(item, "parent"), target) && visible(rows, guards, child, depth + 1, seen))
			return true;
	}
	return false;
}

bool menu_visible(json_object *rows, json_object *guards, const char *id)
{
	g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
	return rows && visible(rows, guards, id, 0, seen);
}

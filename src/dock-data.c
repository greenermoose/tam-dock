/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "dock-data.h"

#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

void dock_strings_free(char **list)
{
	if (!list)
		return;
	for (size_t i = 0; list[i]; ++i)
		free(list[i]);
	free(list);
}

void dock_cleanup_string_list(string_list *list)
{
	dock_strings_free(*list);
}

char *dock_format(const char *fmt, ...)
{
	char *text;
	va_list args;
	va_start(args, fmt);
	int result = vasprintf(&text, fmt, args);
	va_end(args);
	return result < 0 ? NULL : text;
}

char **dock_split(const char *str, const char *delimiters, int limit)
{
	dock_list *tokens = dock_list_new(free);
	if (!tokens)
		return NULL;
	for (const char *begin = str; *str && begin; ) {
		const char *end = limit == 1 ? NULL : strpbrk(begin, delimiters);
		char *token = end ? strndup(begin, (size_t)(end - begin)) : strdup(begin);
		if (!token || !dock_list_add(tokens, token))
			goto fail;
		if (limit > 1)
			--limit;
		begin = end ? end + 1 : NULL;
	}
	if (dock_list_add(tokens, NULL))
		return (char **)dock_list_take(tokens);
fail:
	dock_list_free(tokens);
	return NULL;
}

size_t dock_copy(char *out, const char *str, size_t cap)
{
	size_t len = strlen(str);
	if (cap) {
		size_t count = len < cap ? len : cap - 1;
		memcpy(out, str, count);
		out[count] = 0;
	}
	return len;
}

char *dock_chomp(char *text)
{
	size_t len = strlen(text);
	while (len && ascii_space(text[len - 1]))
		text[--len] = 0;
	return text;
}

char *dock_strip(char *text)
{
	const char *start = text;
	while (ascii_space(*start))
		++start;
	if (start != text)
		memmove(text, start, strlen(start) + 1);
	return dock_chomp(text);
}

char *dock_case_copy(const char *text, ssize_t len, bool upper)
{
	char *copy = len < 0 ? strdup(text) : strndup(text, (size_t)len);
	for (char *p = copy; p && *p; ++p)
		*p = (char)(upper ? ascii_upper(*p) : ascii_lower(*p));
	return copy;
}

int dock_strcmp(const char *a, const char *b)
{
	return a && b ? strcmp(a, b) : (a != NULL) - (b != NULL);
}

int dock_ascii_compare(const char *a, const char *b)
{
	while (*a && ascii_lower(*a) == ascii_lower(*b)) {
		++a;
		++b;
	}
	return ascii_lower(*a) - ascii_lower(*b);
}

bool dock_has_suffix(const char *str, const char *suffix)
{
	size_t len = strlen(str), tail = strlen(suffix);
	return len >= tail && !strcmp(str + len - tail, suffix);
}

int64_t dock_wall_us(void)
{
	struct timespec now;
	return clock_gettime(CLOCK_REALTIME, &now) == 0 ?
		(int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000 : 0;
}

char *dock_home_dir(void)
{
	const char *home = getenv("HOME");
	if (home && *home)
		return strdup(home);
	struct passwd *user = getpwuid(getuid());
	return user ? strdup(user->pw_dir) : NULL;
}

char *dock_path(const char *first, ...)
{
	if (!first)
		return NULL;
	char *path = strdup(first);
	va_list args;
	va_start(args, first);
	for (const char *part; path && (part = va_arg(args, const char *)); ) {
		char *joined = *part ? tam_path_join(path, part) : strdup(path);
		free(path);
		path = joined;
	}
	va_end(args);
	return path;
}

char *dock_basename(const char *path)
{
	size_t len = strlen(path);
	while (len > 1 && path[len - 1] == '/')
		--len;
	size_t start = len;
	while (start && path[start - 1] != '/')
		--start;
	return len == 1 && path[0] == '/' ? strdup("/") : strndup(path + start, len - start);
}

char *dock_read_link(const char *path)
{
	char buf[4096];
	ssize_t len = readlink(path, buf, sizeof buf);
	return len >= 0 && (size_t)len < sizeof buf ? strndup(buf, (size_t)len) : NULL;
}

const char *dock_dir_next(DIR *dir)
{
	struct dirent *entry;
	while ((entry = readdir(dir)))
		if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, ".."))
			return entry->d_name;
	return NULL;
}

dock_list *dock_list_new(void (*destroy)(void *))
{
	dock_list *list = calloc(1, sizeof *list);
	if (list)
		list->destroy = destroy;
	return list;
}

bool dock_list_add(dock_list *list, void *item)
{
	if (list->len == list->cap) {
		size_t cap = list->cap ? list->cap * 2 : 8;
		void **items = cap > list->cap ?
			tam_reallocarray(list->data, cap, sizeof *items) : NULL;
		if (!items) {
			if (list->destroy)
				list->destroy(item);
			return false;
		}
		list->data = items;
		list->cap = cap;
	}
	list->data[list->len++] = item;
	return true;
}

void dock_list_trim(dock_list *list, size_t len)
{
	if (len >= list->len)
		return;
	if (list->destroy)
		for (size_t i = len; i < list->len; ++i)
			list->destroy(list->data[i]);
	list->len = len;
}

void dock_list_remove_at(dock_list *list, size_t index)
{
	if (index >= list->len)
		return;
	if (list->destroy)
		list->destroy(list->data[index]);
	--list->len;
	memmove(list->data + index, list->data + index + 1,
		(list->len - index) * sizeof *list->data);
}

void dock_list_remove(dock_list *list, const void *item)
{
	for (size_t i = 0; i < list->len; ++i) {
		if (list->data[i] == item) {
			dock_list_remove_at(list, i);
			return;
		}
	}
}

void dock_list_sort(dock_list *list, int (*cmp)(const void *, const void *))
{
	if (list->len > 1)
		qsort(list->data, list->len, sizeof *list->data, cmp);
}

void dock_list_free(dock_list *list)
{
	if (!list)
		return;
	dock_list_trim(list, 0);
	free(list->data);
	free(list);
}

void **dock_list_take(dock_list *list)
{
	void **data = list->data;
	free(list);
	return data;
}

tam_vec_t *dock_vec_new(size_t elem_size)
{
	tam_vec_t *vec = malloc(sizeof *vec);
	tam_vec_init(vec, elem_size);
	return vec;
}

void dock_vec_free(tam_vec_t *vec)
{
	tam_vec_free(vec);
	free(vec);
}

dock_text *dock_text_new(const char *initial)
{
	dock_text *out = malloc(sizeof *out);
	if (out)
		out->text = tam_str_new(initial ? initial : "");
	return out;
}

void dock_text_append(dock_text *out, const char *text)
{
	if (!text)
		return;
	tam_str_t joined = tam_str_cat(out->text, text);
	if (joined)
		out->text = joined;
}

void dock_text_char(dock_text *out, char c)
{
	tam_str_t joined = tam_str_cat_len(out->text, &c, 1);
	if (joined)
		out->text = joined;
}

void dock_text_printf(dock_text *out, const char *fmt, ...)
{
	char *text;
	va_list args;
	va_start(args, fmt);
	int result = vasprintf(&text, fmt, args);
	va_end(args);
	if (result >= 0) {
		dock_text_append(out, text);
		free(text);
	}
}

void dock_text_assign(dock_text *out, const char *text)
{
	tam_str_clear(out->text);
	dock_text_append(out, text);
}

char *dock_text_take(dock_text *out)
{
	char *text = strdup(out->text ? out->text : "");
	dock_text_free(out);
	return text;
}

void dock_text_free(dock_text *out)
{
	if (out) {
		tam_str_free(out->text);
		free(out);
	}
}

dock_table *dock_table_new(bool owns_values)
{
	dock_table *table = calloc(1, sizeof *table);
	if (table) {
		table->owns_values = owns_values;
		table->map = tam_map_new(0);
	}
	return table;
}

void dock_table_free(dock_table *table)
{
	if (!table)
		return;
	if (table->owns_values) {
		void *value;
		tam_map_iter_t it = TAM_MAP_ITER_INIT;
		while (tam_map_next(table->map, &it, NULL, &value))
			free(value);
	}
	tam_map_free(table->map);
	free(table);
}

bool dock_table_has(dock_table *table, const char *key)
{
	return table && tam_map_get_cstr(table->map, key, NULL);
}

void *dock_table_get(dock_table *table, const char *key)
{
	void *value = NULL;
	if (table)
		tam_map_get_cstr(table->map, key, &value);
	return value;
}

void dock_table_put(dock_table *table, const char *key, void *value)
{
	if (!table)
		return;
	void *old = NULL;
	int result = tam_map_put_cstr(table->map, key, value, &old);
	if (table->owns_values)
		free(result < 0 ? value : old);
}

/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef DOCK_DATA_H
#define DOCK_DATA_H

#include <dirent.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <tam.h>

#define DOCK_VEC_AT(vec, Type, index) (((Type *)(vec)->data)[index])

/* Owned local data. Dock builds already support GCC/Clang scope cleanup. */
#define DOCK_OWNED(type) __attribute__((cleanup(dock_cleanup_##type))) type
#define DOCK_CLEAR(address, destroy) do { destroy(*(address)); *(address) = NULL; } while (0)
static inline void dock_cleanup_char(char **text) { free(*text); }
static inline char *dock_take_string(char **text)
{
	char *value = *text;
	*text = NULL;
	return value;
}

typedef char **string_list;
void dock_cleanup_string_list(string_list *list);
void dock_strings_free(char **list);
char **dock_split(const char *str, const char *delimiters, int limit);
char *dock_format(const char *fmt, ...) TAM_PRINTF(1, 2);
size_t dock_copy(char *out, const char *str, size_t cap);
char *dock_strip(char *text);
char *dock_chomp(char *text);
char *dock_case_copy(const char *text, ssize_t len, bool upper);
int dock_strcmp(const char *a, const char *b);
int dock_ascii_compare(const char *a, const char *b);
bool dock_has_suffix(const char *str, const char *suffix);
int64_t dock_wall_us(void);
char *dock_home_dir(void);
char *dock_path(const char *first, ...);
char *dock_basename(const char *path);
char *dock_read_link(const char *path);
const char *dock_dir_next(DIR *dir);
static inline void dock_cleanup_DIR(DIR **dir) { if (*dir) closedir(*dir); }

static inline bool ascii_space(unsigned char c)
{
	return c == ' ' || (c >= '\t' && c <= '\r');
}
static inline bool ascii_digit(unsigned char c) { return c >= '0' && c <= '9'; }
static inline int ascii_lower(unsigned char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
static inline int ascii_upper(unsigned char c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
static inline bool ascii_alpha(unsigned char c) { return ascii_lower(c) >= 'a' && ascii_lower(c) <= 'z'; }
static inline bool ascii_hex(unsigned char c) { return ascii_digit(c) || (ascii_lower(c) >= 'a' && ascii_lower(c) <= 'f'); }
static inline bool dock_has_prefix(const char *str, const char *prefix) { return !strncmp(str, prefix, strlen(prefix)); }
static inline char *dock_duplicate(const char *text) { return text ? strdup(text) : NULL; }

typedef struct dock_list {
	void **data;
	size_t len, cap;
	void (*destroy)(void *);
} dock_list;

dock_list *dock_list_new(void (*destroy)(void *));
bool dock_list_add(dock_list *list, void *item);
void dock_list_trim(dock_list *list, size_t len);
void dock_list_remove_at(dock_list *list, size_t index);
void dock_list_remove(dock_list *list, const void *item);
void dock_list_sort(dock_list *list, int (*cmp)(const void *, const void *));
void dock_list_free(dock_list *list);
void **dock_list_take(dock_list *list);
static inline void dock_cleanup_dock_list(dock_list **list) { dock_list_free(*list); }

tam_vec_t *dock_vec_new(size_t elem_size);
void dock_vec_free(tam_vec_t *vec);
static inline void dock_cleanup_tam_vec_t(tam_vec_t **vec) { dock_vec_free(*vec); }

typedef struct dock_text { tam_str_t text; } dock_text;
dock_text *dock_text_new(const char *initial);
void dock_text_append(dock_text *out, const char *text);
void dock_text_char(dock_text *out, char c);
void dock_text_printf(dock_text *out, const char *fmt, ...) TAM_PRINTF(2, 3);
void dock_text_assign(dock_text *out, const char *text);
char *dock_text_take(dock_text *out);
void dock_text_free(dock_text *out);
static inline size_t dock_text_len(dock_text *out) { return tam_str_len(out->text); }

typedef struct dock_table { tam_map_t *map; bool owns_values; } dock_table;
dock_table *dock_table_new(bool owns_values);
void dock_table_free(dock_table *table);
bool dock_table_has(dock_table *table, const char *key);
void *dock_table_get(dock_table *table, const char *key);
void dock_table_put(dock_table *table, const char *key, void *value);
static inline void dock_cleanup_dock_table(dock_table **table) { dock_table_free(*table); }

#endif

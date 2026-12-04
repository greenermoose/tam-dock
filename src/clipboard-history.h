/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef CLIPBOARD_HISTORY_H
#define CLIPBOARD_HISTORY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum clipboard_kind {
	CLIPBOARD_TEXT = 0,
	CLIPBOARD_IMAGE,
};

struct clipboard_entry {
	enum clipboard_kind kind;
	char *text;        /* CLIPBOARD_TEXT: UTF-8 payload */
	char *path;        /* CLIPBOARD_IMAGE: path under state_dir/images */
	char *mime;        /* CLIPBOARD_IMAGE: e.g. image/png */
	char *captured_at; /* CLIPBOARD_IMAGE: e.g. "Friday 15:42" */
};

struct clipboard_store;

/* Pure-C store API (also used directly by unit tests). */
struct clipboard_store *clipboard_store_new(const char *state_dir, size_t max_entries);
void clipboard_store_free(struct clipboard_store *store);
bool clipboard_store_load(struct clipboard_store *store);
bool clipboard_store_save(struct clipboard_store *store);
size_t clipboard_store_count(const struct clipboard_store *store);
const struct clipboard_entry *clipboard_store_get(const struct clipboard_store *store, size_t index);
bool clipboard_store_add_text(struct clipboard_store *store, const char *text);
bool clipboard_store_add_image_bytes(struct clipboard_store *store, const char *mime,
	const uint8_t *bytes, size_t len, const char *captured_at);
bool clipboard_store_remove(struct clipboard_store *store, size_t index);
void clipboard_store_clear(struct clipboard_store *store);

/* Formatting and search helpers. Caller frees returned strings with g_free(). */
char *clipboard_entry_preview(const struct clipboard_entry *entry);
char *clipboard_entry_full_text(const struct clipboard_entry *entry);
bool clipboard_entry_matches(const struct clipboard_entry *entry, const char *folded_query);
bool clipboard_entry_is_file_list(const struct clipboard_entry *entry);
char *clipboard_entry_first_url(const struct clipboard_entry *entry);

/* Session singleton + Wayland ext-data-control-v1 watcher. */
void clipboard_history_start(void (*on_change)(void));
void clipboard_history_stop(void);
struct clipboard_store *clipboard_history_store(void);
bool clipboard_history_copy_entry(size_t index);
bool clipboard_history_open_entry(size_t index);

#endif

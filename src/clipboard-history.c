/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "clipboard-history.h"
#include "dock-json.h"
#include "dock-util.h"

#include <atom/atom.h>
#include <glib.h>
#include <tam.h>

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-data-control-v1-client.h"

#define CLIPBOARD_SENSITIVE_MIME "x-kde-passwordManagerHint"
#define CLIPBOARD_UTF8_MIME "text/plain;charset=utf-8"

enum {
	CLIPBOARD_MAX_ENTRIES = 300,
	CLIPBOARD_TEXT_LIMIT = 1024 * 1024,
	CLIPBOARD_IMAGE_LIMIT = 16 * 1024 * 1024,
	CLIPBOARD_READ_TIMEOUT_MS = 2000,
	CLIPBOARD_PREVIEW_MAX = 180,
};

struct clipboard_store {
	char *state_dir;
	char *image_dir;
	char *history_path;
	size_t max_entries;
	GPtrArray *entries; /* struct clipboard_entry * */
};

static const char *const IMAGE_MIMES[] = {
	"image/png",
	"image/jpeg",
	"image/webp",
	"image/gif",
	"image/bmp",
	"image/tiff",
};

static void entry_free(void *data)
{
	struct clipboard_entry *entry = data;
	if (!entry)
		return;
	g_free(entry->text);
	g_free(entry->path);
	g_free(entry->mime);
	g_free(entry->captured_at);
	g_free(entry);
}

static bool text_has_non_ws(const char *s)
{
	if (!s)
		return false;
	for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
		if (!isspace(*p))
			return true;
	}
	return false;
}

static bool entries_equal(const struct clipboard_entry *a, const struct clipboard_entry *b)
{
	if (!a || !b || a->kind != b->kind)
		return false;
	if (a->kind == CLIPBOARD_IMAGE)
		return g_strcmp0(a->path, b->path) == 0;
	return g_strcmp0(a->text, b->text) == 0;
}

static bool image_path_referenced(const struct clipboard_store *store, const char *path)
{
	if (!store || !path || !*path)
		return false;
	for (guint i = 0; i < store->entries->len; i++) {
		const struct clipboard_entry *e = g_ptr_array_index(store->entries, i);
		if (e->kind == CLIPBOARD_IMAGE && g_strcmp0(e->path, path) == 0)
			return true;
	}
	return false;
}

static void maybe_unlink_image(const struct clipboard_store *store, const char *path)
{
	if (!store || !path || !*path || !store->image_dir)
		return;
	if (!g_str_has_prefix(path, store->image_dir))
		return;
	if (!image_path_referenced(store, path))
		unlink(path);
}

static bool ensure_store_dirs(const struct clipboard_store *store)
{
	if (!store || !store->state_dir || !store->image_dir)
		return false;
	if (g_mkdir_with_parents(store->state_dir, 0700) != 0)
		return false;
	chmod(store->state_dir, 0700);
	if (g_mkdir_with_parents(store->image_dir, 0700) != 0)
		return false;
	return true;
}

struct clipboard_store *clipboard_store_new(const char *state_dir, size_t max_entries)
{
	struct clipboard_store *store = g_new0(struct clipboard_store, 1);
	if (state_dir && *state_dir) {
		store->state_dir = g_strdup(state_dir);
	} else {
		const char *xdg = g_getenv("XDG_STATE_HOME");
		if (xdg && *xdg)
			store->state_dir = g_build_filename(xdg, "tamlinux", "clipboard", NULL);
		else
			store->state_dir = g_build_filename(g_get_home_dir(), ".local", "state",
				"tamlinux", "clipboard", NULL);
	}
	store->image_dir = g_build_filename(store->state_dir, "images", NULL);
	store->history_path = g_build_filename(store->state_dir, "history.json", NULL);
	store->max_entries = max_entries ? max_entries : CLIPBOARD_MAX_ENTRIES;
	store->entries = g_ptr_array_new_with_free_func(entry_free);
	return store;
}

void clipboard_store_free(struct clipboard_store *store)
{
	if (!store)
		return;
	g_ptr_array_unref(store->entries);
	g_free(store->state_dir);
	g_free(store->image_dir);
	g_free(store->history_path);
	g_free(store);
}

static struct clipboard_entry *parse_entry_json(dock_json *item)
{
	if (dock_json_is_type(item, DOCK_JSON_STRING)) {
		const char *s = dock_json_get_string(item);
		if (!text_has_non_ws(s))
			return NULL;
		struct clipboard_entry *e = g_new0(struct clipboard_entry, 1);
		e->kind = CLIPBOARD_TEXT;
		e->text = g_strdup(s);
		return e;
	}
	if (!dock_json_is_type(item, DOCK_JSON_OBJECT))
		return NULL;
	const char *type = dock_json_str(item, "type", NULL);
	if (!type)
		type = dock_json_str(item, "kind", NULL);
	if (g_strcmp0(type, "text") == 0) {
		const char *text = dock_json_str(item, "text", NULL);
		if (!text_has_non_ws(text))
			return NULL;
		struct clipboard_entry *e = g_new0(struct clipboard_entry, 1);
		e->kind = CLIPBOARD_TEXT;
		e->text = g_strdup(text);
		return e;
	}
	if (g_strcmp0(type, "image") == 0) {
		const char *path = dock_json_str(item, "path", NULL);
		if (!path || !*path)
			return NULL;
		struct clipboard_entry *e = g_new0(struct clipboard_entry, 1);
		e->kind = CLIPBOARD_IMAGE;
		e->path = g_strdup(path);
		e->mime = g_strdup(dock_json_str(item, "mime", "image/png"));
		const char *at = dock_json_str(item, "capturedAt", NULL);
		if (at && *at)
			e->captured_at = g_strdup(at);
		return e;
	}
	return NULL;
}

bool clipboard_store_load(struct clipboard_store *store)
{
	if (!store || !store->history_path)
		return false;
	g_ptr_array_set_size(store->entries, 0);
	dock_json *doc = dock_json_from_file(store->history_path);
	if (!doc)
		return false;
	if (!dock_json_is_type(doc, DOCK_JSON_ARRAY)) {
		dock_json_put(doc);
		return false;
	}
	size_t n = dock_json_array_length(doc);
	for (size_t i = 0; i < n && store->entries->len < store->max_entries; i++) {
		struct clipboard_entry *e = parse_entry_json(dock_json_array_get_idx(doc, i));
		if (!e)
			continue;
		bool dup = false;
		for (guint j = 0; j < store->entries->len; j++) {
			if (entries_equal(g_ptr_array_index(store->entries, j), e)) {
				dup = true;
				break;
			}
		}
		if (dup)
			entry_free(e);
		else
			g_ptr_array_add(store->entries, e);
	}
	dock_json_put(doc);
	return true;
}

bool clipboard_store_save(struct clipboard_store *store)
{
	if (!store || !ensure_store_dirs(store))
		return false;
	dock_json *arr = dock_json_new_array();
	if (!arr)
		return false;
	for (guint i = 0; i < store->entries->len; i++) {
		const struct clipboard_entry *e = g_ptr_array_index(store->entries, i);
		dock_json *obj = dock_json_new_object();
		if (!obj)
			continue;
		if (e->kind == CLIPBOARD_IMAGE) {
			dock_json_object_add(obj, "type", dock_json_new_string("image"));
			dock_json_object_add(obj, "mime", dock_json_new_string(e->mime ? e->mime : "image/png"));
			dock_json_object_add(obj, "path", dock_json_new_string(e->path ? e->path : ""));
			if (e->captured_at && *e->captured_at)
				dock_json_object_add(obj, "capturedAt", dock_json_new_string(e->captured_at));
		} else {
			dock_json_object_add(obj, "type", dock_json_new_string("text"));
			dock_json_object_add(obj, "text", dock_json_new_string(e->text ? e->text : ""));
		}
		dock_json_array_add(arr, obj);
	}
	const char *json = dock_json_format(arr, DOCK_JSON_COMPACT);
	bool ok = false;
	if (json) {
		g_autofree char *tmpl = g_build_filename(store->state_dir, "history.json.XXXXXX", NULL);
		int fd = mkostemp(tmpl, O_CLOEXEC);
		if (fd >= 0) {
			fchmod(fd, 0600);
			size_t len = strlen(json);
			if (tam_write_all(fd, json, len) == 0 && tam_write_all(fd, "\n", 1) == 0 &&
			    close(fd) == 0 && rename(tmpl, store->history_path) == 0) {
				ok = true;
			} else {
				close(fd);
				unlink(tmpl);
			}
		}
	}
	dock_json_put(arr);
	return ok;
}

size_t clipboard_store_count(const struct clipboard_store *store)
{
	return store ? store->entries->len : 0;
}

const struct clipboard_entry *clipboard_store_get(const struct clipboard_store *store, size_t index)
{
	if (!store || index >= store->entries->len)
		return NULL;
	return g_ptr_array_index(store->entries, index);
}

static bool store_prepend(struct clipboard_store *store, struct clipboard_entry *entry)
{
	if (!store || !entry) {
		entry_free(entry);
		return false;
	}
	if (store->entries->len > 0 && entries_equal(g_ptr_array_index(store->entries, 0), entry)) {
		entry_free(entry);
		return false;
	}
	for (guint i = 0; i < store->entries->len; i++) {
		if (entries_equal(g_ptr_array_index(store->entries, i), entry)) {
			g_ptr_array_remove_index(store->entries, i);
			break;
		}
	}
	g_ptr_array_insert(store->entries, 0, entry);
	while (store->entries->len > store->max_entries) {
		guint last = store->entries->len - 1;
		const struct clipboard_entry *evicted = g_ptr_array_index(store->entries, last);
		g_autofree char *evicted_path = (evicted->kind == CLIPBOARD_IMAGE && evicted->path)
			? g_strdup(evicted->path) : NULL;
		g_ptr_array_remove_index(store->entries, last);
		if (evicted_path)
			maybe_unlink_image(store, evicted_path);
	}
	return true;
}

bool clipboard_store_add_text(struct clipboard_store *store, const char *text)
{
	if (!store || !text_has_non_ws(text))
		return false;
	struct clipboard_entry *e = g_new0(struct clipboard_entry, 1);
	e->kind = CLIPBOARD_TEXT;
	e->text = g_strdup(text);
	return store_prepend(store, e);
}

static const char *mime_extension(const char *mime)
{
	if (!mime || !g_str_has_prefix(mime, "image/"))
		return "bin";
	const char *sub = mime + 6;
	if (strcmp(sub, "jpeg") == 0)
		return "jpg";
	if (strcmp(sub, "png") == 0 || strcmp(sub, "webp") == 0 ||
	    strcmp(sub, "gif") == 0 || strcmp(sub, "bmp") == 0 ||
	    strcmp(sub, "tiff") == 0)
		return sub;
	return "img";
}

static char *format_captured_at(void)
{
	time_t now = time(NULL);
	struct tm tm_now;
	if (!localtime_r(&now, &tm_now))
		return g_strdup("");
	char buf[64];
	if (strftime(buf, sizeof(buf), "%A %H:%M", &tm_now) == 0)
		return g_strdup("");
	return g_strdup(buf);
}

bool clipboard_store_add_image_bytes(struct clipboard_store *store, const char *mime,
	const uint8_t *bytes, size_t len, const char *captured_at)
{
	if (!store || !mime || !bytes || len == 0 || !ensure_store_dirs(store))
		return false;
	g_autofree char *hash = g_compute_checksum_for_data(G_CHECKSUM_SHA256, bytes, (gssize)len);
	if (!hash)
		return false;
	const char *ext = mime_extension(mime);
	g_autofree char *filename = g_strdup_printf("%s.%s", hash, ext);
	g_autofree char *path = g_build_filename(store->image_dir, filename, NULL);
	if (access(path, F_OK) != 0) {
		g_autofree char *tmpl = g_build_filename(store->image_dir, "clipboard.XXXXXX", NULL);
		int fd = mkostemp(tmpl, O_CLOEXEC);
		if (fd < 0)
			return false;
		fchmod(fd, 0600);
		if (tam_write_all(fd, bytes, len) != 0 || close(fd) != 0) {
			close(fd);
			unlink(tmpl);
			return false;
		}
		if (rename(tmpl, path) != 0) {
			unlink(tmpl);
			if (access(path, F_OK) != 0)
				return false;
		}
	}
	struct clipboard_entry *e = g_new0(struct clipboard_entry, 1);
	e->kind = CLIPBOARD_IMAGE;
	e->path = g_steal_pointer(&path);
	e->mime = g_strdup(mime);
	e->captured_at = (captured_at && *captured_at) ? g_strdup(captured_at) : format_captured_at();
	return store_prepend(store, e);
}

bool clipboard_store_remove(struct clipboard_store *store, size_t index)
{
	if (!store || index >= store->entries->len)
		return false;
	const struct clipboard_entry *e = g_ptr_array_index(store->entries, index);
	g_autofree char *path = (e->kind == CLIPBOARD_IMAGE && e->path) ? g_strdup(e->path) : NULL;
	g_ptr_array_remove_index(store->entries, (guint)index);
	if (path)
		maybe_unlink_image(store, path);
	return true;
}

void clipboard_store_clear(struct clipboard_store *store)
{
	if (!store)
		return;
	GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
	for (guint i = 0; i < store->entries->len; i++) {
		const struct clipboard_entry *e = g_ptr_array_index(store->entries, i);
		if (e->kind == CLIPBOARD_IMAGE && e->path)
			g_ptr_array_add(paths, g_strdup(e->path));
	}
	g_ptr_array_set_size(store->entries, 0);
	for (guint i = 0; i < paths->len; i++)
		maybe_unlink_image(store, g_ptr_array_index(paths, i));
	g_ptr_array_unref(paths);
}

/* ---------- formatting & search ---------- */

static char *decode_file_uri(const char *line)
{
	if (!line)
		return NULL;
	while (*line && isspace((unsigned char)*line))
		line++;
	if (!g_str_has_prefix(line, "file://"))
		return NULL;
	const char *rest = line + 7;
	if (g_str_has_prefix(rest, "localhost/"))
		rest += 9;
	if (*rest != '/')
		return NULL;
	size_t len = strlen(rest);
	while (len > 0 && isspace((unsigned char)rest[len - 1]))
		len--;
	g_autofree char *trimmed = g_strndup(rest, len);
	char *decoded = g_uri_unescape_string(trimmed, NULL);
	return decoded ? decoded : g_steal_pointer(&trimmed);
}

static GPtrArray *extract_file_paths(const struct clipboard_entry *entry)
{
	GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
	if (!entry || entry->kind != CLIPBOARD_TEXT || !entry->text)
		return paths;
	g_auto(GStrv) lines = g_strsplit(entry->text, "\n", -1);
	for (int i = 0; lines && lines[i]; i++) {
		char *p = decode_file_uri(lines[i]);
		if (p)
			g_ptr_array_add(paths, p);
	}
	return paths;
}

bool clipboard_entry_is_file_list(const struct clipboard_entry *entry)
{
	GPtrArray *paths = extract_file_paths(entry);
	bool res = paths->len > 0;
	g_ptr_array_unref(paths);
	return res;
}

char *clipboard_entry_preview(const struct clipboard_entry *entry)
{
	if (!entry)
		return g_strdup("");
	if (entry->kind == CLIPBOARD_IMAGE) {
		const char *label = (g_strcmp0(entry->mime, "image/png") == 0) ? "Screenshot" : "Image";
		if (entry->captured_at && *entry->captured_at)
			return g_strdup_printf("%s from %s", label, entry->captured_at);
		return g_strdup(label);
	}
	GPtrArray *paths = extract_file_paths(entry);
	if (paths->len > 0) {
		char *res = (paths->len == 1)
			? g_path_get_basename(g_ptr_array_index(paths, 0))
			: g_strdup_printf("%u files", paths->len);
		g_ptr_array_unref(paths);
		return res;
	}
	g_ptr_array_unref(paths);

	GString *out = g_string_sized_new(64);
	bool in_ws = true;
	const char *p = entry->text ? entry->text : "";
	while (*p && out->len < CLIPBOARD_PREVIEW_MAX) {
		unsigned char c = (unsigned char)*p;
		if (isspace(c)) {
			if (!in_ws && out->len > 0) {
				g_string_append_c(out, ' ');
				in_ws = true;
			}
			p++;
			continue;
		}
		in_ws = false;
		const char *next = g_utf8_next_char(p);
		size_t step = (size_t)(next - p);
		if (out->len + step > CLIPBOARD_PREVIEW_MAX)
			break;
		g_string_append_len(out, p, (gssize)step);
		p = next;
	}
	while (out->len > 0 && out->str[out->len - 1] == ' ')
		g_string_truncate(out, out->len - 1);
	return g_string_free(out, FALSE);
}

char *clipboard_entry_full_text(const struct clipboard_entry *entry)
{
	if (!entry)
		return g_strdup("");
	if (entry->kind == CLIPBOARD_IMAGE)
		return clipboard_entry_preview(entry);
	GPtrArray *paths = extract_file_paths(entry);
	if (paths->len > 0) {
		GString *s = g_string_new(NULL);
		for (guint i = 0; i < paths->len; i++) {
			if (i > 0)
				g_string_append_c(s, '\n');
			g_string_append(s, g_ptr_array_index(paths, i));
		}
		g_ptr_array_unref(paths);
		return g_string_free(s, FALSE);
	}
	g_ptr_array_unref(paths);
	return g_strdup(entry->text ? entry->text : "");
}

bool clipboard_entry_matches(const struct clipboard_entry *entry, const char *folded_query)
{
	if (!entry)
		return false;
	if (!folded_query || !*folded_query)
		return true;
	if (entry->kind == CLIPBOARD_IMAGE) {
		g_autofree char *hay = g_strdup_printf("image screenshot %s %s",
			entry->mime ? entry->mime : "",
			entry->captured_at ? entry->captured_at : "");
		g_autofree char *folded = g_utf8_casefold(hay, -1);
		return strstr(folded, folded_query) != NULL;
	}
	g_autofree char *preview = clipboard_entry_preview(entry);
	g_autofree char *folded_preview = g_utf8_casefold(preview, -1);
	if (strstr(folded_preview, folded_query) != NULL)
		return true;
	if (entry->text) {
		/* Limit search scan to first 8 KiB for snappy live filtering. */
		size_t len = strlen(entry->text);
		if (len > 8192)
			len = 8192;
		g_autofree char *folded = g_utf8_casefold(entry->text, (gssize)len);
		return strstr(folded, folded_query) != NULL;
	}
	return false;
}

char *clipboard_entry_first_url(const struct clipboard_entry *entry)
{
	if (!entry || entry->kind != CLIPBOARD_TEXT || !entry->text)
		return NULL;
	const char *p = strstr(entry->text, "https://");
	if (!p)
		p = strstr(entry->text, "http://");
	if (p) {
		const char *end = p;
		while (*end && !isspace((unsigned char)*end) &&
		       *end != '"' && *end != '\'' && *end != '<' && *end != '>')
			end++;
		if (end > p + 8)
			return g_strndup(p, (gsize)(end - p));
	}
	/* Bare domain like example.com/path */
	g_autofree char *trimmed = g_strstrip(g_strdup(entry->text));
	if (*trimmed && !strpbrk(trimmed, " \t\r\n\"'<>") && strchr(trimmed, '.')) {
		const char *slash = strchr(trimmed, '/');
		size_t host_len = slash ? (size_t)(slash - trimmed) : strlen(trimmed);
		const char *dot = memrchr(trimmed, '.', host_len);
		if (dot && dot > trimmed && host_len - (size_t)(dot - trimmed) >= 3) {
			bool valid = true;
			for (size_t i = 0; i < host_len; i++) {
				unsigned char c = (unsigned char)trimmed[i];
				if (!(isalnum(c) || c == '.' || c == '-')) {
					valid = false;
					break;
				}
			}
			if (valid)
				return g_strconcat("https://", trimmed, NULL);
		}
	}
	return NULL;
}

/* ---------- Wayland ext-data-control-v1 watcher ---------- */

struct clip_offer {
	struct ext_data_control_offer_v1 *proxy;
	GPtrArray *types; /* char * */
};

struct clip_transfer {
	int fd;
	int timer_id;
	bool is_image;
	char *mime;
	GByteArray *buf;
	size_t limit;
};

static struct clipboard_store *global_store;
static void (*change_callback)(void);
static struct wl_display *clip_dpy;
static struct wl_registry *clip_registry;
static struct wl_seat *clip_seat;
static struct ext_data_control_manager_v1 *clip_manager;
static struct ext_data_control_device_v1 *clip_device;
static struct clip_offer *clip_selected;
static struct clip_transfer *active_transfer;
static int clip_wl_fd = -1;
static bool watcher_ready;

static void transfer_cancel(void)
{
	if (!active_transfer)
		return;
	if (active_transfer->timer_id)
		atom_loop_timer_cancel(atom_main_loop(), active_transfer->timer_id);
	if (active_transfer->fd >= 0) {
		atom_loop_unwatch(atom_main_loop(), active_transfer->fd);
		close(active_transfer->fd);
	}
	g_byte_array_unref(active_transfer->buf);
	g_free(active_transfer->mime);
	g_free(active_transfer);
	active_transfer = NULL;
}

static char *decode_clipboard_text(const uint8_t *data, size_t len)
{
	if (!data || len == 0)
		return NULL;
	const char *charset = NULL;
	if (len >= 2 && ((data[0] == 0xFF && data[1] == 0xFE) ||
	                 (data[0] == 0xFE && data[1] == 0xFF))) {
		charset = "UTF-16";
	}
	if (charset) {
		gsize out_len = 0;
		char *utf8 = g_convert((const char *)data, (gssize)len, "UTF-8", charset,
			NULL, &out_len, NULL);
		if (utf8)
			return utf8;
	}
	/* Strip trailing NULs if any, then ensure valid UTF-8. */
	while (len > 0 && data[len - 1] == '\0')
		len--;
	if (len == 0)
		return NULL;
	return g_utf8_make_valid((const char *)data, (gssize)len);
}

static void transfer_finish(void)
{
	struct clip_transfer *t = active_transfer;
	if (!t)
		return;
	bool changed = false;
	if (global_store && t->buf->len > 0) {
		if (t->is_image) {
			changed = clipboard_store_add_image_bytes(global_store, t->mime,
				t->buf->data, t->buf->len, NULL);
		} else {
			g_autofree char *text = decode_clipboard_text(t->buf->data, t->buf->len);
			if (text)
				changed = clipboard_store_add_text(global_store, text);
		}
		if (changed) {
			clipboard_store_save(global_store);
			if (change_callback)
				change_callback();
		}
	}
	transfer_cancel();
}

static bool transfer_timeout(void *data)
{
	(void)data;
	if (active_transfer)
		active_transfer->timer_id = 0;
	transfer_cancel();
	return false;
}

static void transfer_read(int fd, unsigned events, void *data)
{
	(void)events;
	(void)data;
	if (!active_transfer || active_transfer->fd != fd)
		return;
	uint8_t chunk[8192];
	for (;;) {
		ssize_t n = read(fd, chunk, sizeof(chunk));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK)
				return;
			transfer_cancel();
			return;
		}
		if (n == 0) {
			transfer_finish();
			return;
		}
		if (active_transfer->buf->len + (size_t)n > active_transfer->limit) {
			transfer_cancel();
			return;
		}
		g_byte_array_append(active_transfer->buf, chunk, (guint)n);
	}
}

static void clip_offer_destroy(struct clip_offer *offer)
{
	if (!offer)
		return;
	if (offer->proxy)
		ext_data_control_offer_v1_destroy(offer->proxy);
	g_ptr_array_unref(offer->types);
	g_free(offer);
}

static bool offer_has_type(const struct clip_offer *offer, const char *type)
{
	if (!offer || !type)
		return false;
	for (guint i = 0; i < offer->types->len; i++) {
		if (strcmp(g_ptr_array_index(offer->types, i), type) == 0)
			return true;
	}
	return false;
}

static const char *offer_pick_mime(const struct clip_offer *offer, bool *is_image)
{
	*is_image = false;
	if (!offer || offer_has_type(offer, CLIPBOARD_SENSITIVE_MIME))
		return NULL;
	for (size_t i = 0; i < G_N_ELEMENTS(IMAGE_MIMES); i++) {
		if (offer_has_type(offer, IMAGE_MIMES[i])) {
			*is_image = true;
			return IMAGE_MIMES[i];
		}
	}
	static const char *const TEXT_PREFS[] = {
		CLIPBOARD_UTF8_MIME,
		"UTF8_STRING",
		"text/plain",
		"text/uri-list",
		"STRING",
	};
	for (size_t i = 0; i < G_N_ELEMENTS(TEXT_PREFS); i++) {
		if (offer_has_type(offer, TEXT_PREFS[i]))
			return TEXT_PREFS[i];
	}
	for (guint i = 0; i < offer->types->len; i++) {
		const char *t = g_ptr_array_index(offer->types, i);
		if (g_str_has_prefix(t, "text/"))
			return t;
	}
	return NULL;
}

static void on_offer_type(void *data, struct ext_data_control_offer_v1 *proxy, const char *type)
{
	(void)proxy;
	struct clip_offer *offer = data;
	if (type && *type)
		g_ptr_array_add(offer->types, g_strdup(type));
}

static const struct ext_data_control_offer_v1_listener clip_offer_listener = {
	.offer = on_offer_type,
};

static void on_data_offer(void *data, struct ext_data_control_device_v1 *device,
	struct ext_data_control_offer_v1 *proxy)
{
	(void)data;
	(void)device;
	struct clip_offer *offer = g_new0(struct clip_offer, 1);
	offer->proxy = proxy;
	offer->types = g_ptr_array_new_with_free_func(g_free);
	ext_data_control_offer_v1_add_listener(proxy, &clip_offer_listener, offer);
}

static void on_selection(void *data, struct ext_data_control_device_v1 *device,
	struct ext_data_control_offer_v1 *proxy)
{
	(void)data;
	(void)device;
	struct clip_offer *offer = proxy ? ext_data_control_offer_v1_get_user_data(proxy) : NULL;
	if (proxy && !offer)
		ext_data_control_offer_v1_destroy(proxy);
	transfer_cancel();
	clip_offer_destroy(clip_selected);
	clip_selected = offer;
	if (!offer || !watcher_ready)
		return;

	bool is_image = false;
	const char *mime = offer_pick_mime(offer, &is_image);
	if (!mime)
		return;

	int fds[2];
	if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) != 0)
		return;
	ext_data_control_offer_v1_receive(offer->proxy, mime, fds[1]);
	wl_display_flush(clip_dpy);
	close(fds[1]);

	struct clip_transfer *t = g_new0(struct clip_transfer, 1);
	t->fd = fds[0];
	t->is_image = is_image;
	t->mime = g_strdup(mime);
	t->buf = g_byte_array_new();
	t->limit = is_image ? CLIPBOARD_IMAGE_LIMIT : CLIPBOARD_TEXT_LIMIT;
	t->timer_id = atom_loop_timer(atom_main_loop(), CLIPBOARD_READ_TIMEOUT_MS,
		transfer_timeout, NULL);
	if (atom_loop_watch(atom_main_loop(), t->fd, ATOM_FD_READ, transfer_read, NULL) != 0) {
		active_transfer = t;
		transfer_cancel();
		return;
	}
	active_transfer = t;
}

static void on_primary_selection(void *data, struct ext_data_control_device_v1 *device,
	struct ext_data_control_offer_v1 *proxy)
{
	(void)data;
	(void)device;
	if (!proxy)
		return;
	struct clip_offer *offer = ext_data_control_offer_v1_get_user_data(proxy);
	if (offer)
		clip_offer_destroy(offer);
	else
		ext_data_control_offer_v1_destroy(proxy);
}

static void on_device_finished(void *data, struct ext_data_control_device_v1 *device)
{
	(void)data;
	(void)device;
	transfer_cancel();
	clip_offer_destroy(clip_selected);
	clip_selected = NULL;
}

static const struct ext_data_control_device_v1_listener clip_device_listener = {
	.data_offer = on_data_offer,
	.selection = on_selection,
	.primary_selection = on_primary_selection,
	.finished = on_device_finished,
};

static void on_registry_global(void *data, struct wl_registry *registry, uint32_t name,
	const char *interface, uint32_t version)
{
	(void)data;
	(void)version;
	if (strcmp(interface, wl_seat_interface.name) == 0 && !clip_seat) {
		clip_seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
	} else if (strcmp(interface, ext_data_control_manager_v1_interface.name) == 0 && !clip_manager) {
		clip_manager = wl_registry_bind(registry, name,
			&ext_data_control_manager_v1_interface, 1);
	}
}

static void on_registry_remove(void *data, struct wl_registry *registry, uint32_t name)
{
	(void)data;
	(void)registry;
	(void)name;
}

static const struct wl_registry_listener clip_registry_listener = {
	.global = on_registry_global,
	.global_remove = on_registry_remove,
};

static void disconnect_watcher(void)
{
	transfer_cancel();
	clip_offer_destroy(clip_selected);
	clip_selected = NULL;
	if (clip_wl_fd >= 0) {
		atom_loop_unwatch(atom_main_loop(), clip_wl_fd);
		clip_wl_fd = -1;
	}
	if (clip_device) {
		ext_data_control_device_v1_destroy(clip_device);
		clip_device = NULL;
	}
	if (clip_manager) {
		ext_data_control_manager_v1_destroy(clip_manager);
		clip_manager = NULL;
	}
	if (clip_seat) {
		wl_seat_destroy(clip_seat);
		clip_seat = NULL;
	}
	if (clip_registry) {
		wl_registry_destroy(clip_registry);
		clip_registry = NULL;
	}
	if (clip_dpy) {
		wl_display_disconnect(clip_dpy);
		clip_dpy = NULL;
	}
	watcher_ready = false;
}

static void on_wl_readable(int fd, unsigned events, void *data)
{
	(void)fd;
	(void)events;
	(void)data;
	if (!clip_dpy)
		return;
	if (wl_display_prepare_read(clip_dpy) == 0) {
		if (wl_display_read_events(clip_dpy) < 0) {
			disconnect_watcher();
			return;
		}
	}
	if (wl_display_dispatch_pending(clip_dpy) < 0) {
		disconnect_watcher();
		return;
	}
	wl_display_flush(clip_dpy);
}

void clipboard_history_start(void (*on_change)(void))
{
	change_callback = on_change;
	if (!global_store) {
		global_store = clipboard_store_new(NULL, CLIPBOARD_MAX_ENTRIES);
		clipboard_store_load(global_store);
	}
	if (clip_dpy)
		return;
	clip_dpy = wl_display_connect(NULL);
	if (!clip_dpy)
		return;
	clip_registry = wl_display_get_registry(clip_dpy);
	if (!clip_registry) {
		disconnect_watcher();
		return;
	}
	wl_registry_add_listener(clip_registry, &clip_registry_listener, NULL);
	if (wl_display_roundtrip(clip_dpy) < 0 || !clip_seat || !clip_manager) {
		disconnect_watcher();
		return;
	}
	clip_device = ext_data_control_manager_v1_get_data_device(clip_manager, clip_seat);
	if (!clip_device) {
		disconnect_watcher();
		return;
	}
	ext_data_control_device_v1_add_listener(clip_device, &clip_device_listener, NULL);
	/* Consume any initial selection offer before enabling live capture, then enable. */
	if (wl_display_roundtrip(clip_dpy) < 0) {
		disconnect_watcher();
		return;
	}
	watcher_ready = true;
	clip_wl_fd = wl_display_get_fd(clip_dpy);
	if (atom_loop_watch(atom_main_loop(), clip_wl_fd, ATOM_FD_READ, on_wl_readable, NULL) != 0) {
		clip_wl_fd = -1;
		disconnect_watcher();
	}
}

void clipboard_history_stop(void)
{
	disconnect_watcher();
	g_clear_pointer(&global_store, clipboard_store_free);
	change_callback = NULL;
}

struct clipboard_store *clipboard_history_store(void)
{
	if (!global_store) {
		global_store = clipboard_store_new(NULL, CLIPBOARD_MAX_ENTRIES);
		clipboard_store_load(global_store);
	}
	return global_store;
}

/* ---------- copy & open actions ---------- */

static bool run_tam_copy_fd(int stdin_fd, const char *mime)
{
	g_autofree char *helper = dock_tam_helper("tam-copy");
	const char *bin = helper ? helper : "tam-copy";
	pid_t pid = fork();
	if (pid < 0)
		return false;
	if (pid == 0) {
		if (dup2(stdin_fd, STDIN_FILENO) < 0)
			_exit(127);
		int devnull = open("/dev/null", O_WRONLY);
		if (devnull >= 0) {
			dup2(devnull, STDOUT_FILENO);
			dup2(devnull, STDERR_FILENO);
			close(devnull);
		}
		if (stdin_fd > STDERR_FILENO)
			close(stdin_fd);
		if (mime && *mime)
			execlp(bin, bin, "--type", mime, (char *)NULL);
		else
			execlp(bin, bin, (char *)NULL);
		_exit(127);
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool clipboard_history_copy_entry(size_t index)
{
	const struct clipboard_entry *e = clipboard_store_get(clipboard_history_store(), index);
	if (!e)
		return false;
	if (e->kind == CLIPBOARD_IMAGE) {
		if (!e->path)
			return false;
		int fd = open(e->path, O_RDONLY | O_CLOEXEC);
		if (fd < 0)
			return false;
		bool ok = run_tam_copy_fd(fd, e->mime ? e->mime : "image/png");
		close(fd);
		return ok;
	}
	if (!e->text)
		return false;
	int fd = memfd_create("tam-clip-copy", MFD_CLOEXEC);
	if (fd < 0)
		return false;
	bool ok = false;
	if (tam_write_all(fd, e->text, strlen(e->text)) == 0 && lseek(fd, 0, SEEK_SET) == 0)
		ok = run_tam_copy_fd(fd, CLIPBOARD_UTF8_MIME);
	close(fd);
	return ok;
}

static bool spawn_detached(char *const argv[])
{
	return g_spawn_async(NULL, (char **)argv, NULL,
		G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
		NULL, NULL, NULL, NULL);
}

bool clipboard_history_open_entry(size_t index)
{
	struct clipboard_store *store = clipboard_history_store();
	const struct clipboard_entry *e = clipboard_store_get(store, index);
	if (!e)
		return false;
	if (e->kind == CLIPBOARD_IMAGE) {
		if (!e->path || access(e->path, R_OK) != 0)
			return false;
		g_autofree char *edit = dock_tam_helper("tam-capture-edit");
		char *argv[] = { edit ? edit : (char *)"tam-capture-edit", e->path, NULL };
		return spawn_detached(argv);
	}
	g_autofree char *url = clipboard_entry_first_url(e);
	if (url) {
		char *argv[] = { (char *)"xdg-open", url, NULL };
		return spawn_detached(argv);
	}
	if (!ensure_store_dirs(store))
		return false;
	g_autofree char *open_dir = g_build_filename(store->state_dir, "open", NULL);
	if (g_mkdir_with_parents(open_dir, 0700) != 0)
		return false;
	g_autofree char *tmpl = g_build_filename(open_dir, "clipboard.XXXXXX.txt", NULL);
	int fd = mkostemps(tmpl, 4, O_CLOEXEC);
	if (fd < 0)
		return false;
	fchmod(fd, 0600);
	bool wrote = e->text && tam_write_all(fd, e->text, strlen(e->text)) == 0;
	close(fd);
	if (!wrote) {
		unlink(tmpl);
		return false;
	}
	const char *editor = g_getenv("VISUAL");
	if (!editor || !*editor)
		editor = g_getenv("EDITOR");
	if (!editor || !*editor)
		editor = "micro";
	g_autofree char *tui = dock_tam_helper("tam-launch-tui");
	g_autofree char *cmd = g_strdup_printf("%s %s", editor, tmpl);
	char *argv[] = { tui ? tui : (char *)"tam-launch-tui", (char *)editor, tmpl, NULL };
	(void)cmd;
	return spawn_detached(argv);
}

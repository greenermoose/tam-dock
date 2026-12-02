/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "tray-widget.h"
#include "dock-util.h"
#include "dock-data.h"
#include <sys/param.h>

#include "dock-bus.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <tam.h>
#include <unistd.h>

#define TRAY_VERSION "0.3.8"
#define ICON_PX 22
#define SLOT_PX 28
#define PANEL_POLL_MS 2000
#define DBUS_TIMEOUT_MS 2000
#define ITEM_LIMIT 64
#define PIXMAP_LIMIT (512 * 512)

#define WATCHER_BUS "org.kde.StatusNotifierWatcher"
#define WATCHER_PATH "/StatusNotifierWatcher"
#define WATCHER_IFACE "org.kde.StatusNotifierWatcher"
#define ITEM_IFACE "org.kde.StatusNotifierItem"
#define PROPS_IFACE "org.freedesktop.DBus.Properties"
#define MENU_IFACE "com.canonical.dbusmenu"
#define DEFAULT_ITEM_PATH "/StatusNotifierItem"

struct tray_icon {
	uint32_t *px; /* ICON_PX x ICON_PX, host order 0xAARRGGBB, not premultiplied */
};

struct tray_item {
	char *owner;
	tam_dbus_id_t owner_watch, signal, request;
	char *service;
	char *path;
	char *id;
	char *title;
	char *status; /* Active, Passive or NeedsAttention */
	char *category;
	bool item_is_menu;
	char *menu_path;
	struct tray_icon icon;
	struct tray_icon overlay;
	struct tray_icon attention;
	bool has_icon;
};

struct tray_menu {
	int id;
	char *label;
	bool separator;
	bool enabled;
	bool visible;
	char *toggle; /* checkmark, radio or empty */
	int toggle_state;
	dock_list *children; /* struct tray_menu* */
};

struct menu_view {
	struct tray_menu *root;
	dock_list *stack; /* struct tray_menu*, submenu drill-down */
	char *service;
	char *path;
	char *title; /* item title, to hide the duplicated root row */
};

struct tray_panel_view {
	atom_widget *root;
	atom_widget *content;
	void (*close_cb)(void);
};

static void (*changed_cb)(void);
static bool enabled;
static bool offline;
static char *tooltip;
static dock_list *items; /* struct tray_item* */
static dock_list *pinned; /* char*, settings order */
static dock_list *hidden; /* char* */
static bool dropbox_in_layout;
static struct menu_view *open_menu_view;
static struct tray_panel_view *open_panel;
static struct dock_bus tray_bus;
static char *watcher_owner;
static tam_dbus_id_t watcher_signal, watcher_request, host_request, host_object;
static tam_dbus_id_t menu_request;
static struct tray_item *menu_item;
static char host_name[80];
static int panel_timer;

static void render_panel(void);
static void clear_menu(void);
static void publish(void);

/* ---------- pure helpers (unit-tested) ---------- */

static bool str_has(const char *haystack, const char *needle)
{
	if (!haystack || !needle || !*needle)
		return false;
	DOCK_OWNED(char) *hay = dock_case_copy(haystack, -1, false);
	DOCK_OWNED(char) *ndl = dock_case_copy(needle, -1, false);
	return strstr(hay, ndl) != NULL;
}

/* Mirrors TrayModel.js itemNamed: match on id or title. */
static bool item_named(const char *id, const char *title, const char *name)
{
	return str_has(id, name) || str_has(title, name);
}

static bool entry_has_id(dock_json *entry, const char *id)
{
	if (!dock_json_is_type(entry, DOCK_JSON_OBJECT) || !id)
		return false;
	const char *eid = dock_json_str(entry, "id", "");
	return eid[0] && !strcmp(eid, id);
}

/* Mirrors TrayModel.js layoutHasWidget over the layout document. */
static bool layout_has_widget(dock_json *layout, const char *id)
{
	dock_json *sections = dock_json_member(layout, "layout");
	if (!dock_json_is_type(sections, DOCK_JSON_OBJECT))
		return false;
	static const char *const names[] = {"left", "center", "right", NULL};
	for (size_t s = 0; names[s]; s++) {
		dock_json *list = dock_json_member(sections, names[s]);
		if (!dock_json_is_type(list, DOCK_JSON_ARRAY))
			continue;
		size_t n = dock_json_array_length(list);
		for (size_t i = 0; i < n; i++) {
			dock_json *entry = dock_json_array_get_idx(list, i);
			if (dock_json_is_type(entry, DOCK_JSON_STRING)) {
				const char *str = dock_json_get_string(entry);
				if (str && !strcmp(str, id))
					return true;
			} else if (entry_has_id(entry, id)) {
				return true;
			}
		}
	}
	return false;
}

/* Mirrors TrayModel.js ownedByShell: LocalSend's tray surface is all it
 * has, and Dropbox duplicates the owned widget when laid out. */
static bool owned_by_shell(const struct tray_item *item, bool has_dropbox)
{
	if (item_named(item->id, item->title, "localsend"))
		return true;
	if (has_dropbox && item_named(item->id, item->title, "dropbox"))
		return true;
	return false;
}

static bool is_passive(const struct tray_item *item)
{
	return !item->status || !strcmp(item->status, "Passive");
}

static bool list_has(dock_list *list, const char *id)
{
	if (!id || !list)
		return false;
	for (size_t i = 0; i < list->len; i++) {
		if (!strcmp((list)->data[i], id))
			return true;
	}
	return false;
}

/* Bucket indices into items, mirroring Tray.qml bucket(): tray order,
 * skipping passive and shell-owned entries. */
static tam_vec_t *bucket(bool want_pinned, bool want_all)
{
	tam_vec_t *out = dock_vec_new(sizeof(size_t));
	if (!items)
		return out;
	for (size_t i = 0; i < items->len; i++) {
		struct tray_item *item = (items)->data[i];
		if (is_passive(item) || owned_by_shell(item, dropbox_in_layout))
			continue;
		if (want_all) {
			tam_vec_push(out, &i);
			continue;
		}
		/* Hidden items never show: not pinned, not in the drawer. */
		if (list_has(hidden, item->id))
			continue;
		if (list_has(pinned, item->id) == want_pinned)
			tam_vec_push(out, &i);
	}
	return out;
}

static void free_icon(struct tray_icon *icon)
{
	free(icon->px);
	icon->px = NULL;
}

static void free_item(struct tray_item *item)
{
	if (!item)
		return;
	if (menu_item == item) {
		tam_dbus_cancel(tray_bus.bus, menu_request);
		menu_request = 0;
		menu_item = NULL;
	}
	tam_dbus_cancel(tray_bus.bus, item->owner_watch);
	tam_dbus_cancel(tray_bus.bus, item->signal);
	tam_dbus_cancel(tray_bus.bus, item->request);
	free(item->owner);
	free(item->service);
	free(item->path);
	free(item->id);
	free(item->title);
	free(item->status);
	free(item->category);
	free(item->menu_path);
	free_icon(&item->icon);
	free_icon(&item->overlay);
	free_icon(&item->attention);
	free(item);
}

static void free_item_data(void *data)
{
	free_item(data);
}

static void free_menu(struct tray_menu *menu);

static void free_menu_data(void *data)
{
	free_menu(data);
}

static void free_menu(struct tray_menu *menu)
{
	if (!menu)
		return;
	free(menu->label);
	free(menu->toggle);
	if (menu->children)
		dock_list_free(menu->children);
	free(menu);
}

/* Decode one StatusNotifier a(iiay) pixmap list. Each entry is width,
 * height and ARGB32 bytes in network order. Picks the largest entry that
 * fits PIXMAP_LIMIT and scales it to ICON_PX. Returns false when no
 * usable entry exists. */
static bool decode_pixmap(DBusMessageIter *list, struct tray_icon *out)
{
	DBusMessageIter iter, entry;
	if (!dock_bus_child(list, DBUS_TYPE_ARRAY, &iter))
		return false;
	uint32_t best[ICON_PX * ICON_PX];
	bool have = false;
	int64_t best_area = 0;
	unsigned count = 0;
	for (; count++ < 32 && dock_bus_child(&iter, DBUS_TYPE_STRUCT, &entry);
	     dbus_message_iter_next(&iter)) {
		int32_t w, h;
		if (dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_INT32)
			continue;
		dbus_message_iter_get_basic(&entry, &w);
		if (!dbus_message_iter_next(&entry) ||
		    dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_INT32)
			continue;
		dbus_message_iter_get_basic(&entry, &h);
		if (!dbus_message_iter_next(&entry) ||
		    dbus_message_iter_get_arg_type(&entry) != DBUS_TYPE_ARRAY ||
		    dbus_message_iter_get_element_type(&entry) != DBUS_TYPE_BYTE)
			continue;
		DBusMessageIter bytes;
		dbus_message_iter_recurse(&entry, &bytes);
		if (dbus_message_iter_get_arg_type(&bytes) != DBUS_TYPE_BYTE)
			continue;
		int nbytes = 0;
		const uint8_t *raw = NULL;
		dbus_message_iter_get_fixed_array(&bytes, &raw, &nbytes);
		if (w > 0 && h > 0 && (int64_t)w * h <= PIXMAP_LIMIT && raw &&
		    (int64_t)nbytes == (int64_t)w * h * 4) {
			int64_t area = (int64_t)w * h;
			bool better = !have || (area <= 64 * 64 && area > best_area) ||
				(best_area > 64 * 64 && area < best_area);
			if (better) {
				/* Box-average downscale, nearest on upscale. */
				for (int y = 0; y < ICON_PX; y++) {
					for (int x = 0; x < ICON_PX; x++) {
						int64_t r = 0, g = 0, b = 0, a = 0, n = 0;
						int x0 = x * w / ICON_PX, x1 = (x + 1) * w / ICON_PX;
						int y0 = y * h / ICON_PX, y1 = (y + 1) * h / ICON_PX;
						if (x1 <= x0)
							x1 = x0 + 1;
						if (y1 <= y0)
							y1 = y0 + 1;
						if (x0 < 0)
							x0 = 0;
						if (y0 < 0)
							y0 = 0;
						if (x1 > w)
							x1 = w;
						if (y1 > h)
							y1 = h;
						for (int sy = y0; sy < y1; sy++) {
							for (int sx = x0; sx < x1; sx++) {
								size_t o = ((size_t)sy * w + sx) * 4;
								uint32_t v = ((uint32_t)raw[o] << 24) |
									((uint32_t)raw[o + 1] << 16) |
									((uint32_t)raw[o + 2] << 8) |
									(uint32_t)raw[o + 3];
								a += (v >> 24) & 0xff;
								r += (v >> 16) & 0xff;
								g += (v >> 8) & 0xff;
								b += v & 0xff;
								n++;
							}
						}
						if (n > 0) {
							best[y * ICON_PX + x] =
								((uint32_t)(a / n) << 24) |
								((uint32_t)(r / n) << 16) |
								((uint32_t)(g / n) << 8) |
								(uint32_t)(b / n);
						} else {
							best[y * ICON_PX + x] = 0;
						}
					}
				}
				have = true;
				best_area = area;
			}
		}
	}
	if (!have)
		return false;
	out->px = malloc(sizeof best);
	if (out->px)
		memcpy(out->px, best, sizeof best);
	return out->px != NULL;
}

/* Procedural placeholder icon: a rounded-square shade derived from the
 * id hash, used when an item ships no pixmap (IconName-only items). */
static void placeholder_icon(const char *id, struct tray_icon *out)
{
	uint32_t hash = 5381;
	for (const unsigned char *c = (const unsigned char *)(id ? id : "?"); *c; ++c)
		hash = hash * 33 + (int8_t)*c;
	uint8_t base[3] = {
		(uint8_t)(90 + hash % 120),
		(uint8_t)(90 + (hash >> 8) % 120),
		(uint8_t)(90 + (hash >> 16) % 120),
	};
	out->px = tam_reallocarray(NULL, ICON_PX * ICON_PX, sizeof(uint32_t));
	if (!out->px)
		return;
	for (int y = 0; y < ICON_PX; y++) {
		for (int x = 0; x < ICON_PX; x++) {
			int dx = MIN(x, ICON_PX - 1 - x);
			int dy = MIN(y, ICON_PX - 1 - y);
			int edge = MIN(dx, dy);
			uint8_t shade = edge > 2 ? 255 : (uint8_t)(150 + 35 * edge);
			out->px[y * ICON_PX + x] = (0xffu << 24) |
				((uint32_t)(base[0] * shade / 255) << 16) |
				((uint32_t)(base[1] * shade / 255) << 8) |
				(uint32_t)(base[2] * shade / 255);
		}
	}
}

/* ---------- publish ---------- */

static const char *item_name(const struct tray_item *item)
{
	if (item->title && *item->title)
		return item->title;
	if (item->id && *item->id)
		return item->id;
	return item->service ? item->service : "?";
}

static char *build_tooltip(void)
{
	dock_text *tip = dock_text_new(NULL);
	DOCK_OWNED(tam_vec_t) *all = bucket(false, true);
	for (size_t i = 0; i < all->len; i++) {
		struct tray_item *item = items->data[DOCK_VEC_AT(all, size_t, i)];
		dock_text_printf(tip, "%s%s\n", item_name(item),
			!strcmp(item->status ? item->status : "", "NeedsAttention") ?
			" !" : "");
	}
	if (all->len == 0)
		dock_text_append(tip, "No tray items\n");
	dock_text_printf(tip, "\ntamlinux.tray v%s", TRAY_VERSION);
	return dock_text_take(tip);
}

static void publish(void)
{
	free(tooltip);
	tooltip = build_tooltip();
	if (changed_cb)
		changed_cb();
}

/* ---------- settings ---------- */

static void parse_settings(dock_json *settings)
{
	dock_list_trim(pinned, 0);
	dock_list_trim(hidden, 0);
	if (!dock_json_is_type(settings, DOCK_JSON_OBJECT))
		return;
	dock_json *list = dock_json_member(settings, "pinned");
	if (dock_json_is_type(list, DOCK_JSON_ARRAY)) {
		size_t n = dock_json_array_length(list);
		for (size_t i = 0; i < n; i++) {
			dock_json *row = dock_json_array_get_idx(list, i);
			if (!dock_json_is_type(row, DOCK_JSON_STRING))
				continue;
			const char *str = dock_json_get_string(row);
			if (str && *str)
				dock_list_add(pinned, dock_duplicate(str));
		}
	}
	list = dock_json_member(settings, "hidden");
	if (dock_json_is_type(list, DOCK_JSON_ARRAY)) {
		size_t n = dock_json_array_length(list);
		for (size_t i = 0; i < n; i++) {
			dock_json *row = dock_json_array_get_idx(list, i);
			if (!dock_json_is_type(row, DOCK_JSON_STRING))
				continue;
			const char *str = dock_json_get_string(row);
			if (str && *str)
				dock_list_add(hidden, dock_duplicate(str));
		}
	}
}

static void clear_items(void)
{
	if (items)
		dock_list_trim(items, 0);
}

static struct tray_item *find_item(const char *service, const char *path)
{
	if (!items)
		return NULL;
	for (size_t i = 0; i < items->len; i++) {
		struct tray_item *item = (items)->data[i];
		if (!strcmp(item->service, service) && !strcmp(item->path, path))
			return item;
	}
	return NULL;
}

/* ---------- D-Bus host ---------- */

static void split_service_path(const char *registered, char **service,
	char **path)
{
	const char *slash = strchr(registered, '/');
	if (slash) {
		*service = strndup(registered, (size_t)(slash - registered));
		*path = dock_duplicate(slash);
	} else {
		*service = dock_duplicate(registered);
		*path = dock_duplicate(DEFAULT_ITEM_PATH);
	}
}

static char *property_string(DBusMessageIter dict, const char *key)
{
	DBusMessageIter value;
	const char *text = dock_bus_dict(dict, key, &value) ? dock_bus_string(&value) : NULL;
	return text ? strdup(text) : NULL;
}

static void use_pixmaps(struct tray_item *item, DBusMessageIter props)
{
	free_icon(&item->icon);
	free_icon(&item->overlay);
	free_icon(&item->attention);
	DBusMessageIter list;
	if (dock_bus_dict(props, "IconPixmap", &list))
		decode_pixmap(&list, &item->icon);
	if (dock_bus_dict(props, "OverlayIconPixmap", &list))
		decode_pixmap(&list, &item->overlay);
	if (dock_bus_dict(props, "AttentionIconPixmap", &list))
		decode_pixmap(&list, &item->attention);
	if (!item->icon.px)
		placeholder_icon(item->id, &item->icon);
	item->has_icon = item->icon.px != NULL;
}

static void item_reply(enum tam_dbus_status status, DBusMessage *reply, void *data)
{
	struct tray_item *item = data;
	item->request = 0;
	DBusMessageIter args, props;
	if (status != TAM_DBUS_OK || !dbus_message_iter_init(reply, &args) ||
	    !dock_bus_child(&args, DBUS_TYPE_ARRAY, &props))
		return;
	free(item->id);
	free(item->title);
	free(item->status);
	free(item->category);
	char *previous_menu = item->menu_path;
	item->id = property_string(props, "Id");
	if (!item->id || !*item->id) {
		free(item->id);
		item->id = strdup(item->service);
	}
	item->title = property_string(props, "Title");
	item->status = property_string(props, "Status");
	if (!item->status)
		item->status = strdup("Active");
	item->category = property_string(props, "Category");
	item->item_is_menu = dock_bus_property(props, "ItemIsMenu", false);
	item->menu_path = property_string(props, "Menu");
	if (item->menu_path && !dbus_validate_path(item->menu_path, NULL))
		DOCK_CLEAR(&item->menu_path, free);
	if (menu_item == item && dock_strcmp(previous_menu, item->menu_path))
		clear_menu();
	free(previous_menu);
	use_pixmaps(item, props);
	publish();
	if (open_panel)
		render_panel();
}

static void refresh_item(struct tray_item *item)
{
	if (!tray_bus.bus || !item->owner)
		return;
	tam_dbus_cancel(tray_bus.bus, item->request);
	item->request = dock_bus_send(tray_bus.bus,
		dock_bus_get(item->owner, item->path, ITEM_IFACE, NULL),
		item->owner, "a{sv}", DBUS_TIMEOUT_MS, item_reply, item);
}

static void on_item_signal(DBusMessage *message, void *data)
{
	const char *signal = dbus_message_get_member(message);
	if (signal && !strncmp(signal, "New", 3))
		refresh_item(data);
}

static void on_item_owner(const char *owner, void *data)
{
	struct tray_item *item = data;
	tam_dbus_cancel(tray_bus.bus, item->signal);
	tam_dbus_cancel(tray_bus.bus, item->request);
	item->signal = item->request = 0;
	if (menu_item == item)
		clear_menu();
	free(item->owner);
	item->owner = *owner ? strdup(owner) : NULL;
	/* Previous owner state must never be visible or actionable. */
	DOCK_CLEAR(&item->id, free);
	DOCK_CLEAR(&item->title, free);
	DOCK_CLEAR(&item->category, free);
	DOCK_CLEAR(&item->menu_path, free);
	DOCK_CLEAR(&item->status, free);
	free_icon(&item->icon);
	free_icon(&item->overlay);
	free_icon(&item->attention);
	item->has_icon = false;
	item->item_is_menu = false;
	if (item->owner) {
		item->signal = tam_dbus_subscribe(tray_bus.bus, item->owner, item->path,
			ITEM_IFACE, NULL, NULL, on_item_signal, item);
		refresh_item(item);
	}
	publish();
	if (open_panel)
		render_panel();
}

static void add_item(const char *service, const char *path)
{
	if (!items || items->len >= ITEM_LIMIT || !service || !path ||
	    !dbus_validate_bus_name(service, NULL) || !dbus_validate_path(path, NULL) ||
	    find_item(service, path))
		return;
	struct tray_item *item = calloc(1, sizeof *item);
	if (!item)
		return;
	item->service = strdup(service);
	item->path = strdup(path);
	if (item->service && item->path)
		item->owner_watch = tam_dbus_watch_name(tray_bus.bus, service, on_item_owner, item);
	if (item->owner_watch)
		dock_list_add(items, item);
	else
		free_item(item);
}

static void registered_item(const char *registered, bool add)
{
	char *service = NULL, *path = NULL;
	split_service_path(registered, &service, &path);
	if (add) {
		add_item(service, path);
	} else if (service && path) {
		struct tray_item *item = find_item(service, path);
		if (item) {
			if (menu_item == item)
				clear_menu();
			dock_list_remove(items, item);
			publish();
			if (open_panel)
				render_panel();
		}
	}
	free(service);
	free(path);
}

static void registered_reply(enum tam_dbus_status status, DBusMessage *reply, void *data)
{
	(void)data;
	watcher_request = 0;
	DBusMessageIter args, boxed, items_iter;
	if (status != TAM_DBUS_OK || !dbus_message_iter_init(reply, &args) ||
	    !dock_bus_child(&args, DBUS_TYPE_VARIANT, &boxed) ||
	    !dock_bus_child(&boxed, DBUS_TYPE_ARRAY, &items_iter))
		return;
	for (unsigned n = 0; n < ITEM_LIMIT &&
	     dbus_message_iter_get_arg_type(&items_iter) == DBUS_TYPE_STRING; ++n) {
		registered_item(dock_bus_string(&items_iter), true);
		dbus_message_iter_next(&items_iter);
	}
}

static void load_registered(void)
{
	tam_dbus_cancel(tray_bus.bus, watcher_request);
	watcher_request = dock_bus_send(tray_bus.bus,
		dock_bus_get(watcher_owner, WATCHER_PATH, WATCHER_IFACE,
			"RegisteredStatusNotifierItems"),
		watcher_owner, "v", DBUS_TIMEOUT_MS, registered_reply, NULL);
}

static void on_watcher_signal(DBusMessage *message, void *data)
{
	(void)data;
	const char *registered;
	bool add = dbus_message_has_member(message, "StatusNotifierItemRegistered");
	if ((!add && !dbus_message_has_member(message, "StatusNotifierItemUnregistered")) ||
	    !dbus_message_get_args(message, NULL, DBUS_TYPE_STRING, &registered, DBUS_TYPE_INVALID))
		return;
	registered_item(registered, add);
	if (watcher_request)
		load_registered();
}

static void host_registered(enum tam_dbus_status status, DBusMessage *reply, void *data)
{
	(void)status;
	(void)reply;
	(void)data;
	host_request = 0;
	if (watcher_owner && tray_bus.bus)
		load_registered();
}

static void host_acquired(enum tam_dbus_status status, DBusMessage *reply, void *data)
{
	(void)data;
	host_request = 0;
	uint32_t code;
	if (status != TAM_DBUS_OK || !watcher_owner ||
	    !dbus_message_get_args(reply, NULL, DBUS_TYPE_UINT32, &code, DBUS_TYPE_INVALID) ||
	    (code != DBUS_REQUEST_NAME_REPLY_PRIMARY_OWNER &&
	     code != DBUS_REQUEST_NAME_REPLY_ALREADY_OWNER))
		return;
	const char *name = host_name;
	DBusMessage *call = dbus_message_new_method_call(watcher_owner, WATCHER_PATH,
		WATCHER_IFACE, "RegisterStatusNotifierHost");
	if (call && !dbus_message_append_args(call, DBUS_TYPE_STRING, &name, DBUS_TYPE_INVALID)) {
		dbus_message_unref(call);
		call = NULL;
	}
	host_request = dock_bus_send(tray_bus.bus, call, watcher_owner, "",
		DBUS_TIMEOUT_MS, host_registered, NULL);
}

static DBusMessage *host_method(DBusMessage *call, void *data)
{
	(void)data;
	if (!dbus_message_is_method_call(call, DBUS_INTERFACE_INTROSPECTABLE,
	    "Introspect") || !dbus_message_has_signature(call, ""))
		return NULL;
	const char *xml =
		"<node><interface name='org.kde.StatusNotifierHost'/>"
		"<interface name='org.freedesktop.DBus.Introspectable'>"
		"<method name='Introspect'><arg type='s' direction='out'/></method>"
		"</interface></node>";
	DBusMessage *reply = dbus_message_new_method_return(call);
	if (reply && !dbus_message_append_args(reply, DBUS_TYPE_STRING, &xml, DBUS_TYPE_INVALID)) {
		dbus_message_unref(reply);
		return NULL;
	}
	return reply;
}

static void on_watcher_owner(const char *owner, void *data)
{
	(void)data;
	tam_dbus_cancel(tray_bus.bus, watcher_signal);
	tam_dbus_cancel(tray_bus.bus, watcher_request);
	tam_dbus_cancel(tray_bus.bus, host_request);
	tam_dbus_cancel(tray_bus.bus, host_object);
	watcher_signal = watcher_request = host_request = host_object = 0;
	clear_menu();
	clear_items();
	free(watcher_owner);
	watcher_owner = *owner ? strdup(owner) : NULL;
	if (watcher_owner) {
		host_object = tam_dbus_export(tray_bus.bus, "/StatusNotifierHost", host_method, NULL);
		watcher_signal = tam_dbus_subscribe(tray_bus.bus, watcher_owner, WATCHER_PATH,
			WATCHER_IFACE, NULL, NULL, on_watcher_signal, NULL);
		DBusMessage *call = dbus_message_new_method_call(DBUS_SERVICE_DBUS, DBUS_PATH_DBUS,
			DBUS_INTERFACE_DBUS, "RequestName");
		const char *name = host_name;
		uint32_t flags = DBUS_NAME_FLAG_DO_NOT_QUEUE;
		if (call && !dbus_message_append_args(call, DBUS_TYPE_STRING, &name,
		    DBUS_TYPE_UINT32, &flags, DBUS_TYPE_INVALID)) {
			dbus_message_unref(call);
			call = NULL;
		}
		host_request = dock_bus_send(tray_bus.bus, call, DBUS_SERVICE_DBUS, "u",
			DBUS_TIMEOUT_MS, host_acquired, NULL);
	}
	publish();
	if (open_panel)
		render_panel();
}

static void start_bus(void)
{
	if (offline)
		return;
	snprintf(host_name, sizeof host_name, "org.kde.StatusNotifierHost-%ld", (long)getpid());
	dock_bus_start(&tray_bus, DBUS_BUS_SESSION, WATCHER_BUS, on_watcher_owner, NULL);
}

static void stop_bus(void)
{
	if (!tray_bus.bus && !tray_bus.retry)
		return;
	dock_bus_stop(&tray_bus);
	on_watcher_owner("", NULL);
}

/* ---------- offline fixture ---------- */

static void load_fixture(void)
{
	const char *path = getenv("TAMLINUX_TRAY_FIXTURE");
	clear_items();
	if (!path || !*path) {
		publish();
		return;
	}
	dock_json *doc = dock_json_read_file(path, 1 << 20, DOCK_JSON_OBJECT,
		NULL);
	if (!doc) {
		publish();
		return;
	}
	dock_json *list = dock_json_member(doc, "items");
	if (dock_json_is_type(list, DOCK_JSON_ARRAY)) {
		size_t n = dock_json_array_length(list);
		for (size_t i = 0; i < n && items->len < ITEM_LIMIT; i++) {
			dock_json *row = dock_json_array_get_idx(list, i);
			if (!dock_json_is_type(row, DOCK_JSON_OBJECT))
				continue;
			const char *id = dock_json_str(row, "id", "");
			if (!id || !*id)
				continue;
			struct tray_item *item = calloc(1, sizeof(struct tray_item));
			item->service = dock_format("fixture.%s", id);
			item->path = dock_duplicate(DEFAULT_ITEM_PATH);
			item->id = dock_duplicate(id);
			item->title = dock_duplicate(dock_json_str(row, "title", id));
			item->status = dock_duplicate(dock_json_str(row, "status", "Active"));
			item->category = dock_duplicate("ApplicationStatus");
			item->item_is_menu = dock_json_is_type(
				dock_json_member(row, "menu"), DOCK_JSON_BOOL) &&
				dock_json_get_boolean(dock_json_member(row, "menu"));
			if (item->item_is_menu)
				item->menu_path = dock_duplicate("/FixtureMenu");
			placeholder_icon(id, &item->icon);
			item->has_icon = item->icon.px != NULL;
			dock_list_add(items, item);
		}
	}
	dock_json_put(doc);
	publish();
}

/* ---------- actions ---------- */

static struct tray_item *nth_item(tam_vec_t *b, size_t at)
{
	if (!b || at >= b->len || !items)
		return NULL;
	size_t idx = DOCK_VEC_AT(b, size_t, at);
	return idx < items->len ? (items)->data[idx] : NULL;
}

static void item_method(struct tray_item *item, const char *method,
	int32_t first, int32_t second)
{
	if (!item || offline || !tray_bus.bus || !item->owner || !item->id)
		return;
	DBusMessage *call = dbus_message_new_method_call(item->owner, item->path,
		ITEM_IFACE, method);
	if (!call)
		return;
	const char *orientation = "vertical";
	bool ok = !strcmp(method, "Scroll") ?
		dbus_message_append_args(call, DBUS_TYPE_INT32, &first,
			DBUS_TYPE_STRING, &orientation, DBUS_TYPE_INVALID) :
		dbus_message_append_args(call, DBUS_TYPE_INT32, &first,
			DBUS_TYPE_INT32, &second, DBUS_TYPE_INVALID);
	if (ok)
		dock_bus_send(tray_bus.bus, call, item->owner, "", DBUS_TIMEOUT_MS, NULL, NULL);
	else
		dbus_message_unref(call);
}

static void activate_item(struct tray_item *item, int x, int y)
{
	if (item && !item->item_is_menu)
		item_method(item, "Activate", x, y);
}

static void secondary_item(struct tray_item *item, int x, int y)
{
	item_method(item, "SecondaryActivate", x, y);
}

static void scroll_item(struct tray_item *item, int delta)
{
	item_method(item, "Scroll", delta, 0);
}

/* ---------- D-BusMenu model ---------- */

static struct tray_menu *menu_new(int id)
{
	struct tray_menu *menu = calloc(1, sizeof(struct tray_menu));
	menu->id = id;
	menu->enabled = true;
	menu->visible = true;
	menu->toggle = dock_duplicate("");
	menu->children =
		dock_list_new(free_menu_data);
	return menu;
}

static struct tray_menu *parse_layout(DBusMessageIter *node, unsigned depth,
	unsigned *budget)
{
	DBusMessageIter fields, props, kids, value;
	int32_t id;
	if (depth > 24 || !*budget || !dock_bus_child(node, DBUS_TYPE_STRUCT, &fields) ||
	    dbus_message_iter_get_arg_type(&fields) != DBUS_TYPE_INT32)
		return NULL;
	dbus_message_iter_get_basic(&fields, &id);
	if (!dbus_message_iter_next(&fields) || !dock_bus_child(&fields, DBUS_TYPE_ARRAY, &props) ||
	    !dbus_message_iter_next(&fields) || !dock_bus_child(&fields, DBUS_TYPE_ARRAY, &kids))
		return NULL;
	--*budget;
	struct tray_menu *menu = menu_new(id);
	menu->label = property_string(props, "label");
	if (!menu->label)
		menu->label = strdup("");
	char *type = property_string(props, "type");
	menu->separator = type && !strcmp(type, "separator");
	free(type);
	menu->enabled = dock_bus_property(props, "enabled", true);
	menu->visible = dock_bus_property(props, "visible", true);
	free(menu->toggle);
	menu->toggle = property_string(props, "toggle-type");
	if (!menu->toggle)
		menu->toggle = strdup("");
	if (dock_bus_dict(props, "toggle-state", &value) &&
	    dbus_message_iter_get_arg_type(&value) == DBUS_TYPE_INT32)
		dbus_message_iter_get_basic(&value, &menu->toggle_state);
	for (unsigned n = 0; n < 256 && *budget && dock_bus_child(&kids, DBUS_TYPE_VARIANT, &value);
	     ++n, dbus_message_iter_next(&kids)) {
		struct tray_menu *sub = parse_layout(&value, depth + 1, budget);
		if (sub)
			dock_list_add(menu->children, sub);
	}
	return menu;
}

static void free_menu_view(struct menu_view *view)
{
	if (!view)
		return;
	free_menu(view->root);
	if (view->stack)
		dock_list_free(view->stack);
	free(view->service);
	free(view->path);
	free(view->title);
	free(view);
}

static void clear_menu(void)
{
	tam_dbus_cancel(tray_bus.bus, menu_request);
	menu_request = 0;
	menu_item = NULL;
	free_menu_view(open_menu_view);
	open_menu_view = NULL;
}

static void menu_reply(enum tam_dbus_status status, DBusMessage *reply, void *data)
{
	(void)data;
	menu_request = 0;
	if (!open_panel || !menu_item)
		return;
	struct tray_item *item = menu_item;
	DBusMessageIter args;
	unsigned budget = 512;
	struct tray_menu *root = NULL;
	if (status == TAM_DBUS_OK && dbus_message_iter_init(reply, &args) &&
	    dbus_message_iter_next(&args))
		root = parse_layout(&args, 0, &budget);
	if (root) {
		struct menu_view *view = calloc(1, sizeof(struct menu_view));
		view->root = root;
		view->stack = dock_list_new(NULL);
		view->service = strdup(item->owner);
		view->path = strdup(item->menu_path);
		view->title = strdup(item_name(item));
		open_menu_view = view;
	} else {
		menu_item = NULL;
	}
	render_panel();
}

static bool fetch_menu(struct tray_item *item)
{
	clear_menu();
	if (!item || offline || !tray_bus.bus || !item->owner || !item->menu_path)
		return false;
	DBusMessage *call = dbus_message_new_method_call(item->owner, item->menu_path,
		MENU_IFACE, "GetLayout");
	if (!call)
		return false;
	DBusMessageIter args, properties = DBUS_MESSAGE_ITER_INIT_CLOSED;
	dbus_message_iter_init_append(call, &args);
	int32_t root = 0, depth = 24;
	if (!dbus_message_iter_append_basic(&args, DBUS_TYPE_INT32, &root) ||
	    !dbus_message_iter_append_basic(&args, DBUS_TYPE_INT32, &depth) ||
	    !dbus_message_iter_open_container(&args, DBUS_TYPE_ARRAY, "s", &properties) ||
	    !dbus_message_iter_close_container(&args, &properties)) {
		dbus_message_iter_abandon_container_if_open(&args, &properties);
		dbus_message_unref(call);
		return false;
	}
	menu_request = dock_bus_send(tray_bus.bus, call, item->owner,
		"u(ia{sv}av)", DBUS_TIMEOUT_MS, menu_reply, NULL);
	if (menu_request)
		menu_item = item;
	return menu_request != 0;
}

static void send_menu_event(struct tray_menu *row)
{
	if (!open_menu_view || !tray_bus.bus || offline || !row ||
	    !open_menu_view->service || !open_menu_view->path)
		return;
	DBusMessage *call = dbus_message_new_method_call(open_menu_view->service,
		open_menu_view->path, MENU_IFACE, "Event");
	if (!call)
		return;
	DBusMessageIter args, variant = DBUS_MESSAGE_ITER_INIT_CLOSED;
	dbus_message_iter_init_append(call, &args);
	int32_t id = row->id;
	const char *event = "clicked", *detail = "";
	uint32_t stamp = (uint32_t)atom_now_ms();
	if (dbus_message_iter_append_basic(&args, DBUS_TYPE_INT32, &id) &&
	    dbus_message_iter_append_basic(&args, DBUS_TYPE_STRING, &event) &&
	    dbus_message_iter_open_container(&args, DBUS_TYPE_VARIANT, "s", &variant) &&
	    dbus_message_iter_append_basic(&variant, DBUS_TYPE_STRING, &detail) &&
	    dbus_message_iter_close_container(&args, &variant) &&
	    dbus_message_iter_append_basic(&args, DBUS_TYPE_UINT32, &stamp)) {
		dock_bus_send(tray_bus.bus, call, open_menu_view->service, "",
			DBUS_TIMEOUT_MS, NULL, NULL);
	} else {
		dbus_message_iter_abandon_container_if_open(&args, &variant);
		dbus_message_unref(call);
	}
}

static struct tray_menu *menu_level(void)
{
	if (!open_menu_view || !open_menu_view->root)
		return NULL;
	if (open_menu_view->stack->len == 0)
		return open_menu_view->root;
	return open_menu_view->stack->data[open_menu_view->stack->len - 1];
}

static int all_index_of(const struct tray_item *item)
{
	DOCK_OWNED(tam_vec_t) *all = bucket(false, true);
	for (size_t i = 0; i < all->len; i++) {
		size_t idx = DOCK_VEC_AT(all, size_t, i);
		if (idx < items->len && (items)->data[idx] == item)
			return (int)i;
	}
	return -1;
}

/* ---------- bar canvas ---------- */

struct bar_data {
	struct tray_actions actions;
};

static void bar_data_free(atom_widget *widget, void *data)
{
	(void)widget;
	free(data);
}

static const struct tray_icon *pick_icon(const struct tray_item *item)
{
	if (!strcmp(item->status ? item->status : "", "NeedsAttention") &&
	    item->attention.px)
		return &item->attention;
	return &item->icon;
}

/* Blend src-over onto the surface. Destinations are opaque bar pixels,
 * so the result stays opaque in both XRGB and premultiplied surfaces. */
static void blit_icon(struct atom_surface *s, const uint32_t *px,
	int dx, int dy)
{
	if (!px)
		return;
	for (int y = 0; y < ICON_PX; y++) {
		int yy = dy + y;
		if (yy < s->clip.y || yy >= s->clip.y + s->clip.h)
			continue;
		if (yy < 0 || yy >= s->h)
			continue;
		for (int x = 0; x < ICON_PX; x++) {
			int xx = dx + x;
			if (xx < s->clip.x || xx >= s->clip.x + s->clip.w)
				continue;
			if (xx < 0 || xx >= s->w)
				continue;
			uint32_t src = px[y * ICON_PX + x];
			unsigned a = (src >> 24) & 0xff;
			if (a == 0)
				continue;
			uint32_t dst = s->px[yy * s->stride + xx];
			unsigned r = (((src >> 16) & 0xff) * a +
				((dst >> 16) & 0xff) * (255 - a)) / 255;
			unsigned g = (((src >> 8) & 0xff) * a +
				((dst >> 8) & 0xff) * (255 - a)) / 255;
			unsigned b = ((src & 0xff) * a +
				(dst & 0xff) * (255 - a)) / 255;
			s->px[yy * s->stride + xx] =
				(0xffu << 24) | (r << 16) | (g << 8) | b;
		}
	}
}

static void draw_bar(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	(void)data;
	int slot = atom_widget_px(canvas, SLOT_PX);
	int icon = atom_widget_px(canvas, ICON_PX);
	if (slot <= 0 || icon <= 0)
		return;
	DOCK_OWNED(tam_vec_t) *want_pinned = bucket(true, false);
	DOCK_OWNED(tam_vec_t) *all = bucket(false, true);
	bool chevron = all->len > want_pinned->len;
	int n = (int)want_pinned->len;
	for (int i = 0; i < n; i++) {
		size_t idx = DOCK_VEC_AT(want_pinned, size_t, i);
		if (idx >= items->len)
			continue;
		struct tray_item *item = (items)->data[idx];
		const struct tray_icon *ic = pick_icon(item);
		/* Scale to the drawn slot: nearest resample of the 22px art. */
		int dx = area.x + i * slot + (slot - icon) / 2;
		int dy = area.y + (area.h - icon) / 2;
		if (ic && ic->px) {
			if (icon == ICON_PX) {
				blit_icon(s, ic->px, dx, dy);
			} else {
				uint32_t *scaled = tam_reallocarray(NULL, (size_t)icon * icon, sizeof(uint32_t));
				if (scaled) {
					for (int y = 0; y < icon; y++) {
						for (int x = 0; x < icon; x++) {
							int sx = x * ICON_PX / icon;
							int sy = y * ICON_PX / icon;
							scaled[y * icon + x] =
								ic->px[sy * ICON_PX + sx];
						}
					}
					/* blit_icon is ICON_PX-fixed; draw direct. */
					for (int y = 0; y < icon; y++) {
						int yy = dy + y;
						if (yy < 0 || yy >= s->h)
							continue;
						for (int x = 0; x < icon; x++) {
							int xx = dx + x;
							if (xx < 0 || xx >= s->w)
								continue;
							uint32_t src = scaled[y * icon + x];
							unsigned a = (src >> 24) & 0xff;
							if (a == 0)
								continue;
							uint32_t dst = s->px[yy * s->stride + xx];
							unsigned r = (((src >> 16) & 0xff) * a +
								((dst >> 16) & 0xff) * (255 - a)) / 255;
							unsigned gg = (((src >> 8) & 0xff) * a +
								((dst >> 8) & 0xff) * (255 - a)) / 255;
							unsigned b = ((src & 0xff) * a +
								(dst & 0xff) * (255 - a)) / 255;
							s->px[yy * s->stride + xx] =
								(0xffu << 24) | (r << 16) | (gg << 8) | b;
						}
					}
					free(scaled);
				}
			}
		} else {
			atom_color muted = atom_widget_color(canvas, "muted");
			atom_draw_rrect(s,
				(struct atom_rect){dx, dy, icon, icon},
				atom_widget_px(canvas, 4), muted);
		}
		if (!strcmp(item->status ? item->status : "", "NeedsAttention")) {
			atom_color accent = atom_widget_color(canvas, "accent");
			atom_draw_disc(s, (float)(dx + icon - 2),
				(float)(dy + 2), (float)MAX(2, icon / 8), accent);
		}
	}
	if (chevron) {
		atom_color fg = atom_widget_color(canvas, "fg");
		float cx = (float)(area.x + n * slot + slot / 2);
		float cy = (float)(area.y + area.h / 2);
		float k = (float)MAX(3, slot / 6);
		float xy[6] = {cx - k / 2, cy - k, cx + k / 2, cy, cx - k / 2, cy + k};
		atom_draw_polyline(s, xy, 3, (float)MAX(2, slot / 14), fg);
	}
}

static bool bar_input(atom_widget *canvas, const struct atom_canvas_input *in,
	void *data)
{
	struct bar_data *bd = data;
	if (!bd)
		return false;
	if (in->type == ATOM_CANVAS_SCROLL)
		return false; /* Unused scrolls go to the bar ancestors. */
	if (in->type != ATOM_CANVAS_PRESS)
		return false;
	int slot = atom_widget_px(canvas, SLOT_PX);
	if (slot <= 0)
		return false;
	int hit = in->x / slot;
	DOCK_OWNED(tam_vec_t) *want_pinned = bucket(true, false);
	DOCK_OWNED(tam_vec_t) *all = bucket(false, true);
	bool chevron = all->len > want_pinned->len;
	struct tray_item *item = (hit >= 0 && (size_t)hit < want_pinned->len) ?
		nth_item(want_pinned, (size_t)hit) : NULL;
	int per = atom_widget_px(canvas, 1000);
	struct atom_rect geom = atom_geometry(canvas);
	int lx = per > 0 ? (int)(((long)geom.x + in->x) * 1000 / per) : in->x;
	if (in->button == ATOM_POINTER_LEFT) {
		if (item && item->item_is_menu) {
			int at = all_index_of(item);
			if (at >= 0 && bd->actions.popup(bd->actions.dock, canvas, lx))
				bd->actions.show_menu(bd->actions.dock, (size_t)at);
			return true;
		}
		if (item) {
			activate_item(item, in->x, in->y);
			return true;
		}
		if (chevron || all->len > 0) {
			if (bd->actions.popup(bd->actions.dock, canvas, lx))
				bd->actions.show_panel(bd->actions.dock);
			return true;
		}
		return false;
	}
	if (in->button == ATOM_POINTER_RIGHT) {
		if (item) {
			int at = all_index_of(item);
			if (at >= 0 && bd->actions.popup(bd->actions.dock, canvas, lx))
				bd->actions.show_menu(bd->actions.dock, (size_t)at);
			return true;
		}
		if (chevron || all->len > 0) {
			if (bd->actions.popup(bd->actions.dock, canvas, lx))
				bd->actions.show_panel(bd->actions.dock);
			return true;
		}
		return false;
	}
	if (in->button == ATOM_POINTER_MIDDLE) {
		if (item) {
			secondary_item(item, in->x, in->y);
			return true;
		}
		return false;
	}
	return false;
}

static bool bar_scroll(atom_widget *canvas, const struct atom_canvas_input *in,
	void *data)
{
	(void)data;
	if (in->type != ATOM_CANVAS_SCROLL)
		return false;
	int slot = atom_widget_px(canvas, SLOT_PX);
	if (slot <= 0)
		return false;
	int hit = in->x / slot;
	DOCK_OWNED(tam_vec_t) *want_pinned = bucket(true, false);
	struct tray_item *item = (hit >= 0 && (size_t)hit < want_pinned->len) ?
		nth_item(want_pinned, (size_t)hit) : NULL;
	if (!item)
		return false;
	int delta = in->delta > 0 ? 120 : -120;
	scroll_item(item, delta);
	return true;
}

static bool bar_input_all(atom_widget *canvas,
	const struct atom_canvas_input *in, void *data)
{
	if (in->type == ATOM_CANVAS_SCROLL)
		return bar_scroll(canvas, in, data);
	return bar_input(canvas, in, data);
}

/* ---------- panel ---------- */

struct icon_data {
	char *service;
};

static void icon_data_free(atom_widget *widget, void *data)
{
	(void)widget;
	struct icon_data *id = data;
	free(id->service);
	free(id);
}

static void draw_panel_icon(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	struct icon_data *id = data;
	struct tray_item *found = NULL;
	if (items && id) {
		for (size_t i = 0; i < items->len; i++) {
			struct tray_item *item = (items)->data[i];
			if (!strcmp(item->service, id->service)) {
				found = item;
				break;
			}
		}
	}
	const uint32_t *px = found ? pick_icon(found)->px : NULL;
	if (!px)
		return;
	int icon = atom_widget_px(canvas, ICON_PX);
	if (icon <= 0)
		return;
	int dx = area.x + (area.w - icon) / 2;
	int dy = area.y + (area.h - icon) / 2;
	for (int y = 0; y < icon && y < ICON_PX; y++) {
		int yy = dy + y;
		if (yy < 0 || yy >= s->h)
			continue;
		for (int x = 0; x < icon && x < ICON_PX; x++) {
			int xx = dx + x;
			if (xx < 0 || xx >= s->w)
				continue;
			int sx = x * ICON_PX / icon, sy = y * ICON_PX / icon;
			uint32_t src = px[sy * ICON_PX + sx];
			unsigned a = (src >> 24) & 0xff;
			if (a == 0)
				continue;
			uint32_t dst = s->px[yy * s->stride + xx];
			unsigned r = (((src >> 16) & 0xff) * a +
				((dst >> 16) & 0xff) * (255 - a)) / 255;
			unsigned g = (((src >> 8) & 0xff) * a +
				((dst >> 8) & 0xff) * (255 - a)) / 255;
			unsigned b = ((src & 0xff) * a +
				(dst & 0xff) * (255 - a)) / 255;
			s->px[yy * s->stride + xx] =
				(0xffu << 24) | (r << 16) | (g << 8) | b;
		}
	}
}

static atom_widget *icon_canvas(atom_widget *parent, struct tray_item *item)
{
	struct icon_data *id = calloc(1, sizeof(struct icon_data));
	id->service = dock_duplicate(item->service);
	/* No input callback: rows carry explicit buttons. */
	atom_widget *canvas = atom_canvas_add(parent, draw_panel_icon, id);
	if (!canvas) {
		icon_data_free(NULL, id);
		return NULL;
	}
	atom_min_size(canvas, ICON_PX, ICON_PX);
	if (atom_on(canvas, ATOM_DESTROY, icon_data_free, id) != 0) {
		icon_data_free(NULL, id);
		atom_del(canvas);
		return NULL;
	}
	return canvas;
}

/* main.c owns the settings file; the panel asks it to persist. */
bool tray_request_save(void);

static bool save_or_warn(atom_widget *button)
{
	if (tray_request_save())
		return true;
	atom_tooltip_show(button, "Could not save tray settings");
	return false;
}

static void pin_clicked(atom_widget *button, void *data)
{
	struct tray_item *item = data;
	if (!tray_toggle_pin(item->id)) {
		atom_tooltip_show(button, "Unknown tray item");
		return;
	}
	save_or_warn(button);
}

static void hide_clicked(atom_widget *button, void *data)
{
	struct tray_item *item = data;
	if (!tray_toggle_hide(item->id)) {
		atom_tooltip_show(button, "Unknown tray item");
		return;
	}
	save_or_warn(button);
}

static void open_clicked(atom_widget *button, void *data)
{
	(void)button;
	activate_item(data, 0, 0);
}

/* Synthetic offline menu: fixture items carry no D-Bus menu, so rows
 * only dismiss the panel. Toggle rows mutate nothing. */
static void synth_menu(void)
{
	free_menu_view(open_menu_view);
	struct menu_view *view = calloc(1, sizeof(struct menu_view));
	view->root = menu_new(0);
	view->root->label = dock_duplicate("");
	view->stack = dock_list_new(NULL);
	view->title = dock_duplicate("Fixture");
	struct tray_menu *open = menu_new(1);
	open->label = dock_duplicate("Open");
	dock_list_add(view->root->children, open);
	struct tray_menu *sep = menu_new(2);
	sep->separator = true;
	dock_list_add(view->root->children, sep);
	struct tray_menu *mute = menu_new(3);
	mute->label = dock_duplicate("Mute notifications");
	mute->toggle = dock_duplicate("checkmark");
	mute->toggle_state = 0;
	dock_list_add(view->root->children, mute);
	open_menu_view = view;
}

static void menu_clicked(atom_widget *button, void *data)
{
	struct tray_item *item = data;
	if (!item)
		return;
	if (offline) {
		synth_menu();
		render_panel();
		return;
	}
	if (!fetch_menu(item)) {
		atom_tooltip_show(button, "No menu for this item");
		return;
	}
	render_panel();
}

static void render_item_row(atom_widget *col, struct tray_item *item,
	bool show_pin, bool show_hide, void (*menu_cb)(atom_widget *, void *))
{
	atom_widget *row = atom_box_add(col, ATOM_HORIZONTAL);
	if (!row)
		return;
	atom_box_padding_set(row, 0);
	atom_box_spacing_set(row, 8);
	icon_canvas(row, item);
	atom_widget *name = atom_label_add(row, item_name(item));
	if (!name)
		return;
	atom_expand(name, 1, 0);
	atom_label_wrap_set(name, false);
	if (menu_cb) {
		atom_widget *menu = dock_button_add(row,
			item->item_is_menu || item->menu_path ? "Menu" : "Open",
			item->menu_path ? menu_cb : open_clicked, item);
		if (menu && !item->menu_path)
			atom_tooltip_set(menu, "Activate");
	}
	if (show_pin) {
		bool pin = list_has(pinned, item->id);
		atom_widget *btn = dock_button_add(row, pin ? "Unpin" : "Pin",
			pin_clicked, item);
		if (btn)
			atom_tooltip_set(btn, pin ? "Move to the drawer" :
				"Keep visible in the bar");
	}
	if (show_hide) {
		bool hide = list_has(hidden, item->id);
		atom_widget *btn = dock_button_add(row, hide ? "Show" : "Hide",
			hide_clicked, item);
		if (btn)
			atom_tooltip_set(btn, hide ? "Show in the drawer" :
				"Never show");
	}
}

static void render_main(atom_widget *col)
{
	DOCK_OWNED(tam_vec_t) *want_pinned = bucket(true, false);
	DOCK_OWNED(tam_vec_t) *all = bucket(false, true);
	DOCK_OWNED(char) *meta = dock_format("%zu pinned · %zu in drawer",
		want_pinned->len, all->len - want_pinned->len);
	atom_widget *hero = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(hero, 0);
	atom_box_spacing_set(hero, 12);
	atom_widget *icon = atom_label_add(hero, TRAY_GLYPH);
	atom_style(icon, "title");
	atom_widget *hero_text = atom_box_add(hero, ATOM_VERTICAL);
	atom_expand(hero_text, 1, 0);
	atom_box_padding_set(hero_text, 0);
	atom_box_spacing_set(hero_text, 2);
	atom_widget *title = atom_label_add(hero_text, "Tray");
	atom_style(title, "title");
	atom_widget *meta_l = atom_label_add(hero_text, meta);
	atom_style(meta_l, "muted");

	if (all->len == 0) {
		atom_widget *empty = atom_label_add(col, "No tray items reporting");
		atom_style(empty, "muted");
	} else {
		if (want_pinned->len > 0) {
			atom_widget *head = atom_label_add(col, "PINNED");
			atom_style(head, "heading");
			for (size_t i = 0; i < want_pinned->len; i++)
				render_item_row(col, nth_item(want_pinned, i),
					true, true, menu_clicked);
		}
		if (all->len > want_pinned->len) {
			atom_separator_add(col);
			atom_widget *head = atom_label_add(col, "DRAWER");
			atom_style(head, "heading");
			for (size_t i = 0; i < all->len; i++) {
				struct tray_item *item = nth_item(all, i);
				if (list_has(pinned, item->id))
					continue;
				render_item_row(col, item, true, true, menu_clicked);
			}
		}
		atom_separator_add(col);
		atom_widget *head = atom_label_add(col, "MANAGE");
		atom_style(head, "heading");
		for (size_t i = 0; i < all->len; i++)
			render_item_row(col, nth_item(all, i), true, true, NULL);
		atom_widget *hint = atom_label_add(col,
			"Pinned icons stay visible. Hidden icons never show.");
		atom_style(hint, "muted");
	}
	atom_separator_add(col);
	atom_widget *ver = atom_label_add(col, "tamlinux.tray v" TRAY_VERSION);
	atom_style(ver, "muted");
}

/* ---------- D-BusMenu view ---------- */

static void menu_row_clicked(atom_widget *button, void *data);

static void render_menu_level(atom_widget *col, void (*close_cb)(void))
{
	struct tray_menu *level = menu_level();
	atom_widget *head = atom_box_add(col, ATOM_HORIZONTAL);
	atom_box_padding_set(head, 0);
	atom_box_spacing_set(head, 8);
	atom_widget *back = dock_button_add(head, "‹ Back",
		menu_row_clicked, (void *)(intptr_t)(-2));
	(void)back;
	if (open_menu_view && open_menu_view->stack->len > 0) {
		struct tray_menu *top = open_menu_view->stack->data[open_menu_view->stack->len - 1];
		atom_widget *name = atom_label_add(head, top->label);
		atom_style(name, "title");
		(void)close_cb;
	} else {
		atom_widget *name = atom_label_add(head, "Menu");
		atom_style(name, "title");
	}
	if (!level)
		return;
	for (size_t i = 0; i < level->children->len; i++) {
		struct tray_menu *row = (level->children)->data[i];
		/* Mirror Tray.qml: the root menu hides its title row. */
		if (open_menu_view->stack->len == 0 && i == 0 &&
		    row->children->len > 0 && open_menu_view->title &&
		    !dock_ascii_compare(row->label, open_menu_view->title))
			continue;
		if (!row->visible)
			continue;
		if (row->separator) {
			atom_separator_add(col);
			continue;
		}
		dock_text *text = dock_text_new(NULL);
		if (!strcmp(row->toggle, "checkmark"))
			dock_text_append(text, row->toggle_state ? "✓ " : "○ ");
		else if (!strcmp(row->toggle, "radio"))
			dock_text_append(text, row->toggle_state ? "● " : "○ ");
		dock_text_append(text, row->label);
		if (row->children->len > 0)
			dock_text_append(text, " ›");
		atom_widget *btn = dock_button_add(col, text->text,
			menu_row_clicked, (void *)(intptr_t)i);
		dock_text_free(text);
		if (btn && !row->enabled)
			atom_style(btn, "muted");
	}
}

static void menu_row_clicked(atom_widget *button, void *data)
{
	(void)button;
	intptr_t pick = (int)(intptr_t)(data);
	struct tray_panel_view *view = open_panel;
	if (!view)
		return;
	if (pick == -2) {
		if (open_menu_view && open_menu_view->stack->len > 0) {
			dock_list_remove_at(open_menu_view->stack,
				open_menu_view->stack->len - 1);
		} else {
			/* Back at the menu root returns to the tray view. */
			clear_menu();
		}
		render_panel();
		return;
	}
	struct tray_menu *level = menu_level();
	if (!level || pick < 0 || (size_t)pick >= level->children->len)
		return;
	struct tray_menu *row = level->children->data[(size_t)pick];
	if (!row->enabled)
		return;
	if (row->children->len > 0) {
		dock_list_add(open_menu_view->stack, row);
		render_panel();
		return;
	}
	send_menu_event(row);
	if (view->close_cb)
		view->close_cb();
}

static void render_panel(void)
{
	if (!open_panel)
		return;
	atom_del(open_panel->content);
	open_panel->content = atom_box_add(open_panel->root, ATOM_VERTICAL);
	if (!open_panel->content)
		return;
	atom_expand(open_panel->content, 1, 1);
	atom_box_padding_set(open_panel->content, 0);
	atom_box_spacing_set(open_panel->content, 8);
	atom_widget *scroller = atom_scroller_add(open_panel->content);
	if (!scroller)
		return;
	atom_expand(scroller, 1, 1);
	atom_scroller_keyboard_set(scroller, true);
	atom_widget *col = atom_box_add(scroller, ATOM_VERTICAL);
	if (!col)
		return;
	atom_box_padding_set(col, 4);
	atom_box_spacing_set(col, 8);
	atom_min_size(col, 380, 0);
	if (open_menu_view)
		render_menu_level(col, open_panel->close_cb);
	else
		render_main(col);
}

/* ---------- pin, hide, save ---------- */

static struct tray_item *find_by_id(const char *id)
{
	if (!id || !items)
		return NULL;
	for (size_t i = 0; i < items->len; i++) {
		struct tray_item *item = (items)->data[i];
		if (item->id && !strcmp(item->id, id))
			return item;
	}
	return NULL;
}

bool tray_toggle_pin(const char *id)
{
	if (!find_by_id(id) || !pinned || !hidden)
		return false;
	for (size_t i = 0; i < pinned->len; i++) {
		if (!strcmp((pinned)->data[i], id)) {
			dock_list_remove_at(pinned, i);
			publish();
			if (open_panel)
				render_panel();
			return true;
		}
	}
	dock_list_add(pinned, dock_duplicate(id));
	for (size_t i = 0; i < hidden->len; i++) {
		if (!strcmp((hidden)->data[i], id)) {
			dock_list_remove_at(hidden, i);
			break;
		}
	}
	publish();
	if (open_panel)
		render_panel();
	return true;
}

bool tray_toggle_hide(const char *id)
{
	if (!find_by_id(id) || !pinned || !hidden)
		return false;
	for (size_t i = 0; i < hidden->len; i++) {
		if (!strcmp((hidden)->data[i], id)) {
			dock_list_remove_at(hidden, i);
			publish();
			if (open_panel)
				render_panel();
			return true;
		}
	}
	dock_list_add(hidden, dock_duplicate(id));
	for (size_t i = 0; i < pinned->len; i++) {
		if (!strcmp((pinned)->data[i], id)) {
			dock_list_remove_at(pinned, i);
			break;
		}
	}
	publish();
	if (open_panel)
		render_panel();
	return true;
}

dock_json *tray_settings_values(void)
{
	dock_json *values = dock_json_new_object();
	dock_json *pin = dock_json_new_array();
	dock_json *hide = dock_json_new_array();
	if (pinned) {
		for (size_t i = 0; i < pinned->len; i++)
			dock_json_array_add(pin,
				dock_json_new_string((pinned)->data[i]));
	}
	if (hidden) {
		for (size_t i = 0; i < hidden->len; i++)
			dock_json_array_add(hide,
				dock_json_new_string((hidden)->data[i]));
	}
	dock_json_object_add(values, "pinned", pin);
	dock_json_object_add(values, "hidden", hide);
	return values;
}

/* Mirrors clock_save_settings: deep-copy the settings doc, replace the
 * tray entry keys, and write atomically. */
bool tray_save_settings(const char *path, dock_json *doc,
	dock_json *values)
{
	dock_json *next = NULL;
	if (!dock_json_is_type(values, DOCK_JSON_OBJECT) ||
	    (doc ? !(next = dock_json_clone(doc)) :
	    !(next = dock_json_new_object())))
		return false;
	dock_json *entries = dock_json_member(next, "entries");
	if (!dock_json_is_type(entries, DOCK_JSON_OBJECT)) {
		dock_json_object_add(next, "version", dock_json_new_int(1));
		entries = dock_json_new_object();
		dock_json_object_add(next, "entries", entries);
	}
	dock_json *entry = dock_json_member(entries, TRAY_ID);
	if (!dock_json_is_type(entry, DOCK_JSON_OBJECT)) {
		entry = dock_json_new_object();
		dock_json_object_add(entries, TRAY_ID, entry);
		dock_json_object_add(entry, "id", dock_json_new_string(TRAY_ID));
	}
	dock_json_object_foreach(values, key, value) {
		if (!strcmp(key, "id"))
			continue;
		dock_json_object_add(entry, key, dock_json_get(value));
	}
	DOCK_OWNED(char) *bytes = dock_format("%s\n", dock_json_format(next, DOCK_JSON_PRETTY));
	dock_json_put(next);
	return tam_fs_write_atomic(path, bytes, strlen(bytes), TAM_FS_KEEP_MODE,
		0600) >= 0;
}

/* ---------- public API ---------- */

atom_widget *tray_bar_add(atom_widget *row, const struct tray_actions *actions)
{
	if (!row || !actions)
		return NULL;
	struct bar_data *bd = calloc(1, sizeof(struct bar_data));
	bd->actions = *actions;
	atom_widget *canvas = atom_canvas_add(row, draw_bar, bd);
	if (!canvas) {
		free(bd);
		return NULL;
	}
	atom_canvas_input_set(canvas, bar_input_all, bd);
	if (atom_on(canvas, ATOM_DESTROY, bar_data_free, bd) != 0) {
		bar_data_free(NULL, bd);
		atom_del(canvas);
		return NULL;
	}
	tray_bar_sync(canvas);
	return canvas;
}

void tray_bar_sync(atom_widget *canvas)
{
	if (!canvas)
		return;
	DOCK_OWNED(tam_vec_t) *want_pinned = bucket(true, false);
	DOCK_OWNED(tam_vec_t) *all = bucket(false, true);
	bool chevron = all->len > want_pinned->len;
	int slots = (int)want_pinned->len + (chevron ? 1 : 0);
	if (slots < 1)
		slots = 1;
	atom_min_size(canvas, slots * SLOT_PX, SLOT_PX);
	atom_tooltip_set(canvas, tooltip ? tooltip : "Tray");
	atom_canvas_redraw(canvas);
}

static void panel_destroyed(atom_widget *widget, void *data)
{
	(void)widget;
	struct tray_panel_view *view = data;
	if (panel_timer)
		atom_loop_timer_cancel(atom_main_loop(), panel_timer);
	panel_timer = 0;
	if (open_panel == view)
		open_panel = NULL;
	clear_menu();
	free(view);
}

static bool panel_tick(void *unused)
{
	(void)unused;
	if (!open_panel)
		return false;
	render_panel();
	return true;
}

static bool open_panel_view(atom_widget *parent, void (*close_cb)(void))
{
	atom_widget *root = atom_box_add(parent, ATOM_VERTICAL);
	if (!root)
		return false;
	atom_expand(root, 1, 1);
	atom_box_padding_set(root, 0);
	struct tray_panel_view *view = calloc(1, sizeof(struct tray_panel_view));
	view->root = root;
	view->close_cb = close_cb;
	if (atom_on(root, ATOM_DESTROY, panel_destroyed, view) != 0) {
		free(view);
		atom_del(root);
		return false;
	}
	open_panel = view;
	render_panel();
	if (atom_main_loop() && !panel_timer)
		panel_timer = atom_loop_timer(atom_main_loop(), PANEL_POLL_MS,
			panel_tick, NULL);
	return true;
}

bool tray_panel(atom_widget *parent, void (*close_cb)(void))
{
	if (!parent) {
		if (open_panel)
			render_panel();
		return open_panel != NULL;
	}
	clear_menu();
	return open_panel_view(parent, close_cb);
}

bool tray_menu_panel(atom_widget *parent, void (*close_cb)(void), size_t index)
{
	if (!parent)
		return open_menu_view != NULL;
	DOCK_OWNED(tam_vec_t) *all = bucket(false, true);
	struct tray_item *item = index < all->len ?
		nth_item(all, (size_t)index) : NULL;
	if (!item)
		return false;
	if (!open_panel_view(parent, close_cb))
		return false;
	if (offline) {
		synth_menu();
		render_panel();
		return true;
	}
	if (!fetch_menu(item)) {
		free_menu_view(open_menu_view);
		open_menu_view = NULL;
		render_panel();
		return true;
	}
	render_panel();
	return true;
}

void tray_refresh(void)
{
	if (offline)
		load_fixture();
	if (open_panel)
		render_panel();
}

bool tray_visible(void)
{
	DOCK_OWNED(tam_vec_t) *all = bucket(false, true);
	return all->len > 0;
}

const char *tray_label(void)
{
	return TRAY_GLYPH;
}

const char *tray_tooltip(void)
{
	return tooltip ? tooltip : "No tray items\n\ntamlinux.tray v" TRAY_VERSION;
}

void tray_update(dock_json *settings, dock_json *layout, bool active)
{
	bool was = enabled;
	enabled = active;
	offline = dock_strcmp(getenv("TAMLINUX_TRAY_OFFLINE"), "1") == 0;
	parse_settings(settings);
	dropbox_in_layout = layout_has_widget(layout, "tamlinux.dropbox");
	if (!enabled) {
		stop_bus();
		return;
	}
	if (!was && !offline)
		start_bus();
	if (was != enabled || offline)
		publish();
}

void tray_start(void (*changed)(void))
{
	changed_cb = changed;
	offline = dock_strcmp(getenv("TAMLINUX_TRAY_OFFLINE"), "1") == 0;
	if (!pinned)
		pinned = dock_list_new(free);
	if (!hidden)
		hidden = dock_list_new(free);
	if (!items)
		items = dock_list_new(free_item_data);
	if (offline)
		load_fixture();
	else
		publish();
}

void tray_stop(void)
{
	if (panel_timer) {
		atom_loop_timer_cancel(atom_main_loop(), panel_timer);
		panel_timer = 0;
	}
	stop_bus();
	clear_menu();
	DOCK_CLEAR(&items, dock_list_free);
	DOCK_CLEAR(&pinned, dock_list_free);
	DOCK_CLEAR(&hidden, dock_list_free);
	DOCK_CLEAR(&tooltip, free);
	changed_cb = NULL;
	enabled = false;
	open_panel = NULL;
	dropbox_in_layout = false;
}





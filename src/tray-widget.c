/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
#include "tray-widget.h"
#include "dock-util.h"

#include <gio/gio.h>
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
#define PUMP_MS 100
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
	GPtrArray *children; /* struct tray_menu* */
};

struct menu_view {
	struct tray_menu *root;
	GPtrArray *stack; /* struct tray_menu*, submenu drill-down */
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
static GPtrArray *items; /* struct tray_item* */
static GPtrArray *pinned; /* char*, settings order */
static GPtrArray *hidden; /* char* */
static bool dropbox_in_layout;
static struct menu_view *open_menu_view;
static struct tray_panel_view *open_panel;
static GMainContext *bus_ctx;
static GDBusConnection *bus;
static guint host_owner;
static char *host_name;
static GList *signal_subs;
static int pump_timer;
static int panel_timer;

static void render_panel(void);
static void publish(void);

/* ---------- pure helpers (unit-tested) ---------- */

static bool str_has(const char *haystack, const char *needle)
{
	if (!haystack || !needle || !*needle)
		return false;
	g_autofree char *hay = g_ascii_strdown(haystack, -1);
	g_autofree char *ndl = g_ascii_strdown(needle, -1);
	return strstr(hay, ndl) != NULL;
}

/* Mirrors TrayModel.js itemNamed: match on id or title. */
static bool item_named(const char *id, const char *title, const char *name)
{
	return str_has(id, name) || str_has(title, name);
}

static bool entry_has_id(json_object *entry, const char *id)
{
	if (!json_object_is_type(entry, json_type_object) || !id)
		return false;
	const char *eid = dock_json_str(entry, "id", "");
	return eid[0] && !strcmp(eid, id);
}

/* Mirrors TrayModel.js layoutHasWidget over the layout document. */
static bool layout_has_widget(json_object *layout, const char *id)
{
	json_object *sections = dock_json_member(layout, "layout");
	if (!json_object_is_type(sections, json_type_object))
		return false;
	static const char *const names[] = {"left", "center", "right", NULL};
	for (size_t s = 0; names[s]; s++) {
		json_object *list = dock_json_member(sections, names[s]);
		if (!json_object_is_type(list, json_type_array))
			continue;
		size_t n = json_object_array_length(list);
		for (size_t i = 0; i < n; i++) {
			json_object *entry = json_object_array_get_idx(list, i);
			if (json_object_is_type(entry, json_type_string)) {
				const char *str = json_object_get_string(entry);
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
	return item->status && !strcmp(item->status, "Passive");
}

static bool list_has(GPtrArray *list, const char *id)
{
	if (!id || !list)
		return false;
	for (guint i = 0; i < list->len; i++) {
		if (!strcmp(g_ptr_array_index(list, i), id))
			return true;
	}
	return false;
}

/* Bucket indices into items, mirroring Tray.qml bucket(): tray order,
 * skipping passive and shell-owned entries. */
static GArray *bucket(bool want_pinned, bool want_all)
{
	GArray *out = g_array_new(false, false, sizeof(size_t));
	if (!items)
		return out;
	for (size_t i = 0; i < items->len; i++) {
		struct tray_item *item = g_ptr_array_index(items, i);
		if (is_passive(item) || owned_by_shell(item, dropbox_in_layout))
			continue;
		if (want_all) {
			g_array_append_val(out, i);
			continue;
		}
		/* Hidden items never show: not pinned, not in the drawer. */
		if (list_has(hidden, item->id))
			continue;
		if (list_has(pinned, item->id) == want_pinned)
			g_array_append_val(out, i);
	}
	return out;
}

static void free_icon(struct tray_icon *icon)
{
	g_free(icon->px);
	icon->px = NULL;
}

static void free_item(struct tray_item *item)
{
	if (!item)
		return;
	g_free(item->service);
	g_free(item->path);
	g_free(item->id);
	g_free(item->title);
	g_free(item->status);
	g_free(item->category);
	g_free(item->menu_path);
	free_icon(&item->icon);
	free_icon(&item->overlay);
	free_icon(&item->attention);
	g_free(item);
}

static void free_menu(struct tray_menu *menu)
{
	if (!menu)
		return;
	g_free(menu->label);
	g_free(menu->toggle);
	if (menu->children)
		g_ptr_array_unref(menu->children);
	g_free(menu);
}

/* Decode one StatusNotifier a(iiay) pixmap list. Each entry is width,
 * height and ARGB32 bytes in network order. Picks the largest entry that
 * fits PIXMAP_LIMIT and scales it to ICON_PX. Returns false when no
 * usable entry exists. */
static bool decode_pixmap(GVariant *list, struct tray_icon *out)
{
	if (!g_variant_is_of_type(list, G_VARIANT_TYPE("a(iiay)")))
		return false;
	uint32_t best[ICON_PX * ICON_PX];
	bool have = false;
	gint64 best_area = 0;
	GVariantIter iter;
	GVariant *entry = NULL;
	g_variant_iter_init(&iter, list);
	while ((entry = g_variant_iter_next_value(&iter))) {
		gint32 w = 0, h = 0;
		GVariant *bytes = NULL;
		g_variant_get(entry, "(ii@ay)", &w, &h, &bytes);
		gsize nbytes = 0;
		const guint8 *raw = bytes ?
			g_variant_get_fixed_array(bytes, &nbytes, 1) : NULL;
		if (w > 0 && h > 0 && (gint64)w * h <= PIXMAP_LIMIT && raw &&
		    nbytes == (gsize)w * h * 4) {
			gint64 area = (gint64)w * h;
			bool better = !have || (area <= 64 * 64 && area > best_area) ||
				(best_area > 64 * 64 && area < best_area);
			if (better) {
				/* Box-average downscale, nearest on upscale. */
				for (int y = 0; y < ICON_PX; y++) {
					for (int x = 0; x < ICON_PX; x++) {
						gint64 r = 0, g = 0, b = 0, a = 0, n = 0;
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
								guint32 v = ((guint32)raw[o] << 24) |
									((guint32)raw[o + 1] << 16) |
									((guint32)raw[o + 2] << 8) |
									(guint32)raw[o + 3];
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
		if (bytes)
			g_variant_unref(bytes);
		g_variant_unref(entry);
	}
	if (!have)
		return false;
	out->px = g_memdup2(best, sizeof(best));
	return out->px != NULL;
}

/* Procedural placeholder icon: a rounded-square shade derived from the
 * id hash, used when an item ships no pixmap (IconName-only items). */
static void placeholder_icon(const char *id, struct tray_icon *out)
{
	guint32 hash = g_str_hash(id ? id : "?");
	guint8 base[3] = {
		(guint8)(90 + hash % 120),
		(guint8)(90 + (hash >> 8) % 120),
		(guint8)(90 + (hash >> 16) % 120),
	};
	out->px = g_new(uint32_t, ICON_PX * ICON_PX);
	if (!out->px)
		return;
	for (int y = 0; y < ICON_PX; y++) {
		for (int x = 0; x < ICON_PX; x++) {
			int dx = MIN(x, ICON_PX - 1 - x);
			int dy = MIN(y, ICON_PX - 1 - y);
			int edge = MIN(dx, dy);
			guint8 shade = edge > 2 ? 255 : (guint8)(150 + 35 * edge);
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
	GString *tip = g_string_new(NULL);
	g_autoptr(GArray) all = bucket(false, true);
	for (guint i = 0; i < all->len; i++) {
		struct tray_item *item = g_ptr_array_index(items,
			g_array_index(all, size_t, i));
		g_string_append_printf(tip, "%s%s\n", item_name(item),
			!strcmp(item->status ? item->status : "", "NeedsAttention") ?
			" !" : "");
	}
	if (all->len == 0)
		g_string_append(tip, "No tray items\n");
	g_string_append_printf(tip, "\ntamlinux.tray v%s", TRAY_VERSION);
	return g_string_free(tip, false);
}

static void publish(void)
{
	g_free(tooltip);
	tooltip = build_tooltip();
	if (changed_cb)
		changed_cb();
}

/* ---------- settings ---------- */

static void parse_settings(json_object *settings)
{
	g_ptr_array_set_size(pinned, 0);
	g_ptr_array_set_size(hidden, 0);
	if (!json_object_is_type(settings, json_type_object))
		return;
	json_object *list = dock_json_member(settings, "pinned");
	if (json_object_is_type(list, json_type_array)) {
		size_t n = json_object_array_length(list);
		for (size_t i = 0; i < n; i++) {
			json_object *row = json_object_array_get_idx(list, i);
			if (!json_object_is_type(row, json_type_string))
				continue;
			const char *str = json_object_get_string(row);
			if (str && *str)
				g_ptr_array_add(pinned, g_strdup(str));
		}
	}
	list = dock_json_member(settings, "hidden");
	if (json_object_is_type(list, json_type_array)) {
		size_t n = json_object_array_length(list);
		for (size_t i = 0; i < n; i++) {
			json_object *row = json_object_array_get_idx(list, i);
			if (!json_object_is_type(row, json_type_string))
				continue;
			const char *str = json_object_get_string(row);
			if (str && *str)
				g_ptr_array_add(hidden, g_strdup(str));
		}
	}
}

static void clear_items(void)
{
	if (items)
		g_ptr_array_set_size(items, 0);
}

static struct tray_item *find_item(const char *service, const char *path)
{
	if (!items)
		return NULL;
	for (guint i = 0; i < items->len; i++) {
		struct tray_item *item = g_ptr_array_index(items, i);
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
		*service = g_strndup(registered, (size_t)(slash - registered));
		*path = g_strdup(slash);
	} else {
		*service = g_strdup(registered);
		*path = g_strdup(DEFAULT_ITEM_PATH);
	}
}

static char *variant_string(GVariant *dict, const char *key)
{
	GVariant *value = g_variant_lookup_value(dict, key, NULL);
	if (!value)
		return NULL;
	const char *str = NULL;
	if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING))
		str = g_variant_get_string(value, NULL);
	else if (g_variant_is_of_type(value, G_VARIANT_TYPE_OBJECT_PATH))
		str = g_variant_get_string(value, NULL);
	char *out = str ? g_strdup(str) : NULL;
	g_variant_unref(value);
	return out;
}

static bool variant_bool(GVariant *dict, const char *key, bool fallback)
{
	GVariant *value = g_variant_lookup_value(dict, key, NULL);
	if (!value)
		return fallback;
	bool out = fallback;
	if (g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN))
		out = g_variant_get_boolean(value);
	g_variant_unref(value);
	return out;
}

static void use_pixmaps(struct tray_item *item, GVariant *props)
{
	free_icon(&item->icon);
	free_icon(&item->overlay);
	free_icon(&item->attention);
	item->has_icon = false;
	GVariant *list = g_variant_lookup_value(props, "IconPixmap", NULL);
	if (list) {
		item->has_icon = decode_pixmap(list, &item->icon);
		g_variant_unref(list);
	}
	list = g_variant_lookup_value(props, "OverlayIconPixmap", NULL);
	if (list) {
		decode_pixmap(list, &item->overlay);
		g_variant_unref(list);
	}
	list = g_variant_lookup_value(props, "AttentionIconPixmap", NULL);
	if (list) {
		decode_pixmap(list, &item->attention);
		g_variant_unref(list);
	}
	if (!item->has_icon)
		placeholder_icon(item->id, &item->icon);
	if (!item->icon.px)
		return;
	item->has_icon = true;
}

static void refresh_item(struct tray_item *item)
{
	if (!bus || offline)
		return;
	g_autoptr(GError) error = NULL;
	g_autoptr(GVariant) reply = g_dbus_connection_call_sync(bus,
		item->service, item->path, PROPS_IFACE, "GetAll",
		g_variant_new("(s)", ITEM_IFACE), G_VARIANT_TYPE("(a{sv})"),
		G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT_MS, NULL, &error);
	if (!reply) {
		g_debug("tray: GetAll failed for %s: %s", item->service,
			error ? error->message : "?");
		return;
	}
	g_autoptr(GVariant) props = NULL;
	g_variant_get(reply, "(@a{sv})", &props);
	g_free(item->id);
	g_free(item->title);
	g_free(item->status);
	g_free(item->category);
	g_free(item->menu_path);
	item->id = variant_string(props, "Id");
	if (!item->id || !*item->id) {
		g_free(item->id);
		item->id = g_strdup(item->service);
	}
	item->title = variant_string(props, "Title");
	item->status = variant_string(props, "Status");
	if (!item->status)
		item->status = g_strdup("Active");
	item->category = variant_string(props, "Category");
	item->item_is_menu = variant_bool(props, "ItemIsMenu", false);
	item->menu_path = variant_string(props, "Menu");
	use_pixmaps(item, props);
	publish();
	if (open_panel)
		render_panel();
}

static void on_item_signal(GDBusConnection *conn, const char *sender,
	const char *path, const char *iface, const char *signal,
	GVariant *params, void *data)
{
	(void)conn;
	(void)iface;
	(void)params;
	struct tray_item *item = data;
	(void)sender;
	(void)path;
	if (!strcmp(signal, "NewStatus") || !strcmp(signal, "NewTitle") ||
	    !strcmp(signal, "NewIcon") || !strcmp(signal, "NewAttentionIcon") ||
	    !strcmp(signal, "NewOverlayIcon") || !strcmp(signal, "NewToolTip"))
		refresh_item(item);
}

static void add_item(const char *service, const char *path)
{
	if (!items || (size_t)items->len >= ITEM_LIMIT)
		return;
	if (find_item(service, path))
		return;
	struct tray_item *item = g_new0(struct tray_item, 1);
	item->service = g_strdup(service);
	item->path = g_strdup(path);
	item->status = g_strdup("Active");
	g_ptr_array_add(items, item);
	guint sub = g_dbus_connection_signal_subscribe(bus, service,
		ITEM_IFACE, NULL, path, NULL, G_DBUS_SIGNAL_FLAGS_NONE,
		on_item_signal, item, NULL);
	signal_subs = g_list_prepend(signal_subs, GUINT_TO_POINTER(sub));
	refresh_item(item);
}

static void remove_item(const char *service)
{
	if (!items)
		return;
	for (guint i = 0; i < items->len; i++) {
		struct tray_item *item = g_ptr_array_index(items, i);
		if (!strcmp(item->service, service)) {
			g_ptr_array_remove_index(items, i);
			publish();
			if (open_panel)
				render_panel();
			return;
		}
	}
}

static void on_watcher_signal(GDBusConnection *conn, const char *sender,
	const char *path, const char *iface, const char *signal,
	GVariant *params, void *data)
{
	(void)conn;
	(void)sender;
	(void)path;
	(void)iface;
	(void)data;
	const char *registered = NULL;
	g_variant_get(params, "(&s)", &registered);
	if (!strcmp(signal, "StatusNotifierItemRegistered")) {
		char *service = NULL, *item_path = NULL;
		split_service_path(registered, &service, &item_path);
		add_item(service, item_path);
		g_free(service);
		g_free(item_path);
	} else if (!strcmp(signal, "StatusNotifierItemUnregistered")) {
		remove_item(registered);
	}
}

static void load_registered(void)
{
	if (!bus)
		return;
	g_autoptr(GError) error = NULL;
	g_autoptr(GVariant) reply = g_dbus_connection_call_sync(bus,
		WATCHER_BUS, WATCHER_PATH, PROPS_IFACE, "Get",
		g_variant_new("(ss)", WATCHER_IFACE, "RegisteredStatusNotifierItems"),
		G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT_MS,
		NULL, &error);
	if (!reply) {
		g_debug("tray: watcher unavailable: %s",
			error ? error->message : "?");
		return;
	}
	g_autoptr(GVariant) boxed = NULL;
	g_variant_get(reply, "(v)", &boxed);
	if (!g_variant_is_of_type(boxed, G_VARIANT_TYPE("as")))
		return;
	GVariantIter iter;
	const char *registered = NULL;
	g_variant_iter_init(&iter, boxed);
	while (g_variant_iter_next(&iter, "&s", &registered)) {
		char *service = NULL, *path = NULL;
		split_service_path(registered, &service, &path);
		add_item(service, path);
		g_free(service);
		g_free(path);
	}
}

static bool pump_bus(void *unused)
{
	(void)unused;
	if (bus_ctx)
		g_main_context_iteration(bus_ctx, false);
	return enabled && !offline && bus != NULL;
}

static void start_bus(void)
{
	if (bus || offline)
		return;
	bus_ctx = g_main_context_new();
	g_main_context_push_thread_default(bus_ctx);
	g_autoptr(GError) error = NULL;
	bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &error);
	if (!bus) {
		g_debug("tray: no session bus: %s", error ? error->message : "?");
		g_main_context_pop_thread_default(bus_ctx);
		g_main_context_unref(bus_ctx);
		bus_ctx = NULL;
		return;
	}
	g_free(host_name);
	host_name = g_strdup_printf("org.kde.StatusNotifierHost-%d", getpid());
	static const char *const xml =
		"<node><interface name='org.kde.StatusNotifierHost'/></node>";
	g_autoptr(GDBusNodeInfo) node =
		g_dbus_node_info_new_for_xml(xml, &error);
	if (node) {
		g_dbus_connection_register_object(bus, "/StatusNotifierHost",
			node->interfaces[0], NULL, NULL, NULL, &error);
	}
	if (error) {
		g_debug("tray: cannot export host: %s", error->message);
		g_clear_error(&error);
	}
	host_owner = g_bus_own_name_on_connection(bus, host_name,
		G_BUS_NAME_OWNER_FLAGS_NONE, NULL, NULL, NULL, NULL);
	g_dbus_connection_call(bus, WATCHER_BUS, WATCHER_PATH, WATCHER_IFACE,
		"RegisterStatusNotifierHost", g_variant_new("(s)", host_name),
		NULL, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT_MS, NULL, NULL, NULL);
	guint sub = g_dbus_connection_signal_subscribe(bus, WATCHER_BUS,
		WATCHER_IFACE, "StatusNotifierItemRegistered", WATCHER_PATH,
		NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_watcher_signal, NULL, NULL);
	signal_subs = g_list_prepend(signal_subs, GUINT_TO_POINTER(sub));
	sub = g_dbus_connection_signal_subscribe(bus, WATCHER_BUS, WATCHER_IFACE,
		"StatusNotifierItemUnregistered", WATCHER_PATH, NULL,
		G_DBUS_SIGNAL_FLAGS_NONE, on_watcher_signal, NULL, NULL);
	signal_subs = g_list_prepend(signal_subs, GUINT_TO_POINTER(sub));
	load_registered();
	if (atom_main_loop() && !pump_timer)
		pump_timer = atom_loop_timer(atom_main_loop(), PUMP_MS, pump_bus, NULL);
	g_main_context_pop_thread_default(bus_ctx);
}

static void stop_bus(void)
{
	if (pump_timer) {
		atom_loop_timer_cancel(atom_main_loop(), pump_timer);
		pump_timer = 0;
	}
	for (GList *l = signal_subs; l; l = l->next)
		g_dbus_connection_signal_unsubscribe(bus,
			GPOINTER_TO_UINT(l->data));
	g_list_free(signal_subs);
	signal_subs = NULL;
	if (host_owner) {
		g_bus_unown_name(host_owner);
		host_owner = 0;
	}
	g_clear_object(&bus);
	g_free(host_name);
	host_name = NULL;
	if (bus_ctx) {
		g_main_context_unref(bus_ctx);
		bus_ctx = NULL;
	}
}

/* ---------- offline fixture ---------- */

static void load_fixture(void)
{
	const char *path = g_getenv("TAMLINUX_TRAY_FIXTURE");
	clear_items();
	if (!path || !*path) {
		publish();
		return;
	}
	json_object *doc = dock_json_read_file(path, 1 << 20, json_type_object,
		NULL);
	if (!doc) {
		publish();
		return;
	}
	json_object *list = dock_json_member(doc, "items");
	if (json_object_is_type(list, json_type_array)) {
		size_t n = json_object_array_length(list);
		for (size_t i = 0; i < n && items->len < ITEM_LIMIT; i++) {
			json_object *row = json_object_array_get_idx(list, i);
			if (!json_object_is_type(row, json_type_object))
				continue;
			const char *id = dock_json_str(row, "id", "");
			if (!id || !*id)
				continue;
			struct tray_item *item = g_new0(struct tray_item, 1);
			item->service = g_strdup_printf("fixture.%s", id);
			item->path = g_strdup(DEFAULT_ITEM_PATH);
			item->id = g_strdup(id);
			item->title = g_strdup(dock_json_str(row, "title", id));
			item->status = g_strdup(dock_json_str(row, "status", "Active"));
			item->category = g_strdup("ApplicationStatus");
			item->item_is_menu = json_object_is_type(
				dock_json_member(row, "menu"), json_type_boolean) &&
				json_object_get_boolean(dock_json_member(row, "menu"));
			if (item->item_is_menu)
				item->menu_path = g_strdup("/FixtureMenu");
			placeholder_icon(id, &item->icon);
			item->has_icon = item->icon.px != NULL;
			g_ptr_array_add(items, item);
		}
	}
	json_object_put(doc);
	publish();
}

/* ---------- actions ---------- */

static struct tray_item *nth_item(GArray *b, guint at)
{
	if (!b || at >= b->len || !items)
		return NULL;
	size_t idx = g_array_index(b, size_t, at);
	return idx < items->len ? g_ptr_array_index(items, idx) : NULL;
}

static void item_method(struct tray_item *item, const char *method,
	GVariant *args)
{
	if (!item || offline || !bus || !item->service)
		return;
	g_autoptr(GError) error = NULL;
	g_autoptr(GVariant) reply = g_dbus_connection_call_sync(bus,
		item->service, item->path, ITEM_IFACE, method, args,
		NULL, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT_MS, NULL, &error);
	if (!reply) {
		g_debug("tray: %s failed for %s: %s", method, item->service,
			error ? error->message : "?");
		return;
	}
}

static void activate_item(struct tray_item *item, int x, int y)
{
	if (!item)
		return;
	if (item->item_is_menu)
		return; /* Opens the menu view instead; wired by the caller. */
	item_method(item, "Activate", g_variant_new("(ii)", x, y));
}

static void secondary_item(struct tray_item *item, int x, int y)
{
	if (!item)
		return;
	item_method(item, "SecondaryActivate", g_variant_new("(ii)", x, y));
}

static void scroll_item(struct tray_item *item, int delta)
{
	if (!item)
		return;
	item_method(item, "Scroll",
		g_variant_new("(is)", delta, "vertical"));
}

/* ---------- D-BusMenu model ---------- */

static struct tray_menu *menu_new(int id)
{
	struct tray_menu *menu = g_new0(struct tray_menu, 1);
	menu->id = id;
	menu->enabled = true;
	menu->visible = true;
	menu->toggle = g_strdup("");
	menu->children =
		g_ptr_array_new_with_free_func((GDestroyNotify)free_menu);
	return menu;
}

static char *menu_string(GVariant *props, const char *key)
{
	GVariant *value = g_variant_lookup_value(props, key, NULL);
	if (!value)
		return NULL;
	char *out = NULL;
	if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING))
		out = g_strdup(g_variant_get_string(value, NULL));
	g_variant_unref(value);
	return out;
}

static struct tray_menu *parse_layout(GVariant *node)
{
	gint32 id = 0;
	GVariant *props = NULL, *kids = NULL;
	g_variant_get(node, "(i@a{sv}@av)", &id, &props, &kids);
	struct tray_menu *menu = menu_new(id);
	menu->label = menu_string(props, "label");
	if (!menu->label)
		menu->label = g_strdup("");
	g_autofree char *type = menu_string(props, "type");
	if (type && !strcmp(type, "separator"))
		menu->separator = true;
	GVariant *flag = g_variant_lookup_value(props, "enabled", NULL);
	if (flag) {
		if (g_variant_is_of_type(flag, G_VARIANT_TYPE_BOOLEAN))
			menu->enabled = g_variant_get_boolean(flag);
		g_variant_unref(flag);
	}
	flag = g_variant_lookup_value(props, "visible", NULL);
	if (flag) {
		if (g_variant_is_of_type(flag, G_VARIANT_TYPE_BOOLEAN))
			menu->visible = g_variant_get_boolean(flag);
		g_variant_unref(flag);
	}
	g_free(menu->toggle);
	menu->toggle = menu_string(props, "toggle-type");
	if (!menu->toggle)
		menu->toggle = g_strdup("");
	flag = g_variant_lookup_value(props, "toggle-state", NULL);
	if (flag) {
		if (g_variant_is_of_type(flag, G_VARIANT_TYPE_INT32))
			menu->toggle_state = g_variant_get_int32(flag);
		g_variant_unref(flag);
	}
	GVariantIter iter;
	GVariant *child = NULL;
	g_variant_iter_init(&iter, kids);
	while ((child = g_variant_iter_next_value(&iter))) {
		GVariant *node = g_variant_get_variant(child);
		struct tray_menu *sub = node ? parse_layout(node) : NULL;
		if (sub)
			g_ptr_array_add(menu->children, sub);
		if (node)
			g_variant_unref(node);
		g_variant_unref(child);
	}
	g_variant_unref(props);
	g_variant_unref(kids);
	return menu;
}

static void free_menu_view(struct menu_view *view)
{
	if (!view)
		return;
	free_menu(view->root);
	if (view->stack)
		g_ptr_array_unref(view->stack);
	g_free(view->service);
	g_free(view->path);
	g_free(view->title);
	g_free(view);
}

static bool fetch_menu(struct tray_item *item)
{
	free_menu_view(open_menu_view);
	open_menu_view = NULL;
	if (!item || offline || !bus || !item->menu_path)
		return false;
	g_autoptr(GError) error = NULL;
	g_autoptr(GVariant) reply = g_dbus_connection_call_sync(bus,
		item->service, item->menu_path, MENU_IFACE, "GetLayout",
		g_variant_new("(ias)", 0, -1, NULL), G_VARIANT_TYPE("(u(ia{sv}av))"),
		G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT_MS, NULL, &error);
	if (!reply) {
		g_debug("tray: GetLayout failed for %s: %s", item->service,
			error ? error->message : "?");
		return false;
	}
	guint32 revision = 0;
	GVariant *layout = NULL;
	g_variant_get(reply, "(u@(ia{sv}av))", &revision, &layout);
	(void)revision;
	struct tray_menu *root = layout ? parse_layout(layout) : NULL;
	if (layout)
		g_variant_unref(layout);
	if (!root)
		return false;
	struct menu_view *view = g_new0(struct menu_view, 1);
	view->root = root;
	view->stack =
		g_ptr_array_new_with_free_func(NULL);
	view->service = g_strdup(item->service);
	view->path = g_strdup(item->menu_path);
	view->title = g_strdup(item_name(item));
	open_menu_view = view;
	return true;
}

static void send_menu_event(struct tray_menu *row)
{
	if (!open_menu_view || !bus || offline || !row)
		return;
	g_autoptr(GError) error = NULL;
	g_autoptr(GVariant) data = g_variant_new_string("");
	g_autoptr(GVariant) reply = g_dbus_connection_call_sync(bus,
		open_menu_view->service, open_menu_view->path, MENU_IFACE, "Event",
		g_variant_new("(isvu)", row->id, "clicked", data,
			(guint32)(g_get_real_time() / 1000)),
		NULL, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT_MS, NULL, &error);
	if (!reply) {
		g_debug("tray: Event failed: %s", error ? error->message : "?");
		return;
	}
}

static struct tray_menu *menu_level(void)
{
	if (!open_menu_view || !open_menu_view->root)
		return NULL;
	if (open_menu_view->stack->len == 0)
		return open_menu_view->root;
	return g_ptr_array_index(open_menu_view->stack,
		open_menu_view->stack->len - 1);
}

static gint all_index_of(const struct tray_item *item)
{
	g_autoptr(GArray) all = bucket(false, true);
	for (guint i = 0; i < all->len; i++) {
		size_t idx = g_array_index(all, size_t, i);
		if (idx < items->len && g_ptr_array_index(items, idx) == item)
			return (gint)i;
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
	g_free(data);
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
	g_autoptr(GArray) want_pinned = bucket(true, false);
	g_autoptr(GArray) all = bucket(false, true);
	bool chevron = all->len > want_pinned->len;
	int n = (int)want_pinned->len;
	for (int i = 0; i < n; i++) {
		size_t idx = g_array_index(want_pinned, size_t, i);
		if (idx >= items->len)
			continue;
		struct tray_item *item = g_ptr_array_index(items, idx);
		const struct tray_icon *ic = pick_icon(item);
		/* Scale to the drawn slot: nearest resample of the 22px art. */
		int dx = area.x + i * slot + (slot - icon) / 2;
		int dy = area.y + (area.h - icon) / 2;
		if (ic && ic->px) {
			if (icon == ICON_PX) {
				blit_icon(s, ic->px, dx, dy);
			} else {
				uint32_t *scaled = g_new(uint32_t, (size_t)icon * icon);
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
					g_free(scaled);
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
	g_autoptr(GArray) want_pinned = bucket(true, false);
	g_autoptr(GArray) all = bucket(false, true);
	bool chevron = all->len > want_pinned->len;
	struct tray_item *item = (hit >= 0 && (guint)hit < want_pinned->len) ?
		nth_item(want_pinned, (guint)hit) : NULL;
	int per = atom_widget_px(canvas, 1000);
	struct atom_rect geom = atom_geometry(canvas);
	int lx = per > 0 ? (int)(((long)geom.x + in->x) * 1000 / per) : in->x;
	if (in->button == ATOM_POINTER_LEFT) {
		if (item && item->item_is_menu) {
			gint at = all_index_of(item);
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
			gint at = all_index_of(item);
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
	g_autoptr(GArray) want_pinned = bucket(true, false);
	struct tray_item *item = (hit >= 0 && (guint)hit < want_pinned->len) ?
		nth_item(want_pinned, (guint)hit) : NULL;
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
	g_free(id->service);
	g_free(id);
}

static void draw_panel_icon(atom_widget *canvas, struct atom_surface *s,
	struct atom_rect area, void *data)
{
	struct icon_data *id = data;
	struct tray_item *found = NULL;
	if (items && id) {
		for (guint i = 0; i < items->len; i++) {
			struct tray_item *item = g_ptr_array_index(items, i);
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
	struct icon_data *id = g_new0(struct icon_data, 1);
	id->service = g_strdup(item->service);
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
	struct menu_view *view = g_new0(struct menu_view, 1);
	view->root = menu_new(0);
	view->root->label = g_strdup("");
	view->stack = g_ptr_array_new_with_free_func(NULL);
	view->title = g_strdup("Fixture");
	struct tray_menu *open = menu_new(1);
	open->label = g_strdup("Open");
	g_ptr_array_add(view->root->children, open);
	struct tray_menu *sep = menu_new(2);
	sep->separator = true;
	g_ptr_array_add(view->root->children, sep);
	struct tray_menu *mute = menu_new(3);
	mute->label = g_strdup("Mute notifications");
	mute->toggle = g_strdup("checkmark");
	mute->toggle_state = 0;
	g_ptr_array_add(view->root->children, mute);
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
	g_autoptr(GArray) want_pinned = bucket(true, false);
	g_autoptr(GArray) all = bucket(false, true);
	g_autofree char *meta = g_strdup_printf("%u pinned · %u in drawer",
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
			for (guint i = 0; i < want_pinned->len; i++)
				render_item_row(col, nth_item(want_pinned, i),
					true, true, menu_clicked);
		}
		if (all->len > want_pinned->len) {
			atom_separator_add(col);
			atom_widget *head = atom_label_add(col, "DRAWER");
			atom_style(head, "heading");
			for (guint i = 0; i < all->len; i++) {
				struct tray_item *item = nth_item(all, i);
				if (list_has(pinned, item->id))
					continue;
				render_item_row(col, item, true, true, menu_clicked);
			}
		}
		atom_separator_add(col);
		atom_widget *head = atom_label_add(col, "MANAGE");
		atom_style(head, "heading");
		for (guint i = 0; i < all->len; i++)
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
		menu_row_clicked, GINT_TO_POINTER(-2));
	(void)back;
	if (open_menu_view && open_menu_view->stack->len > 0) {
		struct tray_menu *top = g_ptr_array_index(open_menu_view->stack,
			open_menu_view->stack->len - 1);
		atom_widget *name = atom_label_add(head, top->label);
		atom_style(name, "title");
		(void)close_cb;
	} else {
		atom_widget *name = atom_label_add(head, "Menu");
		atom_style(name, "title");
	}
	if (!level)
		return;
	for (guint i = 0; i < level->children->len; i++) {
		struct tray_menu *row = g_ptr_array_index(level->children, i);
		/* Mirror Tray.qml: the root menu hides its title row. */
		if (open_menu_view->stack->len == 0 && i == 0 &&
		    row->children->len > 0 && open_menu_view->title &&
		    !g_ascii_strcasecmp(row->label, open_menu_view->title))
			continue;
		if (!row->visible)
			continue;
		if (row->separator) {
			atom_separator_add(col);
			continue;
		}
		GString *text = g_string_new(NULL);
		if (!strcmp(row->toggle, "checkmark"))
			g_string_append(text, row->toggle_state ? "✓ " : "○ ");
		else if (!strcmp(row->toggle, "radio"))
			g_string_append(text, row->toggle_state ? "● " : "○ ");
		g_string_append(text, row->label);
		if (row->children->len > 0)
			g_string_append(text, " ›");
		atom_widget *btn = dock_button_add(col, text->str,
			menu_row_clicked, GINT_TO_POINTER((int)i));
		g_string_free(text, true);
		if (btn && !row->enabled)
			atom_style(btn, "muted");
	}
}

static void menu_row_clicked(atom_widget *button, void *data)
{
	(void)button;
	intptr_t pick = GPOINTER_TO_INT(data);
	struct tray_panel_view *view = open_panel;
	if (!view)
		return;
	if (pick == -2) {
		if (open_menu_view && open_menu_view->stack->len > 0) {
			g_ptr_array_remove_index(open_menu_view->stack,
				open_menu_view->stack->len - 1);
		} else {
			/* Back at the menu root returns to the tray view. */
			free_menu_view(open_menu_view);
			open_menu_view = NULL;
		}
		render_panel();
		return;
	}
	struct tray_menu *level = menu_level();
	if (!level || pick < 0 || (guint)pick >= level->children->len)
		return;
	struct tray_menu *row = g_ptr_array_index(level->children, (guint)pick);
	if (!row->enabled)
		return;
	if (row->children->len > 0) {
		g_ptr_array_add(open_menu_view->stack, row);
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
	for (guint i = 0; i < items->len; i++) {
		struct tray_item *item = g_ptr_array_index(items, i);
		if (item->id && !strcmp(item->id, id))
			return item;
	}
	return NULL;
}

bool tray_toggle_pin(const char *id)
{
	if (!find_by_id(id) || !pinned || !hidden)
		return false;
	for (guint i = 0; i < pinned->len; i++) {
		if (!strcmp(g_ptr_array_index(pinned, i), id)) {
			g_ptr_array_remove_index(pinned, i);
			publish();
			if (open_panel)
				render_panel();
			return true;
		}
	}
	g_ptr_array_add(pinned, g_strdup(id));
	for (guint i = 0; i < hidden->len; i++) {
		if (!strcmp(g_ptr_array_index(hidden, i), id)) {
			g_ptr_array_remove_index(hidden, i);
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
	for (guint i = 0; i < hidden->len; i++) {
		if (!strcmp(g_ptr_array_index(hidden, i), id)) {
			g_ptr_array_remove_index(hidden, i);
			publish();
			if (open_panel)
				render_panel();
			return true;
		}
	}
	g_ptr_array_add(hidden, g_strdup(id));
	for (guint i = 0; i < pinned->len; i++) {
		if (!strcmp(g_ptr_array_index(pinned, i), id)) {
			g_ptr_array_remove_index(pinned, i);
			break;
		}
	}
	publish();
	if (open_panel)
		render_panel();
	return true;
}

json_object *tray_settings_values(void)
{
	json_object *values = json_object_new_object();
	json_object *pin = json_object_new_array();
	json_object *hide = json_object_new_array();
	if (pinned) {
		for (guint i = 0; i < pinned->len; i++)
			json_object_array_add(pin,
				json_object_new_string(g_ptr_array_index(pinned, i)));
	}
	if (hidden) {
		for (guint i = 0; i < hidden->len; i++)
			json_object_array_add(hide,
				json_object_new_string(g_ptr_array_index(hidden, i)));
	}
	json_object_object_add(values, "pinned", pin);
	json_object_object_add(values, "hidden", hide);
	return values;
}

/* Mirrors clock_save_settings: deep-copy the settings doc, replace the
 * tray entry keys, and write atomically. */
bool tray_save_settings(const char *path, json_object *doc,
	json_object *values)
{
	json_object *next = NULL;
	if (!json_object_is_type(values, json_type_object) ||
	    (doc ? json_object_deep_copy(doc, &next, NULL) != 0 :
	    !(next = json_object_new_object())))
		return false;
	json_object *entries = dock_json_member(next, "entries");
	if (!json_object_is_type(entries, json_type_object)) {
		json_object_object_add(next, "version", json_object_new_int(1));
		entries = json_object_new_object();
		json_object_object_add(next, "entries", entries);
	}
	json_object *entry = dock_json_member(entries, TRAY_ID);
	if (!json_object_is_type(entry, json_type_object)) {
		entry = json_object_new_object();
		json_object_object_add(entries, TRAY_ID, entry);
		json_object_object_add(entry, "id", json_object_new_string(TRAY_ID));
	}
	json_object_object_foreach(values, key, value) {
		if (!strcmp(key, "id"))
			continue;
		json_object_object_add(entry, key, json_object_get(value));
	}
	g_autofree char *bytes = g_strconcat(json_object_to_json_string_ext(next,
		JSON_C_TO_STRING_PRETTY), "\n", NULL);
	json_object_put(next);
	return tam_fs_write_atomic(path, bytes, strlen(bytes), TAM_FS_KEEP_MODE,
		0600) >= 0;
}

/* ---------- public API ---------- */

atom_widget *tray_bar_add(atom_widget *row, const struct tray_actions *actions)
{
	if (!row || !actions)
		return NULL;
	struct bar_data *bd = g_new0(struct bar_data, 1);
	bd->actions = *actions;
	atom_widget *canvas = atom_canvas_add(row, draw_bar, bd);
	if (!canvas) {
		g_free(bd);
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
	g_autoptr(GArray) want_pinned = bucket(true, false);
	g_autoptr(GArray) all = bucket(false, true);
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
	free_menu_view(open_menu_view);
	open_menu_view = NULL;
	g_free(view);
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
	struct tray_panel_view *view = g_new0(struct tray_panel_view, 1);
	view->root = root;
	view->close_cb = close_cb;
	if (atom_on(root, ATOM_DESTROY, panel_destroyed, view) != 0) {
		g_free(view);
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
	free_menu_view(open_menu_view);
	open_menu_view = NULL;
	return open_panel_view(parent, close_cb);
}

bool tray_menu_panel(atom_widget *parent, void (*close_cb)(void), size_t index)
{
	if (!parent)
		return open_menu_view != NULL;
	g_autoptr(GArray) all = bucket(false, true);
	struct tray_item *item = index < all->len ?
		nth_item(all, (guint)index) : NULL;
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
	g_autoptr(GArray) all = bucket(false, true);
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

void tray_update(json_object *settings, json_object *layout, bool active)
{
	bool was = enabled;
	enabled = active;
	offline = g_strcmp0(g_getenv("TAMLINUX_TRAY_OFFLINE"), "1") == 0;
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
	offline = g_strcmp0(g_getenv("TAMLINUX_TRAY_OFFLINE"), "1") == 0;
	if (!pinned)
		pinned = g_ptr_array_new_with_free_func(g_free);
	if (!hidden)
		hidden = g_ptr_array_new_with_free_func(g_free);
	if (!items)
		items = g_ptr_array_new_with_free_func((GDestroyNotify)free_item);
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
	free_menu_view(open_menu_view);
	open_menu_view = NULL;
	g_clear_pointer(&items, g_ptr_array_unref);
	g_clear_pointer(&pinned, g_ptr_array_unref);
	g_clear_pointer(&hidden, g_ptr_array_unref);
	g_clear_pointer(&tooltip, g_free);
	changed_cb = NULL;
	enabled = false;
	open_panel = NULL;
	dropbox_in_layout = false;
}





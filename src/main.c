/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _POSIX_C_SOURCE 200809L
#include <atom/atom.h>
#include <gio/gdesktopappinfo.h>
#include <json-c/json.h>
#include <tam.h>

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { BAR_HEIGHT = 34, MENU_WIDTH = 400, MAX_OUTPUTS = 24, FILE_LIMIT = 262144 };

struct dock {
	struct atom_output_info output;
	atom_widget *window, *row, *clock, *menu, *gap_left, *gap_right;
	atom_widget *menu_scroller, *menu_rows;
	const char *menu_route;
	int click_x;
};
static struct dock docks[MAX_OUTPUTS];
static json_object *layout, *menu_data;
static bool bottom;
static struct dock *open_menu;
static GPtrArray *menu_app_ids;

static json_object *member(json_object *obj, const char *name)
{
	json_object *value = NULL;
	json_object_object_get_ex(obj, name, &value);
	return value;
}

static const char *string(json_object *obj, const char *name)
{
	json_object *value = member(obj, name);
	return json_object_is_type(value, json_type_string) ?
		json_object_get_string(value) : "";
}

/* The json-c parser accepts the comments in the installed menu. Open
 * without blocking on special files and bound bytes even on a growing file. */
static json_object *load_object(const char *path)
{
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return NULL;
	struct stat info;
	char *bytes = NULL;
	json_object *obj = NULL;
	if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size > FILE_LIMIT)
		goto out;
	bytes = malloc(FILE_LIMIT + 1);
	if (!bytes)
		goto out;
	size_t len = 0;
	while (len < FILE_LIMIT + 1) {
		ssize_t n = read(fd, bytes + len, FILE_LIMIT + 1 - len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			goto out;
		if (n == 0)
			break;
		len += (size_t)n;
	}
	if (len > FILE_LIMIT || memchr(bytes, 0, len))
		goto out;
	bytes[len] = 0;
	obj = json_tokener_parse(bytes);
	if (!json_object_is_type(obj, json_type_object)) {
		json_object_put(obj);
		obj = NULL;
	}
out:
	free(bytes);
	close(fd);
	return obj;
}

static void merge_menu(const char *path)
{
	json_object *extension = load_object(path);
	if (!extension || !menu_data) {
		json_object_put(extension);
		return;
	}
	json_object_object_foreach(extension, id, entry) {
		if (!json_object_is_type(entry, json_type_object))
			continue;
		json_object *row = member(menu_data, id);
		if (!json_object_is_type(row, json_type_object)) {
			json_object_object_add(menu_data, id, json_object_get(entry));
			continue;
		}
		json_object_object_foreach(entry, field, value) {
			json_object_object_add(row, field, json_object_get(value));
		}
	}
	json_object_put(extension);
}

static void close_menu(void)
{
	if (!open_menu)
		return;
	atom_del(open_menu->menu);
	open_menu->menu = NULL;
	open_menu = NULL;
	g_clear_pointer(&menu_app_ids, g_ptr_array_unref);
}

static void close_action(atom_widget *widget, void *data)
{
	(void)widget;
	(void)data;
	close_menu();
}

static void desktop_launch(atom_widget *widget, void *data)
{
	(void)widget;
	const char *argv[] = {"/usr/bin/uwsm-app", "--", "/usr/bin/gtk-launch",
		data, NULL};
	if (tam_spawn_detached(argv) != 0)
		perror("tam-dock: launch");
	if (open_menu && atom_window(widget) == open_menu->menu)
		close_menu();
}

static void add_app(atom_widget *parent, const char *id, const char *label)
{
	if (!g_str_has_suffix(id, ".desktop") || strchr(id, '/') || id[0] == '-')
		return;
	atom_widget *button = atom_button_add(parent, label);
	if (!button)
		return;
	atom_on(button, ATOM_CLICKED, desktop_launch, (void *)id);
}

static void show_menu(struct dock *dock, const char *route);

static void menu_action(atom_widget *widget, void *data)
{
	(void)widget;
	const char *id = data;
	json_object *row = member(menu_data, id);
	const char *action = string(row, "action");
	const char *target = string(row, "target");
	if (*action) {
		const char *argv[] = {"/usr/bin/systemd-run", "--user", "--scope",
			"--quiet", "--collect", "--slice=app-graphical.slice", "--",
			"/usr/bin/bash", "-lc", action, NULL};
		if (tam_spawn_detached(argv) != 0)
			perror("tam-dock: menu action");
		close_menu();
	} else if (open_menu) {
		show_menu(open_menu, *target ? target : id);
	}
}

static void back_action(atom_widget *widget, void *data)
{
	(void)widget;
	show_menu(data, "");
}

static bool direct_child(const char *id, const char *parent)
{
	size_t n = strlen(parent);
	if (!n)
		return strchr(id, '.') == NULL;
	return strncmp(id, parent, n) == 0 && id[n] == '.' &&
		strchr(id + n + 1, '.') == NULL;
}

static bool matches(const char *label, const char *folded)
{
	if (!*folded)
		return true;
	char *text = g_utf8_casefold(label, -1);
	bool found = text && strstr(text, folded) != NULL;
	g_free(text);
	return found;
}

static void add_menu_rows(atom_widget *rows, const char *route, const char *query)
{
	if (!menu_data)
		return;
	const char *parent = strcmp(route, "start") == 0 ? "quicklaunch" : route;
	json_object_object_foreach(menu_data, id, row) {
		const char *declared = string(row, "parent");
		const char *label = string(row, "label");
		/* Guard/provider evaluation is a separate milestone. Never
		 * offer a guarded action without first evaluating its guard. */
		if ((!*query && (*declared ? strcmp(declared, parent) != 0 :
		    !direct_child(id, parent))) ||
		    (*query && *parent && !direct_child(id, parent)) ||
		    !*label || !matches(label, query) ||
		    *string(row, "when") ||
		    (*string(row, "provider") && strcmp(id, "apps") != 0))
			continue;
		atom_widget *button = atom_button_add(rows, label);
		if (button)
			atom_on(button, ATOM_CLICKED, menu_action, (void *)id);
	}
}

static void add_apps(atom_widget *rows, const char *query)
{
	menu_app_ids = g_ptr_array_new_with_free_func(g_free);
	GList *apps = g_app_info_get_all();
	for (GList *it = apps; it; it = it->next) {
		GAppInfo *app = it->data;
		const char *id = g_app_info_get_id(app);
		const char *name = g_app_info_get_display_name(app);
		if (id && name && g_app_info_should_show(app) && matches(name, query)) {
			char *stable_id = g_strdup(id);
			g_ptr_array_add(menu_app_ids, stable_id);
			add_app(rows, stable_id, name);
		}
	}
	g_list_free_full(apps, g_object_unref);
}

static void rebuild_menu_rows(struct dock *dock, const char *query)
{
	if (dock->menu_rows)
		atom_del(dock->menu_rows);
	g_clear_pointer(&menu_app_ids, g_ptr_array_unref);
	dock->menu_rows = atom_box_add(dock->menu_scroller, ATOM_VERTICAL);
	if (!dock->menu_rows)
		return;
	char *folded = g_utf8_casefold(query, -1);
	if (strcmp(dock->menu_route, "apps") == 0)
		add_apps(dock->menu_rows, folded);
	else
		add_menu_rows(dock->menu_rows, dock->menu_route, folded);
	g_free(folded);
}

static void search_changed(atom_widget *entry, void *data)
{
	rebuild_menu_rows(data, atom_entry_text_get(entry));
}

static void show_menu(struct dock *dock, const char *route)
{
	close_menu();
	int height = dock->output.height / (dock->output.scale > 0 ? dock->output.scale : 1);
	int width = dock->output.width / (dock->output.scale > 0 ? dock->output.scale : 1);
	if (width <= 0 || height <= BAR_HEIGHT)
		return;
	int menu_width = width < MENU_WIDTH ? width : MENU_WIDTH;
	int menu_height = height - BAR_HEIGHT < 500 ? height - BAR_HEIGHT : 500;
	int left = dock->click_x;
	if (left > width - menu_width)
		left = width - menu_width;
	unsigned edge = bottom ? ATOM_ANCHOR_BOTTOM : ATOM_ANCHOR_TOP;
	dock->menu = atom_layer_add("org.tamlinux.dock-menu", dock->output.id,
		ATOM_LAYER_OVERLAY, edge | ATOM_ANCHOR_LEFT, menu_width, menu_height);
	if (!dock->menu)
		return;
	open_menu = dock;
	atom_layer_keyboard_set(dock->menu, true);
	atom_layer_margin_set(dock->menu, 0, 0, 0, left);
	atom_win_key(dock->menu, 0, ATOM_KEY_ESC, close_action, NULL);
	atom_on(dock->menu, ATOM_CLOSE, close_action, NULL);
	atom_widget *col = atom_box_add(dock->menu, ATOM_VERTICAL);
	atom_box_padding_set(col, 8);
	atom_box_spacing_set(col, 4);
	if (*route) {
		atom_widget *back = atom_button_add(col, "Go back");
		atom_on(back, ATOM_CLICKED, back_action, dock);
	}
	atom_widget *search = atom_entry_add(col);
	atom_entry_placeholder_set(search, "Go…");
	atom_on(search, ATOM_CHANGED, search_changed, dock);
	atom_focus(search);
	dock->menu_route = route;
	dock->menu_scroller = atom_scroller_add(col);
	dock->menu_rows = NULL;
	atom_expand(dock->menu_scroller, 1, 1);
	rebuild_menu_rows(dock, "");
}

static void toggle_menu(void *data)
{
	struct dock *dock = data;
	if (open_menu == dock)
		close_menu();
	else
		show_menu(dock, "");
}

static void blank_click(atom_widget *hit, int x, int y, void *data)
{
	(void)y;
	struct dock *dock = data;
	if (hit != dock->window && hit != dock->row &&
	    hit != dock->gap_left && hit != dock->gap_right)
		return;
	dock->click_x = x;
	atom_loop_defer(atom_main_loop(), toggle_menu, dock);
}

static void add_pins(atom_widget *row, const char *group)
{
	json_object *entries = member(member(layout, "layout"), group);
	if (!json_object_is_type(entries, json_type_array))
		return;
	size_t n = json_object_array_length(entries);
	for (size_t i = 0; i < n && i < 32; i++) {
		const char *id = string(json_object_array_get_idx(entries, i), "id");
		if (strncmp(id, "app:", 4) != 0)
			continue;
		GDesktopAppInfo *app = g_desktop_app_info_new(id + 4);
		if (!app)
			continue;
		add_app(row, id + 4, g_app_info_get_display_name(G_APP_INFO(app)));
		g_object_unref(app);
	}
}

static bool update_clock(void)
{
	time_t now = time(NULL);
	struct tm local;
	char label[64];
	if (localtime_r(&now, &local) && strftime(label, sizeof(label), "%a %d %b %H:%M", &local))
		for (size_t i = 0; i < MAX_OUTPUTS; i++)
			if (docks[i].clock && strcmp(atom_label_text_get(docks[i].clock), label) != 0)
				atom_label_text_set(docks[i].clock, label);
	return true;
}

static void dock_closed(atom_widget *widget, void *data)
{
	struct dock *dock = data;
	if (open_menu == dock)
		close_menu();
	dock->clock = NULL;
	dock->window = NULL;
	atom_del(widget);
}

static bool add_dock(struct dock *dock)
{
	unsigned edge = bottom ? ATOM_ANCHOR_BOTTOM : ATOM_ANCHOR_TOP;
	dock->window = atom_layer_add("org.tamlinux.dock", dock->output.id,
		ATOM_LAYER_TOP, edge, 0, BAR_HEIGHT);
	if (!dock->window)
		return false;
	atom_layer_exclusive_zone_set(dock->window, BAR_HEIGHT);
	atom_on(dock->window, ATOM_CLOSE, dock_closed, dock);
	atom_win_click_set(dock->window, blank_click, dock);
	dock->row = atom_box_add(dock->window, ATOM_HORIZONTAL);
	atom_box_spacing_set(dock->row, 8);
	add_pins(dock->row, "left");
	dock->gap_left = atom_box_add(dock->row, ATOM_HORIZONTAL);
	atom_expand(dock->gap_left, 1, 1);
	dock->clock = atom_label_add(dock->row, "");
	add_pins(dock->row, "center");
	dock->gap_right = atom_box_add(dock->row, ATOM_HORIZONTAL);
	atom_expand(dock->gap_right, 1, 1);
	add_pins(dock->row, "right");
	return true;
}

static bool refresh_outputs(void *unused)
{
	(void)unused;
	struct atom_output_info outputs[MAX_OUTPUTS];
	size_t count = atom_outputs(outputs, MAX_OUTPUTS);
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		if (!docks[i].window)
			continue;
		size_t found = 0;
		while (found < count && outputs[found].id != docks[i].output.id)
			found++;
		if (found < count)
			docks[i].output = outputs[found];
		else
			dock_closed(docks[i].window, &docks[i]);
	}
	for (size_t i = 0; i < count; i++) {
		struct dock *slot = NULL;
		for (size_t j = 0; j < MAX_OUTPUTS; j++) {
			if (docks[j].window && docks[j].output.id == outputs[i].id) {
				slot = NULL;
				break;
			}
			if (!docks[j].window && !slot)
				slot = &docks[j];
		}
		if (slot) {
			slot->output = outputs[i];
			add_dock(slot);
		}
	}
	return update_clock();
}

static bool smoke_menu(void *unused)
{
	(void)unused;
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		if (docks[i].window) {
			show_menu(&docks[i], "");
			break;
		}
	}
	return false;
}

static bool stop(void *unused)
{
	(void)unused;
	atom_quit(0);
	return false;
}

int main(int argc, char **argv)
{
	const char *edge = NULL;
	const char *menu_path = getenv("TAMLINUX_MENU_DEFAULT");
	if (!menu_path)
		menu_path = "/usr/lib/tamlinux/current/share/tamlinux/menu/default.jsonc";
	bool smoke = false;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--version") == 0) {
			puts("tam-dock " DOCK_VERSION);
			return 0;
		}
		if (strcmp(argv[i], "--help") == 0) {
			puts("usage: tam-dock [--position top|bottom] [--menu FILE]");
			return 0;
		}
		if (strcmp(argv[i], "--position") == 0 && i + 1 < argc)
			edge = argv[++i];
		else if (strcmp(argv[i], "--menu") == 0 && i + 1 < argc)
			menu_path = argv[++i];
		else if (strcmp(argv[i], "--smoke") == 0)
			smoke = true;
		else
			return 2;
	}
	char *path = tam_xdg_path(TAM_XDG_CONFIG, "shell", "layout.json", false);
	if (path) {
		layout = load_object(path);
		free(path);
	}
	if (edge && strcmp(edge, "top") != 0 && strcmp(edge, "bottom") != 0) {
		fputs("tam-dock: position must be top or bottom\n", stderr);
		json_object_put(layout);
		return 2;
	}
	bottom = strcmp(edge ? edge : string(layout, "position"), "bottom") == 0;
	menu_data = load_object(menu_path);
	if (menu_data) {
		path = tam_xdg_path(TAM_XDG_CONFIG, "menu", "extension.jsonc", false);
		if (path) {
			merge_menu(path);
			free(path);
		}
	} else {
		fprintf(stderr, "tam-dock: cannot read menu catalog %s\n", menu_path);
	}
	int status = 1;
	if (atom_init() == 0) {
		struct atom_output_info outputs[MAX_OUTPUTS];
		size_t count = atom_outputs(outputs, MAX_OUTPUTS);
		size_t added = 0;
		for (size_t i = 0; i < count; i++) {
			docks[i].output = outputs[i];
			added += add_dock(&docks[i]);
		}
		if (added) {
			update_clock();
			atom_loop_timer(atom_main_loop(), 1000, refresh_outputs, NULL);
			if (smoke) {
				atom_loop_timer(atom_main_loop(), 120, smoke_menu, NULL);
				atom_loop_timer(atom_main_loop(), 600, stop, NULL);
			}
			status = atom_run();
		} else {
			fprintf(stderr, "tam-dock: cannot map a dock: %s\n", atom_error());
		}
		close_menu();
		atom_shutdown();
	}
	json_object_put(menu_data);
	json_object_put(layout);
	return status;
}

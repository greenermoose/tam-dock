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
enum { GROUP_LIMIT = 32, CLOCK_LIMIT = 3 * GROUP_LIMIT };

struct dock {
	struct atom_output_info output;
	atom_widget *window, *row, *menu, *gap_left, *gap_right, *center;
	atom_widget *clocks[CLOCK_LIMIT];
	size_t clock_count;
	atom_widget *menu_scroller, *menu_rows;
	const char *menu_route;
	int click_x;
	bool click_pending;
};
static struct dock docks[MAX_OUTPUTS];
static json_object *layout, *menu_data;
static bool bottom, exclusive = true, hidden;
static const char *edge_override, *output_selection;
static char *layout_path, *hidden_path;
static struct stat layout_stamp;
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

static bool same_file(const struct stat *a, const struct stat *b)
{
	return a->st_dev == b->st_dev && a->st_ino == b->st_ino &&
		a->st_size == b->st_size &&
		a->st_mtim.tv_sec == b->st_mtim.tv_sec &&
		a->st_mtim.tv_nsec == b->st_mtim.tv_nsec &&
		a->st_ctim.tv_sec == b->st_ctim.tv_sec &&
		a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}

/* The json-c parser accepts the comments in the installed menu. Open
 * without blocking on special files and bound bytes even on a growing file. */
static json_object *load_object(const char *path, struct stat *stamp)
{
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0)
		return NULL;
	struct stat info;
	char *bytes = NULL;
	json_object *obj = NULL;
	if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size > FILE_LIMIT)
		goto out;
	if (stamp && same_file(stamp, &info))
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
	if (len > FILE_LIMIT)
		goto out;
	if (stamp) {
		struct stat after;
		if (fstat(fd, &after) != 0 || !same_file(&info, &after))
			goto out;
		*stamp = info;
	}
	if (memchr(bytes, 0, len))
		goto out;
	bytes[len] = 0;
	if (stamp) {
		struct json_tokener *parser = json_tokener_new();
		if (parser) {
			json_tokener_set_flags(parser, JSON_TOKENER_STRICT |
				JSON_TOKENER_VALIDATE_UTF8);
			obj = json_tokener_parse_ex(parser, bytes, (int)len + 1);
			if (json_tokener_get_error(parser) != json_tokener_success) {
				json_object_put(obj);
				obj = NULL;
			}
			json_tokener_free(parser);
		}
	} else {
		obj = json_tokener_parse(bytes);
	}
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
	json_object *extension = load_object(path, NULL);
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

static atom_widget *add_app(atom_widget *parent, const char *id, const char *label)
{
	if (!g_str_has_suffix(id, ".desktop") || strchr(id, '/') || id[0] == '-')
		return NULL;
	atom_widget *button = atom_button_add(parent, label);
	if (!button)
		return NULL;
	atom_on(button, ATOM_CLICKED, desktop_launch, (void *)id);
	return button;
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
	int inset = exclusive ? 0 : BAR_HEIGHT;
	atom_layer_margin_set(dock->menu, bottom ? 0 : inset, 0,
		bottom ? inset : 0, left);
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
	if (!dock->window || !dock->click_pending)
		return;
	dock->click_pending = false;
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
	    hit != dock->gap_left && hit != dock->gap_right && hit != dock->center)
		return;
	dock->click_x = x;
	dock->click_pending = true;
	atom_loop_defer(atom_main_loop(), toggle_menu, dock);
}

static const char *entry_id(json_object *entry)
{
	return json_object_is_type(entry, json_type_string) ?
		json_object_get_string(entry) : string(entry, "id");
}

static GDesktopAppInfo *pin_info(const char *id)
{
	if (strncmp(id, "app:", 4) != 0 || !g_str_has_suffix(id, ".desktop") ||
	    strchr(id, '/') || id[4] == '-')
		return NULL;
	return g_desktop_app_info_new(id + 4);
}

static atom_widget *add_control(struct dock *dock, atom_widget *row, const char *id)
{
	if (strcmp(id, "fred.clock") == 0) {
		atom_widget *clock = atom_label_add(row, "");
		if (clock && dock->clock_count < CLOCK_LIMIT)
			dock->clocks[dock->clock_count++] = clock;
		return clock;
	}
	GDesktopAppInfo *app = pin_info(id);
	if (!app)
		return NULL;
	atom_widget *pin = add_app(row, id + 4, g_app_info_get_display_name(G_APP_INFO(app)));
	g_object_unref(app);
	return pin;
}

static const char *const groups[] = { "left", "center", "right" };

static atom_widget *add_group(struct dock *dock, atom_widget *row, size_t group)
{
	json_object *sections = member(layout, "layout");
	json_object *entries = member(sections, groups[group]);
	if (!sections && group == 1)
		return add_control(dock, row, "fred.clock");
	if (!json_object_is_type(entries, json_type_array))
		return NULL;
	atom_widget *configured = NULL, *clock = NULL;
	const char *wanted = string(layout, "centerAnchor");
	size_t n = json_object_array_length(entries);
	for (size_t i = 0; i < n && i < GROUP_LIMIT; i++) {
		const char *id = entry_id(json_object_array_get_idx(entries, i));
		atom_widget *control = add_control(dock, row, id);
		if (!configured && strcmp(id, wanted) == 0)
			configured = control;
		if (!clock && strcmp(id, "fred.clock") == 0)
			clock = control;
	}
	return configured ? configured : clock;
}

static bool update_clock(void)
{
	time_t now = time(NULL);
	struct tm local;
	char label[64];
	if (localtime_r(&now, &local) && strftime(label, sizeof(label), "%a %d %b %H:%M", &local)) {
		for (size_t i = 0; i < MAX_OUTPUTS; i++)
			for (size_t j = 0; j < docks[i].clock_count; j++) {
				atom_widget *clock = docks[i].clocks[j];
				if (strcmp(atom_label_text_get(clock), label) != 0)
					atom_label_text_set(clock, label);
			}
	}
	return true;
}

static void dock_closed(atom_widget *widget, void *data)
{
	struct dock *dock = data;
	if (open_menu == dock)
		close_menu();
	dock->clock_count = 0;
	dock->click_pending = false;
	dock->window = NULL;
	atom_del(widget);
}

static atom_widget *gap_add(atom_widget *row)
{
	atom_widget *gap = atom_box_add(row, ATOM_HORIZONTAL);
	atom_box_padding_set(gap, 0);
	atom_expand(gap, 1, 1);
	return gap;
}

/* A center group without a rendered anchor is centered as a unit. */
static bool has_center_anchor(void)
{
	json_object *sections = member(layout, "layout");
	if (!sections)
		return true;
	json_object *entries = member(sections, "center");
	if (!json_object_is_type(entries, json_type_array))
		return false;
	const char *wanted = string(layout, "centerAnchor");
	for (size_t i = 0; i < json_object_array_length(entries) && i < GROUP_LIMIT; i++) {
		const char *id = entry_id(json_object_array_get_idx(entries, i));
		if (strcmp(id, "fred.clock") == 0)
			return true;
		if (strcmp(id, wanted) == 0) {
			GDesktopAppInfo *app = pin_info(id);
			if (app) {
				g_object_unref(app);
				return true;
			}
		}
	}
	return false;
}

static bool add_dock(struct dock *dock)
{
	unsigned edge = bottom ? ATOM_ANCHOR_BOTTOM : ATOM_ANCHOR_TOP;
	dock->window = atom_layer_add("org.tamlinux.dock", dock->output.id,
		ATOM_LAYER_TOP, edge, 0, BAR_HEIGHT);
	if (!dock->window)
		return false;
	atom_layer_exclusive_zone_set(dock->window, exclusive ? BAR_HEIGHT : 0);
	atom_on(dock->window, ATOM_CLOSE, dock_closed, dock);
	atom_win_click_set(dock->window, blank_click, dock);
	dock->row = atom_box_add(dock->window, ATOM_HORIZONTAL);
	if (!dock->row) {
		dock_closed(dock->window, dock);
		return false;
	}
	atom_box_spacing_set(dock->row, 8);
	add_group(dock, dock->row, 0);
	dock->gap_left = gap_add(dock->row);
	dock->center = NULL;
	atom_widget *anchor;
	if (has_center_anchor()) {
		anchor = add_group(dock, dock->row, 1);
	} else {
		dock->center = atom_box_add(dock->row, ATOM_HORIZONTAL);
		atom_box_padding_set(dock->center, 0);
		atom_box_spacing_set(dock->center, 8);
		if (dock->center)
			add_group(dock, dock->center, 1);
		anchor = dock->center;
	}
	dock->gap_right = gap_add(dock->row);
	add_group(dock, dock->row, 2);
	atom_box_center_on(dock->row, anchor, dock->gap_left, dock->gap_right);
	return true;
}

static bool valid_layout(json_object *doc)
{
	if (!doc)
		return false;
	json_object *sections = NULL, *position = NULL, *anchor = NULL;
	bool has_sections = json_object_object_get_ex(doc, "layout", &sections);
	bool has_position = json_object_object_get_ex(doc, "position", &position);
	if (!(has_sections || has_position) ||
	    (has_sections && !json_object_is_type(sections, json_type_object)) ||
	    (has_position && position && !json_object_is_type(position, json_type_string)) ||
	    (json_object_object_get_ex(doc, "centerAnchor", &anchor) &&
	     !json_object_is_type(anchor, json_type_string)))
		return false;
	for (size_t i = 0; i < sizeof(groups) / sizeof(groups[0]); i++) {
		json_object *entries = NULL;
		if (json_object_object_get_ex(sections, groups[i], &entries) &&
		    !json_object_is_type(entries, json_type_array))
			return false;
	}
	return true;
}

static void refresh_layout(void)
{
	json_object *next = layout_path ? load_object(layout_path, &layout_stamp) : NULL;
	if (valid_layout(next) && !json_object_equal(next, layout)) {
		for (size_t i = 0; i < MAX_OUTPUTS; i++)
			if (docks[i].window)
				dock_closed(docks[i].window, &docks[i]);
		json_object_put(layout);
		layout = next;
	} else {
		json_object_put(next);
	}
	bottom = strcmp(edge_override ? edge_override : string(layout, "position"),
		"bottom") == 0;
	if (hidden_path) {
		struct stat flag;
		if (stat(hidden_path, &flag) == 0)
			hidden = true;
		else if (errno == ENOENT || errno == ENOTDIR)
			hidden = false;
	}
}

static bool selected_output(const struct atom_output_info *output, size_t index)
{
	if (!output_selection || !*output_selection || strcmp(output_selection, "all") == 0)
		return true;
	if (strcmp(output_selection, "first") == 0)
		return index == 0;
	return strcmp(output->name, output_selection) == 0;
}

static bool refresh_outputs(void *unused)
{
	(void)unused;
	refresh_layout();
	struct atom_output_info outputs[MAX_OUTPUTS];
	size_t count = hidden ? 0 : atom_outputs(outputs, MAX_OUTPUTS);
	size_t selected = 0;
	for (size_t i = 0; i < count; i++)
		if (selected_output(&outputs[i], i))
			outputs[selected++] = outputs[i];
	count = selected;
	for (size_t i = 0; i < MAX_OUTPUTS; i++) {
		if (!docks[i].window)
			continue;
		size_t found = 0;
		while (found < count && outputs[found].id != docks[i].output.id)
			found++;
		if (found < count) {
			if (open_menu == &docks[i] &&
			    (docks[i].output.width != outputs[found].width ||
			     docks[i].output.height != outputs[found].height ||
			     docks[i].output.scale != outputs[found].scale))
				close_menu();
			docks[i].output = outputs[found];
		} else {
			dock_closed(docks[i].window, &docks[i]);
		}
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
			edge_override = argv[++i];
		else if (strcmp(argv[i], "--menu") == 0 && i + 1 < argc)
			menu_path = argv[++i];
		else if (strcmp(argv[i], "--smoke") == 0)
			smoke = true;
		else
			return 2;
	}
	if (edge_override && strcmp(edge_override, "top") != 0 &&
	    strcmp(edge_override, "bottom") != 0) {
		fputs("tam-dock: position must be top or bottom\n", stderr);
		return 2;
	}
	const char *bar_layout = getenv("TAMLINUX_BAR_LAYOUT");
	layout_path = bar_layout && *bar_layout ? strdup(bar_layout) :
		tam_xdg_path(TAM_XDG_CONFIG, "shell", "layout.json", false);
	const char *home = getenv("HOME");
	if (home && *home)
		hidden_path = tam_path_join(home, ".local/state/tamlinux/toggles/bar-off");
	output_selection = getenv("TAMLINUX_OUTPUT");
	const char *reserve = getenv("TAMLINUX_BAR_EXCLUSIVE");
	exclusive = !reserve || strcmp(reserve, "1") == 0;
	menu_data = load_object(menu_path, NULL);
	if (menu_data) {
		char *path = tam_xdg_path(TAM_XDG_CONFIG, "menu", "extension.jsonc", false);
		if (path) {
			merge_menu(path);
			free(path);
		}
	} else {
		fprintf(stderr, "tam-dock: cannot read menu catalog %s\n", menu_path);
	}
	int status = 1;
	if (atom_init() == 0) {
		atom_outputs(NULL, 0);
		if (!*atom_error()) {
			atom_keep_running_set(true);
			refresh_outputs(NULL);
			atom_loop_timer(atom_main_loop(), 1000, refresh_outputs, NULL);
			if (smoke) {
				atom_loop_timer(atom_main_loop(), 120, smoke_menu, NULL);
				atom_loop_timer(atom_main_loop(), 600, stop, NULL);
			}
			status = atom_run();
		} else {
			fprintf(stderr, "tam-dock: cannot connect to Wayland: %s\n", atom_error());
		}
		close_menu();
		atom_shutdown();
	}
	json_object_put(menu_data);
	json_object_put(layout);
	free(hidden_path);
	free(layout_path);
	return status;
}
